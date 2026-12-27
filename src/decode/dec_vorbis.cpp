// dec_vorbis.cpp - Ogg Vorbis (stb_vorbis を使用。パブリックドメイン / MIT)
//   stb_vorbis はメモリ上のデータから読むので、ファイル全体を一度メモリに読み込む。
#include "../common/lang.h"
#include "decoder.h"
#include <vector>
#include <cstring>
#include <string.h>

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-value"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4244 4245 4267 4456 4457 4996 4100 4701 4703 4389 4127 4018 4706)
#endif
#include "stb_vorbis.c"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
// stb_vorbis が定義する短い名前のマクロが後ろに漏れないようにする
#undef L
#undef R
#undef C
#undef M
#undef PI
#undef TRUE_
#undef FALSE_

namespace {
std::wstring utf8_to_w(const char* s, size_t n) {
    if (!n) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, s, (int)n, nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring w((size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, (int)n, &w[0], len);
    return w;
}

class VorbisDecoder : public Decoder {
public:
    explicit VorbisDecoder(std::unique_ptr<ByteSource>& src) : src_(std::move(src)) {}
    ~VorbisDecoder() override { if (v_) stb_vorbis_close(v_); }
    bool open(std::wstring& err) {
        const uint64_t size = src_->size();
        if (size == 0 || size > 0x7FFFFFFFull) { err = TR(L"Ogg Vorbis として読めません"); return false; }
        data_.resize((size_t)size);
        src_->seek(0);
        size_t got = 0;
        while (got < data_.size()) {
            size_t n = src_->read(data_.data() + got, data_.size() - got);
            if (n == 0) break;
            got += n;
        }
        src_.reset();   // 読み終えたので元のファイルは閉じる
        int e = 0;
        v_ = stb_vorbis_open_memory(data_.data(), (int)got, &e, nullptr);
        if (!v_) { err = TR(L"Ogg Vorbis として読めません"); return false; }
        stb_vorbis_info vi = stb_vorbis_get_info(v_);
        info_.dsd = false;
        info_.rate = (double)vi.sample_rate;
        info_.channels = vi.channels;
        info_.bits = 24;                 // 圧縮音源にビット数は無いが、16bit に丸めずに渡すため 24bit 扱いにする
        info_.codec = L"Vorbis";
        info_.lossy = true;
        info_.total = (uint64_t)stb_vorbis_stream_length_in_samples64(v_);
        if (info_.channels < 1 || info_.rate <= 0 || info_.total == 0) { err = TR(L"Ogg Vorbis として読めません"); return false; }
        stb_vorbis_comment c = stb_vorbis_get_comment(v_);
        for (int i = 0; i < c.comment_list_length; i++) {
            const char* s = c.comment_list[i];
            if (!s) continue;
            const size_t len = strlen(s);
            auto take = [&](const char* key, std::wstring& dst) {
                size_t kl = strlen(key);
                if (len > kl && !_strnicmp(s, key, kl) && dst.empty()) dst = utf8_to_w(s + kl, len - kl);
            };
            take("TITLE=", info_.title);
            take("ARTIST=", info_.artist);
            take("ALBUM=", info_.album);
        }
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
            int got = stb_vorbis_get_samples_float_interleaved(v_, (int)ch, buf_.data(), (int)(want * ch));
            if (got <= 0) break;
            op_float_to_s32(buf_.data(), out + done * ch, (size_t)got * ch);
            done += (size_t)got;
        }
        return done;
    }
    bool seek(uint64_t unit) override {
        if (unit > 0xFFFFFFFFull) return false;
        return stb_vorbis_seek(v_, (unsigned int)unit) != 0;
    }
private:
    std::unique_ptr<ByteSource> src_;
    std::vector<unsigned char> data_;
    stb_vorbis* v_ = nullptr;
    SrcInfo info_;
    std::vector<float> buf_;
};
} // namespace

Decoder* op_new_vorbis(std::unique_ptr<ByteSource>& src, std::wstring& err) {
    VorbisDecoder* d = new VorbisDecoder(src);
    if (!d->open(err)) { delete d; return nullptr; }
    return d;
}
