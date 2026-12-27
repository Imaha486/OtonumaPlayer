// dec_mp3.cpp - MP3 (dr_mp3 を使用。パブリックドメイン / MIT-0)
//   曲名などは ID3v2 (無ければ ID3v1) から読む。
#include "../common/lang.h"
#include "decoder.h"
#include <vector>
#include <cstring>
#include <string.h>

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#define DR_MP3_FLOAT_OUTPUT   // 中で 16bit に丸めず、浮動小数のまま受け取る
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4244 4267 4456 4457 4996 4100 4701)
#endif
#include "dr_mp3.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace {

std::wstring from_cp(const uint8_t* p, size_t n, UINT cp) {
    if (!n) return std::wstring();
    int len = MultiByteToWideChar(cp, 0, (const char*)p, (int)n, nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring w((size_t)len, L'\0');
    MultiByteToWideChar(cp, 0, (const char*)p, (int)n, &w[0], len);
    return w;
}

std::wstring tidy(std::wstring w) {
    size_t z = w.find(L'\0');
    if (z != std::wstring::npos) w.resize(z);
    while (!w.empty() && (w.back() == L' ' || w.back() == L'\r' || w.back() == L'\n')) w.pop_back();
    size_t a = 0;
    while (a < w.size() && w[a] == L' ') a++;
    return w.substr(a);
}

// ID3v2 の文字フレームの中身 (先頭 1 バイトが文字コード)
std::wstring id3_text(const uint8_t* p, size_t n) {
    if (n < 2) return std::wstring();
    uint8_t enc = p[0];
    p++; n--;
    std::wstring w;
    if (enc == 1 || enc == 2) {   // UTF-16 (1 = BOM つき、2 = ビッグエンディアン)
        bool be = enc == 2;
        if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) { be = false; p += 2; n -= 2; }
        else if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) { be = true; p += 2; n -= 2; }
        w.resize(n / 2);
        for (size_t i = 0; i < w.size(); i++) w[i] = be ? (wchar_t)((p[i * 2] << 8) | p[i * 2 + 1]) : (wchar_t)(p[i * 2] | (p[i * 2 + 1] << 8));
    } else if (enc == 3) {
        w = from_cp(p, n, CP_UTF8);
    } else {
        // 決まりでは Latin-1 だが、日本語の曲はここにシフト JIS がそのまま入っていることが多いので、Windows の既定の文字コードで読む
        w = from_cp(p, n, CP_ACP);
    }
    return tidy(w);
}

class Mp3Decoder : public Decoder {
public:
    explicit Mp3Decoder(std::unique_ptr<ByteSource>& src) : src_(std::move(src)) {}
    ~Mp3Decoder() override { if (open_) drmp3_uninit(&mp3_); }
    bool open(std::wstring& err) {
        if (!drmp3_init(&mp3_, s_read, s_seek, s_tell, s_meta, this, nullptr)) { err = TR(L"MP3 として読めません"); return false; }
        open_ = true;
        info_.dsd = false;
        info_.rate = (double)mp3_.sampleRate;
        info_.channels = (int)mp3_.channels;
        info_.bits = 24;                 // 圧縮音源にビット数は無いが、16bit に丸めずに渡すため 24bit 扱いにする
        info_.codec = L"MP3";
        info_.lossy = true;
        if (info_.channels < 1 || info_.channels > 2 || info_.rate <= 0) { err = TR(L"MP3 のヘッダが不正です"); return false; }
        info_.total = drmp3_get_pcm_frame_count(&mp3_);   // 長さの情報が無いファイルでは全体を一度たどる
        if (info_.total == 0) { err = TR(L"MP3 として読めません"); return false; }
        return true;
    }
    const SrcInfo& info() const override { return info_; }
    size_t read_pcm(int32_t* out, size_t frames) override {
        const size_t ch = (size_t)info_.channels;
        size_t done = 0;
        while (done < frames) {
            size_t want = frames - done;
            if (want > 4096) want = 4096;
            if (buf_.size() < want * ch) buf_.resize(want * ch);
            size_t got = (size_t)drmp3_read_pcm_frames_f32(&mp3_, want, buf_.data());
            if (got == 0) break;
            op_float_to_s32(buf_.data(), out + done * ch, got * ch);
            done += got;
        }
        return done;
    }
    bool seek(uint64_t unit) override { return drmp3_seek_to_pcm_frame(&mp3_, unit) != 0; }
private:
    static size_t s_read(void* u, void* dst, size_t n) { return ((Mp3Decoder*)u)->src_->read(dst, n); }
    static drmp3_bool32 s_seek(void* u, int off, drmp3_seek_origin org) {
        ByteSource* s = ((Mp3Decoder*)u)->src_.get();
        int64_t base = org == DRMP3_SEEK_SET ? 0 : (org == DRMP3_SEEK_CUR ? (int64_t)s->tell() : (int64_t)s->size());
        int64_t p = base + off;
        if (p < 0) return DRMP3_FALSE;
        return s->seek((uint64_t)p) ? DRMP3_TRUE : DRMP3_FALSE;
    }
    static drmp3_bool32 s_tell(void* u, drmp3_int64* cur) { *cur = (drmp3_int64)((Mp3Decoder*)u)->src_->tell(); return DRMP3_TRUE; }
    static void s_meta(void* u, const drmp3_metadata* m) {
        Mp3Decoder* self = (Mp3Decoder*)u;
        const uint8_t* p = (const uint8_t*)m->pRawData;
        size_t n = m->rawDataSize;
        if (m->type == DRMP3_METADATA_TYPE_ID3V2) self->parse_id3v2(p, n);
        else if (m->type == DRMP3_METADATA_TYPE_ID3V1 && n >= 128 && !memcmp(p, "TAG", 3)) {
            // ID3v2 のほうが詳しいので、空いているところだけ埋める
            if (self->info_.title.empty()) self->info_.title = tidy(from_cp(p + 3, 30, CP_ACP));
            if (self->info_.artist.empty()) self->info_.artist = tidy(from_cp(p + 33, 30, CP_ACP));
            if (self->info_.album.empty()) self->info_.album = tidy(from_cp(p + 63, 30, CP_ACP));
        }
    }
    void parse_id3v2(const uint8_t* p, size_t n) {
        if (n < 10 || memcmp(p, "ID3", 3)) return;
        const int ver = p[3];
        const uint8_t flags = p[5];
        if (ver < 2 || ver > 4) return;
        if (flags & 0x80) return;   // 全体が非同期化されたタグ (まれ) は読まない
        size_t pos = 10;
        if ((flags & 0x40) && ver >= 3 && n >= 14) {   // 拡張ヘッダを飛ばす
            size_t ext = ver == 4 ? (((size_t)p[10] & 0x7F) << 21 | ((size_t)p[11] & 0x7F) << 14 | ((size_t)p[12] & 0x7F) << 7 | ((size_t)p[13] & 0x7F))
                                  : (((size_t)p[10] << 24 | (size_t)p[11] << 16 | (size_t)p[12] << 8 | (size_t)p[13]) + 4);
            pos += ext;
        }
        const size_t hdr = ver == 2 ? 6 : 10;
        while (pos + hdr <= n) {
            const uint8_t* f = p + pos;
            if (f[0] == 0) break;   // ここから先は詰め物
            size_t size;
            if (ver == 2) size = (size_t)f[3] << 16 | (size_t)f[4] << 8 | (size_t)f[5];
            else if (ver == 4) size = ((size_t)f[4] & 0x7F) << 21 | ((size_t)f[5] & 0x7F) << 14 | ((size_t)f[6] & 0x7F) << 7 | ((size_t)f[7] & 0x7F);
            else size = (size_t)f[4] << 24 | (size_t)f[5] << 16 | (size_t)f[6] << 8 | (size_t)f[7];
            if (size == 0 || pos + hdr + size > n) break;
            const uint8_t* body = f + hdr;
            auto is = [&](const char* id3, const char* id4) { return ver == 2 ? !memcmp(f, id3, 3) : !memcmp(f, id4, 4); };
            const bool plain = ver == 2 || (f[9] & 0xCF) == 0;   // 圧縮・暗号化されたフレームは読まない
            if (plain) {
                if (is("TT2", "TIT2") && info_.title.empty()) info_.title = id3_text(body, size);
                else if (is("TP1", "TPE1") && info_.artist.empty()) info_.artist = id3_text(body, size);
                else if (is("TAL", "TALB") && info_.album.empty()) info_.album = id3_text(body, size);
            }
            pos += hdr + size;
        }
    }
    std::unique_ptr<ByteSource> src_;
    drmp3 mp3_ = {};
    bool open_ = false;
    SrcInfo info_;
    std::vector<float> buf_;
};
} // namespace

Decoder* op_new_mp3(std::unique_ptr<ByteSource>& src, std::wstring& err) {
    Mp3Decoder* d = new Mp3Decoder(src);
    if (!d->open(err)) { delete d; return nullptr; }
    return d;
}
