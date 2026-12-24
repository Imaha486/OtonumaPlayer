// dec_flac.cpp - FLAC (dr_flac を使用。パブリックドメイン / MIT-0)
#include "../common/lang.h"
#include "decoder.h"
#include <vector>
#include <cstring>
#include <string.h>

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4244 4267 4456 4457 4996)
#endif
#include "dr_flac.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace {
std::wstring utf8_to_w(const char* s, size_t n) {
    if (!n) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, s, (int)n, nullptr, 0);
    std::wstring w((size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, (int)n, &w[0], len);
    return w;
}

class FlacDecoder : public Decoder {
public:
    explicit FlacDecoder(std::unique_ptr<ByteSource>& src) : src_(std::move(src)) {}
    ~FlacDecoder() override { if (f_) drflac_close(f_); }
    bool open(std::wstring& err) {
        f_ = drflac_open_with_metadata(s_read, s_seek, s_tell, s_meta, this, nullptr);
        if (!f_) { err = TR(L"FLAC として読めません"); return false; }
        info_.dsd = false;
        info_.rate = (double)f_->sampleRate;
        info_.channels = (int)f_->channels;
        info_.bits = (int)f_->bitsPerSample;
        info_.total = f_->totalPCMFrameCount;
        info_.codec = L"FLAC";
        if (info_.channels < 1 || info_.rate <= 0) { err = TR(L"FLAC のヘッダが不正です"); return false; }
        return true;
    }
    const SrcInfo& info() const override { return info_; }
    size_t read_pcm(int32_t* out, size_t frames) override {
        // dr_flac の s32 出力は上位詰め (16bit なら下位 16bit が 0)
        return (size_t)drflac_read_pcm_frames_s32(f_, frames, out);
    }
    bool seek(uint64_t unit) override { return drflac_seek_to_pcm_frame(f_, unit) != 0; }
private:
    static size_t s_read(void* u, void* dst, size_t n) { return ((FlacDecoder*)u)->src_->read(dst, n); }
    static drflac_bool32 s_seek(void* u, int off, drflac_seek_origin org) {
        ByteSource* s = ((FlacDecoder*)u)->src_.get();
        int64_t base = org == DRFLAC_SEEK_SET ? 0 : (org == DRFLAC_SEEK_CUR ? (int64_t)s->tell() : (int64_t)s->size());
        int64_t p = base + off;
        if (p < 0) return DRFLAC_FALSE;
        return s->seek((uint64_t)p) ? DRFLAC_TRUE : DRFLAC_FALSE;
    }
    static drflac_bool32 s_tell(void* u, drflac_int64* cur) { *cur = (drflac_int64)((FlacDecoder*)u)->src_->tell(); return DRFLAC_TRUE; }
    static void s_meta(void* u, drflac_metadata* m) {
        FlacDecoder* self = (FlacDecoder*)u;
        if (m->type != DRFLAC_METADATA_BLOCK_TYPE_VORBIS_COMMENT) return;
        drflac_vorbis_comment_iterator it;
        drflac_init_vorbis_comment_iterator(&it, m->data.vorbis_comment.commentCount, m->data.vorbis_comment.pComments);
        drflac_uint32 len = 0; const char* c;
        while ((c = drflac_next_vorbis_comment(&it, &len)) != nullptr) {
            auto take = [&](const char* key, std::wstring& dst) {
                size_t kl = strlen(key);
                if (len > kl && !_strnicmp(c, key, kl) && dst.empty()) dst = utf8_to_w(c + kl, len - kl);
            };
            take("TITLE=", self->info_.title);
            take("ARTIST=", self->info_.artist);
            take("ALBUM=", self->info_.album);
        }
    }
    std::unique_ptr<ByteSource> src_;
    drflac* f_ = nullptr;
    SrcInfo info_;
};
} // namespace

Decoder* op_new_flac(std::unique_ptr<ByteSource>& src, std::wstring& err) {
    FlacDecoder* d = new FlacDecoder(src);
    if (!d->open(err)) { delete d; return nullptr; }
    return d;
}
