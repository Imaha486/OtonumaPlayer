// source.cpp - ファイルの読み口と、形式の判定
#include "decoder.h"
#include <algorithm>
#include <vector>
#include <cwchar>
#include <cstring>

namespace {
class FileSource : public ByteSource {
public:
    explicit FileSource(HANDLE h, uint64_t size) : h_(h), size_(size) { buf_.resize(256 * 1024); }
    ~FileSource() override { CloseHandle(h_); }
    size_t read(void* dst, size_t n) override {
        uint8_t* d = (uint8_t*)dst; size_t done = 0;
        while (done < n) {
            if (bufPos_ == bufLen_) {
                if (n - done >= buf_.size()) {   // 大きな読み取りは直接
                    DWORD got = 0; DWORD want = (DWORD)std::min<size_t>(n - done, 1u << 30);
                    if (!ReadFile(h_, d + done, want, &got, nullptr) || !got) break;
                    done += got; pos_ += got; continue;
                }
                DWORD got = 0;
                if (!ReadFile(h_, buf_.data(), (DWORD)buf_.size(), &got, nullptr) || !got) break;
                bufPos_ = 0; bufLen_ = got;
            }
            size_t k = std::min(n - done, bufLen_ - bufPos_);
            memcpy(d + done, buf_.data() + bufPos_, k);
            bufPos_ += k; done += k; pos_ += k;
        }
        return done;
    }
    bool seek(uint64_t pos) override {
        if (pos > size_) return false;
        // バッファ内なら位置をずらすだけ
        uint64_t bufStart = pos_ - bufPos_;
        if (pos >= bufStart && pos <= bufStart + bufLen_) { bufPos_ = (size_t)(pos - bufStart); pos_ = pos; return true; }
        LARGE_INTEGER li; li.QuadPart = (LONGLONG)pos;
        if (!SetFilePointerEx(h_, li, nullptr, FILE_BEGIN)) return false;
        pos_ = pos; bufPos_ = bufLen_ = 0;
        return true;
    }
    uint64_t tell() const override { return pos_; }
    uint64_t size() const override { return size_; }
    bool in_memory() const override { return false; }
private:
    HANDLE h_;
    uint64_t size_, pos_ = 0;
    std::vector<uint8_t> buf_;
    size_t bufPos_ = 0, bufLen_ = 0;
};

class MemSource : public ByteSource {
public:
    MemSource(uint8_t* mem, uint64_t size, bool locked) : mem_(mem), size_(size), locked_(locked) {}
    ~MemSource() override {
        if (locked_) VirtualUnlock(mem_, (SIZE_T)size_);
        VirtualFree(mem_, 0, MEM_RELEASE);
    }
    size_t read(void* dst, size_t n) override {
        uint64_t left = size_ - pos_;
        if (n > left) n = (size_t)left;
        memcpy(dst, mem_ + pos_, n); pos_ += n;
        return n;
    }
    bool seek(uint64_t pos) override { if (pos > size_) return false; pos_ = pos; return true; }
    uint64_t tell() const override { return pos_; }
    uint64_t size() const override { return size_; }
    bool in_memory() const override { return true; }
private:
    uint8_t* mem_; uint64_t size_, pos_ = 0; bool locked_;
};
} // namespace

std::unique_ptr<ByteSource> op_open_source(const std::wstring& path, bool toMemory, bool lockMem,
                                           uint64_t memLimit, std::wstring& err) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = L"ファイルを開けません"; return nullptr; }
    LARGE_INTEGER sz; sz.QuadPart = 0;
    GetFileSizeEx(h, &sz);
    uint64_t size = (uint64_t)sz.QuadPart;
    if (toMemory && size > 0 && size <= memLimit) {
        uint8_t* mem = (uint8_t*)VirtualAlloc(nullptr, (SIZE_T)size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (mem) {
            uint64_t done = 0; bool ok = true;
            while (done < size) {
                DWORD got = 0; DWORD want = (DWORD)std::min<uint64_t>(size - done, 16u << 20);
                if (!ReadFile(h, mem + done, want, &got, nullptr) || !got) { ok = false; break; }
                done += got;
            }
            if (ok) {
                bool locked = false;
                if (lockMem) {
                    SIZE_T mn = 0, mx = 0;
                    if (GetProcessWorkingSetSize(GetCurrentProcess(), &mn, &mx)) {
                        SIZE_T add = (SIZE_T)size + (16u << 20);
                        SetProcessWorkingSetSize(GetCurrentProcess(), mn + add, (mx > mn + add ? mx : mn + add) + add);
                    }
                    locked = VirtualLock(mem, (SIZE_T)size) != 0;
                }
                CloseHandle(h);
                return std::unique_ptr<ByteSource>(new MemSource(mem, size, locked));
            }
            VirtualFree(mem, 0, MEM_RELEASE);
            LARGE_INTEGER z; z.QuadPart = 0; SetFilePointerEx(h, z, nullptr, FILE_BEGIN);
        }
    }
    return std::unique_ptr<ByteSource>(new FileSource(h, size));
}

std::unique_ptr<Decoder> op_open_decoder(std::unique_ptr<ByteSource> src, std::wstring& err) {
    if (!src) return nullptr;
    uint8_t head[12] = {0};
    size_t n = src->read(head, 12);
    src->seek(0);
    Decoder* d = nullptr;
    if (n >= 12 && !memcmp(head, "DSD ", 4)) d = op_new_dsf(src, err);
    else if (n >= 12 && !memcmp(head, "FRM8", 4)) d = op_new_dff(src, err);
    else if (n >= 12 && (!memcmp(head, "RIFF", 4) || !memcmp(head, "RF64", 4)) && !memcmp(head + 8, "WAVE", 4)) d = op_new_wav(src, err);
    else if (n >= 4 && (!memcmp(head, "fLaC", 4) || !memcmp(head, "ID3", 3) || !memcmp(head, "OggS", 4))) d = op_new_flac(src, err);
    else err = L"対応していない形式です (FLAC / WAV / DSF / DFF に対応)";
    return std::unique_ptr<Decoder>(d);
}

bool op_is_supported_ext(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    const wchar_t* e = path.c_str() + dot;
    static const wchar_t* exts[] = { L".flac", L".fla", L".wav", L".dsf", L".dff", L".oga" };
    for (auto x : exts) if (!_wcsicmp(e, x)) return true;
    return false;
}
