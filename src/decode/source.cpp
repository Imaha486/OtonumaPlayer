// source.cpp - ファイルの読み口と、形式の判定
#include "../common/lang.h"
#include "decoder.h"
#include <algorithm>
#include <vector>
#include <map>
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

// メモリに読み込んだファイルの中身。同じファイルを複数の読み口で共有する
// (CUE の各トラックが同じ BIN を指すとき、トラックごとに読み直さないため)。
struct MemBlob {
    uint8_t* mem = nullptr; uint64_t size = 0; bool locked = false;
    FILETIME mtime = {};
    ~MemBlob() {
        if (!mem) return;
        if (locked) VirtualUnlock(mem, (SIZE_T)size);
        VirtualFree(mem, 0, MEM_RELEASE);
    }
};

class MemSource : public ByteSource {
public:
    explicit MemSource(std::shared_ptr<MemBlob> b) : b_(std::move(b)) {}
    size_t read(void* dst, size_t n) override {
        uint64_t left = b_->size - pos_;
        if (n > left) n = (size_t)left;
        memcpy(dst, b_->mem + pos_, n); pos_ += n;
        return n;
    }
    bool seek(uint64_t pos) override { if (pos > b_->size) return false; pos_ = pos; return true; }
    uint64_t tell() const override { return pos_; }
    uint64_t size() const override { return b_->size; }
    bool in_memory() const override { return true; }
private:
    std::shared_ptr<MemBlob> b_;
    uint64_t pos_ = 0;
};

SRWLOCK g_blobLock = SRWLOCK_INIT;
std::map<std::wstring, std::weak_ptr<MemBlob>> g_blobs;
} // namespace

std::unique_ptr<ByteSource> op_open_source(const std::wstring& path, bool toMemory, bool lockMem,
                                           uint64_t memLimit, std::wstring& err) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = TR(L"ファイルを開けません"); return nullptr; }
    LARGE_INTEGER sz; sz.QuadPart = 0;
    GetFileSizeEx(h, &sz);
    uint64_t size = (uint64_t)sz.QuadPart;
    if (toMemory && size > 0 && size <= memLimit) {
        FILETIME mt = {};
        GetFileTime(h, nullptr, nullptr, &mt);
        // すでに読み込み済みで、ファイルが変わっていなければそれを使う
        AcquireSRWLockExclusive(&g_blobLock);
        for (auto it = g_blobs.begin(); it != g_blobs.end();) { if (it->second.expired()) it = g_blobs.erase(it); else ++it; }
        std::shared_ptr<MemBlob> blob;
        auto f = g_blobs.find(path);
        if (f != g_blobs.end()) blob = f->second.lock();
        ReleaseSRWLockExclusive(&g_blobLock);
        if (blob && blob->size == size && CompareFileTime(&blob->mtime, &mt) == 0) {
            CloseHandle(h);
            return std::unique_ptr<ByteSource>(new MemSource(blob));
        }
        uint8_t* mem = (uint8_t*)VirtualAlloc(nullptr, (SIZE_T)size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (mem) {
            uint64_t done = 0; bool ok = true;
            while (done < size) {
                DWORD got = 0; DWORD want = (DWORD)std::min<uint64_t>(size - done, 16u << 20);
                if (!ReadFile(h, mem + done, want, &got, nullptr) || !got) { ok = false; break; }
                done += got;
            }
            if (ok) {
                blob = std::make_shared<MemBlob>();
                blob->mem = mem; blob->size = size; blob->mtime = mt;
                if (lockMem) {
                    SIZE_T mn = 0, mx = 0;
                    if (GetProcessWorkingSetSize(GetCurrentProcess(), &mn, &mx)) {
                        SIZE_T add = (SIZE_T)size + (16u << 20);
                        SetProcessWorkingSetSize(GetCurrentProcess(), mn + add, (mx > mn + add ? mx : mn + add) + add);
                    }
                    blob->locked = VirtualLock(mem, (SIZE_T)size) != 0;
                }
                CloseHandle(h);
                AcquireSRWLockExclusive(&g_blobLock);
                g_blobs[path] = blob;
                ReleaseSRWLockExclusive(&g_blobLock);
                return std::unique_ptr<ByteSource>(new MemSource(blob));
            }
            VirtualFree(mem, 0, MEM_RELEASE);
            LARGE_INTEGER z; z.QuadPart = 0; SetFilePointerEx(h, z, nullptr, FILE_BEGIN);
        }
    }
    return std::unique_ptr<ByteSource>(new FileSource(h, size));
}

std::unique_ptr<Decoder> op_open_decoder(std::unique_ptr<ByteSource> src, std::wstring& err) {
    if (!src) return nullptr;
    uint8_t head[64] = {0};
    size_t n = src->read(head, sizeof head);
    src->seek(0);
    Decoder* d = nullptr;
    if (n >= 12 && !memcmp(head, "DSD ", 4)) d = op_new_dsf(src, err);
    else if (n >= 12 && !memcmp(head, "FRM8", 4)) d = op_new_dff(src, err);
    else if (n >= 12 && (!memcmp(head, "RIFF", 4) || !memcmp(head, "RF64", 4)) && !memcmp(head + 8, "WAVE", 4)) d = op_new_wav(src, err);
    else if (n >= 4 && !memcmp(head, "fLaC", 4)) d = op_new_flac(src, err);
    else if (n >= 12 && !memcmp(head + 4, "ftyp", 4)) d = op_new_m4a(src, err);
    else if (n >= 36 && !memcmp(head, "OggS", 4)) {
        // Ogg は入れ物なので、最初のページの中身で見分ける (27 バイトのページヘッダ + 区切り表のあと)
        const size_t body = 27 + (size_t)head[26];
        if (body + 8 <= n && !memcmp(head + body, "\x01vorbis", 7)) d = op_new_vorbis(src, err);
        else if (body + 5 <= n && !memcmp(head + body, "\x7f" "FLAC", 5)) d = op_new_flac(src, err);
        else if (body + 8 <= n && !memcmp(head + body, "OpusHead", 8)) err = TR(L"Ogg の中身が Opus です (Ogg は Vorbis と FLAC に対応)");
        else err = TR(L"対応していない Ogg です (Ogg は Vorbis と FLAC に対応)");
    }
    else if (n >= 10 && !memcmp(head, "ID3", 3)) {
        // ID3 タグつき: タグのあとが FLAC なら FLAC、そうでなければ MP3
        const uint64_t tag = 10 + (((uint64_t)head[6] & 0x7F) << 21 | ((uint64_t)head[7] & 0x7F) << 14 | ((uint64_t)head[8] & 0x7F) << 7 | ((uint64_t)head[9] & 0x7F));
        uint8_t m[4] = {0};
        bool flac = src->seek(tag) && src->read(m, 4) == 4 && !memcmp(m, "fLaC", 4);
        src->seek(0);
        d = flac ? op_new_flac(src, err) : op_new_mp3(src, err);
    }
    else if (n >= 4 && head[0] == 0xFF && (head[1] & 0xE0) == 0xE0 && (head[1] & 0x06) != 0 && (head[2] & 0xF0) != 0xF0) d = op_new_mp3(src, err);   // タグなしの MP3 (フレームの同期語で始まる)
    else err = TR(L"対応していない形式です (FLAC / WAV / DSF / DFF / MP3 / M4A / Ogg Vorbis に対応)");
    return std::unique_ptr<Decoder>(d);
}

bool op_is_supported_ext(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    const wchar_t* e = path.c_str() + dot;
    static const wchar_t* exts[] = { L".flac", L".fla", L".wav", L".dsf", L".dff", L".oga", L".mp3", L".m4a", L".ogg" };
    for (auto x : exts) if (!_wcsicmp(e, x)) return true;
    return false;
}
