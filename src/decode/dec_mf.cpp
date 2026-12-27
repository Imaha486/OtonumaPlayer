// dec_mf.cpp - M4A (AAC / Apple Lossless)
//   AAC のデコーダーはこのソフトには入れず、Windows に標準で入っている Media Foundation のものを呼び出して使う
//   (AAC の特許の使用許諾は Windows 側のデコーダーに付いている)。
//   mfplat.dll / mfreadwrite.dll は使うときに読み込む。Windows の N エディションなどで入っていなければ M4A だけ再生できない。
#include "../common/lang.h"
#include "decoder.h"
#include <vector>
#include <cstring>
#include <objidl.h>
#include <propidl.h>
#include <propsys.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#if defined(_MSC_VER)
#pragma comment(lib, "mfuuid.lib")
#endif

namespace {

// ---- Media Foundation を使うときだけ読み込む ----
typedef HRESULT (WINAPI *PFN_MFStartup)(ULONG, DWORD);
typedef HRESULT (WINAPI *PFN_MFCreateMFByteStreamOnStream)(IStream*, IMFByteStream**);
typedef HRESULT (WINAPI *PFN_MFCreateSourceReaderFromByteStream)(IMFByteStream*, IMFAttributes*, IMFSourceReader**);
typedef HRESULT (WINAPI *PFN_MFCreateMediaType)(IMFMediaType**);

struct MfApi {
    bool ok = false;
    PFN_MFCreateMFByteStreamOnStream createByteStream = nullptr;
    PFN_MFCreateSourceReaderFromByteStream createReader = nullptr;
    PFN_MFCreateMediaType createType = nullptr;
};

SRWLOCK g_mfLock = SRWLOCK_INIT;
MfApi g_mf;
bool g_mfTried = false;

const MfApi& mf_api() {
    AcquireSRWLockExclusive(&g_mfLock);
    if (!g_mfTried) {
        g_mfTried = true;
        HMODULE plat = LoadLibraryW(L"mfplat.dll");
        HMODULE rw = LoadLibraryW(L"mfreadwrite.dll");
        if (plat && rw) {
            PFN_MFStartup startup = (PFN_MFStartup)(void*)GetProcAddress(plat, "MFStartup");
            g_mf.createByteStream = (PFN_MFCreateMFByteStreamOnStream)(void*)GetProcAddress(plat, "MFCreateMFByteStreamOnStream");
            g_mf.createType = (PFN_MFCreateMediaType)(void*)GetProcAddress(plat, "MFCreateMediaType");
            g_mf.createReader = (PFN_MFCreateSourceReaderFromByteStream)(void*)GetProcAddress(rw, "MFCreateSourceReaderFromByteStream");
            // 終了時の MFShutdown は呼ばない (プロセスの終わりまで使うため)
            g_mf.ok = startup && g_mf.createByteStream && g_mf.createType && g_mf.createReader && SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE));
        }
    }
    ReleaseSRWLockExclusive(&g_mfLock);
    return g_mf;
}

// デコーダーは開くスレッドと読むスレッドが違うことがあるので、使うスレッドごとに COM を初期化しておく
struct ComThread {
    bool inited = false;
    ComThread() { inited = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ComThread() { if (inited) CoUninitialize(); }
};
void com_for_this_thread() { static thread_local ComThread t; (void)t; }

template <class T> void rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

// ByteSource を Media Foundation に渡すための IStream (読み取り専用)
class SrcStream : public IStream {
public:
    explicit SrcStream(std::unique_ptr<ByteSource>& s) : src_(std::move(s)) {}
    virtual ~SrcStream() {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (iid == IID_IUnknown || iid == IID_ISequentialStream || iid == IID_IStream) { *out = static_cast<IStream*>(this); AddRef(); return S_OK; }
        *out = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref_); if (r == 0) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* got) override {
        AcquireSRWLockExclusive(&lock_);
        size_t n = src_->read(pv, cb);
        ReleaseSRWLockExclusive(&lock_);
        if (got) *got = (ULONG)n;
        return n == cb ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* newPos) override {
        AcquireSRWLockExclusive(&lock_);
        int64_t base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? (int64_t)src_->tell() : (int64_t)src_->size();
        int64_t p = base + move.QuadPart;
        HRESULT hr = S_OK;
        if (p < 0 || !src_->seek((uint64_t)p)) hr = STG_E_INVALIDFUNCTION;
        if (newPos) newPos->QuadPart = src_->tell();
        ReleaseSRWLockExclusive(&lock_);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* st, DWORD) override {
        if (!st) return E_POINTER;
        memset(st, 0, sizeof *st);
        st->type = STGTY_STREAM;
        st->cbSize.QuadPart = src_->size();
        st->grfMode = STGM_READ;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }
private:
    LONG ref_ = 1;
    SRWLOCK lock_ = SRWLOCK_INIT;
    std::unique_ptr<ByteSource> src_;
};

// 曲名などのプロパティ (propkey.h の PKEY_Title / PKEY_Music_Artist / PKEY_Music_AlbumTitle と同じ値)
const PROPERTYKEY kKeyTitle  = { { 0xF29F85E0, 0x4FF9, 0x1068, { 0xAB, 0x91, 0x08, 0x00, 0x2B, 0x27, 0xB3, 0xD9 } }, 2 };
const PROPERTYKEY kKeyArtist = { { 0x56A3372E, 0xCE9C, 0x11D2, { 0x9F, 0x0E, 0x00, 0x60, 0x97, 0xC6, 0x86, 0xF6 } }, 2 };
const PROPERTYKEY kKeyAlbum  = { { 0x56A3372E, 0xCE9C, 0x11D2, { 0x9F, 0x0E, 0x00, 0x60, 0x97, 0xC6, 0x86, 0xF6 } }, 4 };

std::wstring prop_text(IPropertyStore* ps, const PROPERTYKEY& key) {
    PROPVARIANT v; PropVariantInit(&v);
    std::wstring r;
    if (SUCCEEDED(ps->GetValue(key, &v))) {
        if (v.vt == VT_LPWSTR && v.pwszVal) r = v.pwszVal;
        else if (v.vt == (VT_VECTOR | VT_LPWSTR) && v.calpwstr.cElems > 0 && v.calpwstr.pElems[0]) r = v.calpwstr.pElems[0];
        else if (v.vt == VT_BSTR && v.bstrVal) r = v.bstrVal;
    }
    PropVariantClear(&v);
    return r;
}

// ---- MP4 の入れ物を自分で読んで、中の符号化方式と曲名などを取り出す ----
// (Media Foundation からも取れるが、環境によって返り方が違うので、ファイルに書かれているものを直接読む)
struct Mp4Info { uint32_t codec = 0; int bits = 0; std::wstring title, artist, album; };

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3]; }
#define MP4_FCC(a, b, c, d) ((uint32_t)(uint8_t)(a) << 24 | (uint32_t)(uint8_t)(b) << 16 | (uint32_t)(uint8_t)(c) << 8 | (uint32_t)(uint8_t)(d))

std::wstring mp4_utf8(const uint8_t* p, size_t n) {
    if (!n) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, (const char*)p, (int)n, nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring w((size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, (const char*)p, (int)n, &w[0], len);
    return w;
}

// p[0..n) に並んだ箱をたどる。depth は入れ子の深さの上限用。
void mp4_walk(const uint8_t* p, size_t n, Mp4Info& out, int depth, uint32_t parent) {
    size_t pos = 0;
    while (pos + 8 <= n) {
        uint64_t size = be32(p + pos);
        const uint32_t type = be32(p + pos + 4);
        size_t hdr = 8;
        if (size == 1) {
            if (pos + 16 > n) break;
            size = (uint64_t)be32(p + pos + 8) << 32 | be32(p + pos + 12);
            hdr = 16;
        } else if (size == 0) size = n - pos;
        if (size < hdr || size > n - pos) break;
        const uint8_t* body = p + pos + hdr;
        const size_t len = (size_t)size - hdr;
        if (parent == MP4_FCC('i', 'l', 's', 't')) {
            // 曲名などの項目。中の data 箱 (種類 4 バイト + 4 バイト + 本文) を読む
            std::wstring* dst = type == MP4_FCC(0xA9, 'n', 'a', 'm') ? &out.title : type == MP4_FCC(0xA9, 'A', 'R', 'T') ? &out.artist
                              : type == MP4_FCC(0xA9, 'a', 'l', 'b') ? &out.album : nullptr;
            if (dst && dst->empty() && len >= 16 && be32(body + 4) == MP4_FCC('d', 'a', 't', 'a')) {
                const size_t dl = be32(body);
                if (dl >= 16 && dl <= len && be32(body + 8) == 1) *dst = mp4_utf8(body + 16, dl - 16);   // 種類 1 = UTF-8 の文字
            }
        } else if (type == MP4_FCC('s', 't', 's', 'd')) {
            // 最初に見つかった音声の符号化方式を使う (映像つきのファイルでは映像のものを飛ばす)
            if (out.codec == 0 && len >= 16) {
                const uint32_t fmt = be32(body + 12);
                if (fmt == MP4_FCC('m', 'p', '4', 'a') || fmt == MP4_FCC('a', 'l', 'a', 'c')) {
                    out.codec = fmt;
                    if (len >= 36) out.bits = (int)body[34] << 8 | body[35];   // 音声の項目に書かれたビット数
                }
            }
        } else if (depth < 8) {
            switch (type) {
            case MP4_FCC('m', 'o', 'o', 'v'): case MP4_FCC('t', 'r', 'a', 'k'): case MP4_FCC('m', 'd', 'i', 'a'):
            case MP4_FCC('m', 'i', 'n', 'f'): case MP4_FCC('s', 't', 'b', 'l'): case MP4_FCC('u', 'd', 't', 'a'):
            case MP4_FCC('i', 'l', 's', 't'):
                mp4_walk(body, len, out, depth + 1, type);
                break;
            case MP4_FCC('m', 'e', 't', 'a'):   // 先頭に版と旗の 4 バイトがある
                if (len > 4) mp4_walk(body + 4, len - 4, out, depth + 1, type);
                break;
            }
        }
        pos += (size_t)size;
    }
}

// ファイルの一番上の箱をたどって moov を探し、中身を読む。読み終えたら先頭に戻す。
void mp4_probe(ByteSource& src, Mp4Info& out) {
    const uint64_t fileSize = src.size();
    uint64_t pos = 0;
    for (int guard = 0; guard < 4096 && pos + 8 <= fileSize; guard++) {
        uint8_t h[16];
        if (!src.seek(pos) || src.read(h, 8) != 8) break;
        uint64_t size = be32(h);
        const uint32_t type = be32(h + 4);
        uint64_t hdr = 8;
        if (size == 1) {
            if (src.read(h + 8, 8) != 8) break;
            size = (uint64_t)be32(h + 8) << 32 | be32(h + 12);
            hdr = 16;
        } else if (size == 0) size = fileSize - pos;
        if (size < hdr || size > fileSize - pos) break;
        if (type == MP4_FCC('m', 'o', 'o', 'v')) {
            const uint64_t len = size - hdr;
            if (len <= 64u * 1024 * 1024) {
                std::vector<uint8_t> buf((size_t)len);
                size_t got = 0;
                while (got < buf.size()) { size_t n = src.read(buf.data() + got, buf.size() - got); if (!n) break; got += n; }
                mp4_walk(buf.data(), got, out, 0, type);
            }
            break;
        }
        pos += size;
    }
    src.seek(0);
}

class MfDecoder : public Decoder {
public:
    MfDecoder() {}
    ~MfDecoder() override { com_for_this_thread(); rel(reader_); }
    bool open(std::unique_ptr<ByteSource>& src, std::wstring& err) {
        com_for_this_thread();
        const MfApi& mf = mf_api();
        if (!mf.ok) { err = TR(L"M4A の再生には Windows の Media Foundation が必要です (この PC では使えません)"); return false; }
        const std::wstring bad = TR(L"M4A として読めません (Windows が対応していない形式か、保護されたファイルです)");
        Mp4Info mp4;
        mp4_probe(*src, mp4);
        IStream* st = new SrcStream(src);
        IMFByteStream* bs = nullptr;
        HRESULT hr = mf.createByteStream(st, &bs);
        st->Release();
        if (FAILED(hr) || !bs) { err = bad; return false; }
        IMFAttributes* at = nullptr;   // 拡張子が分からないので、中身の種類を教えておく
        if (SUCCEEDED(bs->QueryInterface(IID_PPV_ARGS(&at))) && at) { at->SetString(MF_BYTESTREAM_CONTENT_TYPE, L"audio/mp4"); at->Release(); }
        hr = mf.createReader(bs, nullptr, &reader_);
        bs->Release();
        if (FAILED(hr) || !reader_) { reader_ = nullptr; err = bad; return false; }
        reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
        reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);

        // 中の符号化方式。Apple Lossless は整数のまま、AAC は丸めの少ない浮動小数で受け取る。
        GUID sub = GUID_NULL;
        IMFMediaType* native = nullptr;
        if (SUCCEEDED(reader_->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &native)) && native) {
            native->GetGUID(MF_MT_SUBTYPE, &sub);
            native->Release();
        } else { err = bad; return false; }
        const bool alac = mp4.codec == MP4_FCC('a', 'l', 'a', 'c') || sub.Data1 == 0x63616C61;   // Data1 は 'alac' を逆順に並べた値
        info_.codec = alac ? L"ALAC" : L"AAC";
        info_.lossy = !alac;
        bool set = false;
        for (int pass = alac ? 1 : 0; pass < 2 && !set; pass++) {
            IMFMediaType* t = nullptr;
            if (FAILED(mf.createType(&t)) || !t) break;
            t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            t->SetGUID(MF_MT_SUBTYPE, pass == 0 ? MFAudioFormat_Float : MFAudioFormat_PCM);
            set = SUCCEEDED(reader_->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, t));
            t->Release();
        }
        if (!set || !read_format()) { err = bad; return false; }
        info_.dsd = false;
        // Apple Lossless は、デコーダーが 32bit の入れ物で返してきても、ファイルに書かれた本来のビット数で表示・出力する
        if (alac && (mp4.bits == 16 || mp4.bits == 20 || mp4.bits == 24) && mp4.bits < info_.bits) info_.bits = mp4.bits;
        if (info_.channels < 1 || info_.channels > 8 || info_.rate <= 0) { err = bad; return false; }

        PROPVARIANT v; PropVariantInit(&v);
        if (SUCCEEDED(reader_->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v)) && v.vt == VT_UI8)
            info_.total = (uint64_t)((double)v.uhVal.QuadPart * info_.rate / 1e7 + 0.5);
        PropVariantClear(&v);
        if (info_.total == 0) { err = bad; return false; }

        IMFMediaSource* ms = nullptr;
        if (SUCCEEDED(reader_->GetServiceForStream((DWORD)MF_SOURCE_READER_MEDIASOURCE, GUID_NULL, IID_PPV_ARGS(&ms))) && ms) {
            IMFGetService* gs = nullptr; IPropertyStore* ps = nullptr;
            if (SUCCEEDED(ms->QueryInterface(IID_PPV_ARGS(&gs))) && gs) {
                if (SUCCEEDED(gs->GetService(MF_PROPERTY_HANDLER_SERVICE, IID_PPV_ARGS(&ps))) && ps) {
                    if (mp4.title.empty()) mp4.title = prop_text(ps, kKeyTitle);
                    if (mp4.artist.empty()) mp4.artist = prop_text(ps, kKeyArtist);
                    if (mp4.album.empty()) mp4.album = prop_text(ps, kKeyAlbum);
                    ps->Release();
                }
                gs->Release();
            }
            ms->Release();
        }
        info_.title = mp4.title; info_.artist = mp4.artist; info_.album = mp4.album;
        return true;
    }
    const SrcInfo& info() const override { return info_; }
    size_t read_pcm(int32_t* out, size_t frames) override {
        com_for_this_thread();
        const size_t ch = (size_t)info_.channels;
        size_t done = 0;
        while (done < frames) {
            if (pendPos_ >= pend_.size() / ch) {
                if (eof_ || !fill()) break;
                continue;
            }
            size_t n = pend_.size() / ch - pendPos_;
            if (n > frames - done) n = frames - done;
            memcpy(out + done * ch, pend_.data() + pendPos_ * ch, n * ch * sizeof(int32_t));
            pendPos_ += n; done += n; pos_ += n;
        }
        return done;
    }
    bool seek(uint64_t unit) override {
        com_for_this_thread();
        PROPVARIANT v; PropVariantInit(&v);
        v.vt = VT_I8;
        v.hVal.QuadPart = (LONGLONG)((double)unit * 1e7 / info_.rate);
        HRESULT hr = reader_->SetCurrentPosition(GUID_NULL, v);
        if (FAILED(hr)) return false;
        pend_.clear(); pendPos_ = 0; eof_ = false;
        pos_ = unit; skipTo_ = (int64_t)unit;   // 移動先は少し手前になることがあるので、次に読んだときに端数を捨てる
        return true;
    }
private:
    bool read_format() {
        IMFMediaType* t = nullptr;
        if (FAILED(reader_->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &t)) || !t) return false;
        GUID sub = GUID_NULL; UINT32 ch = 0, rate = 0, bits = 0;
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        t->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
        t->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        t->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
        t->Release();
        outFloat_ = sub == MFAudioFormat_Float;
        if (!outFloat_ && sub != MFAudioFormat_PCM) return false;
        if (outFloat_ ? bits != 32 : (bits != 16 && bits != 24 && bits != 32)) return false;
        outBits_ = (int)bits;
        info_.channels = (int)ch;
        info_.rate = (double)rate;
        info_.bits = outFloat_ ? 24 : (int)bits;   // AAC にビット数は無いが、16bit に丸めずに渡すため 24bit 扱いにする
        return true;
    }
    // 次のかたまりを読んで pend_ に入れる。終わりなら false。
    bool fill() {
        const size_t ch = (size_t)info_.channels;
        for (;;) {
            DWORD flags = 0; LONGLONG ts = 0; IMFSample* s = nullptr;
            HRESULT hr = reader_->ReadSample((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, &ts, &s);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) { rel(s); eof_ = true; return false; }
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                const int c0 = info_.channels; const double r0 = info_.rate;
                if (!read_format() || info_.channels != c0 || info_.rate != r0) { rel(s); eof_ = true; return false; }   // 途中で形式が変わる曲は続けられない
            }
            if (!s) {
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { eof_ = true; return false; }
                continue;
            }
            IMFMediaBuffer* b = nullptr;
            pend_.clear(); pendPos_ = 0;
            if (SUCCEEDED(s->ConvertToContiguousBuffer(&b)) && b) {
                BYTE* p = nullptr; DWORD len = 0;
                if (SUCCEEDED(b->Lock(&p, nullptr, &len)) && p) {
                    const size_t bps = (size_t)outBits_ / 8;
                    const size_t n = len / bps / ch * ch;   // サンプル数 (チャンネルの端数は捨てる)
                    pend_.resize(n);
                    if (outFloat_) op_float_to_s32((const float*)p, pend_.data(), n);
                    else if (outBits_ == 16) { const int16_t* q = (const int16_t*)p; for (size_t i = 0; i < n; i++) pend_[i] = (int32_t)((uint32_t)(uint16_t)q[i] << 16); }
                    else if (outBits_ == 24) { for (size_t i = 0; i < n; i++) pend_[i] = (int32_t)((uint32_t)p[i * 3] << 8 | (uint32_t)p[i * 3 + 1] << 16 | (uint32_t)p[i * 3 + 2] << 24); }
                    else memcpy(pend_.data(), p, n * 4);
                    b->Unlock();
                }
                b->Release();
            }
            s->Release();
            if (skipTo_ >= 0) {
                // シークの直後: このかたまりの先頭が移動先より手前なら、その分を捨てる
                int64_t first = (int64_t)((double)ts * info_.rate / 1e7 + 0.5);
                int64_t drop = skipTo_ - first;
                const int64_t have = (int64_t)(pend_.size() / ch);
                if (drop >= have) { pend_.clear(); continue; }   // まるごと手前
                if (drop > 0) pendPos_ = (size_t)drop;
                skipTo_ = -1;
            }
            if (!pend_.empty()) return true;
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { eof_ = true; return false; }
        }
    }
    IMFSourceReader* reader_ = nullptr;
    SrcInfo info_;
    bool outFloat_ = false; int outBits_ = 16;
    std::vector<int32_t> pend_; size_t pendPos_ = 0;
    uint64_t pos_ = 0; int64_t skipTo_ = -1;
    bool eof_ = false;
};
} // namespace

Decoder* op_new_m4a(std::unique_ptr<ByteSource>& src, std::wstring& err) {
    MfDecoder* d = new MfDecoder();
    if (!d->open(src, err)) { delete d; return nullptr; }
    return d;
}
