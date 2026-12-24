// dec_wav.cpp - WAV (PCM 8/16/24/32bit 整数・32/64bit 浮動小数、RF64 対応)
#include "../common/lang.h"
#include "decoder.h"
#include <algorithm>
#include <vector>
#include <cstring>
#include <cmath>

namespace {
uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint64_t rd64(const uint8_t* p) { return rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

class WavDecoder : public Decoder {
public:
    explicit WavDecoder(std::unique_ptr<ByteSource>& src) : src_(std::move(src)) {}
    bool open(std::wstring& err) {
        uint8_t h[12];
        if (src_->read(h, 12) != 12) { err = TR(L"WAV として読めません"); return false; }
        bool rf64 = !memcmp(h, "RF64", 4);
        uint64_t ds64Data = 0; bool haveFmt = false;
        uint64_t pos = 12;
        for (;;) {
            uint8_t ch[8];
            if (!src_->seek(pos) || src_->read(ch, 8) != 8) break;
            uint64_t size = rd32(ch + 4);
            pos += 8;
            if (!memcmp(ch, "ds64", 4)) {
                uint8_t d[28];
                if (src_->read(d, 28) == 28) ds64Data = rd64(d + 8);
            } else if (!memcmp(ch, "fmt ", 4)) {
                uint8_t f[40] = {0};
                size_t n = (size_t)std::min<uint64_t>(size, 40);
                if (src_->read(f, n) != n || n < 16) { err = TR(L"WAV の fmt チャンクが不正です"); return false; }
                uint16_t tag = rd16(f);
                info_.channels = rd16(f + 2);
                info_.rate = rd32(f + 4);
                blockAlign_ = rd16(f + 12);
                info_.bits = rd16(f + 14);
                if (tag == 0xFFFE && n >= 26) { tag = rd16(f + 24); if (rd16(f + 18)) valid_ = rd16(f + 18); }
                if (tag == 3) info_.isFloat = true;
                else if (tag != 1) { err = TR(L"この WAV の圧縮形式には対応していません"); return false; }
                haveFmt = true;
            } else if (!memcmp(ch, "data", 4)) {
                if (!haveFmt) { err = TR(L"WAV の fmt チャンクがありません"); return false; }
                dataPos_ = pos;
                uint64_t left = src_->size() - pos;
                if (rf64 && size == 0xFFFFFFFFu && ds64Data) size = ds64Data;
                if (size == 0 || size > left) size = left;   // サイズが書かれていない WAV も読む
                dataSize_ = size;
                break;
            }
            pos += size + (size & 1);
        }
        if (!dataPos_) { err = TR(L"WAV の data チャンクがありません"); return false; }
        bytes_ = info_.bits / 8;
        if (info_.channels < 1 || info_.rate <= 0 || bytes_ < 1 || bytes_ > 8 || blockAlign_ != info_.channels * bytes_ ||
            (info_.isFloat && bytes_ != 4 && bytes_ != 8) || (!info_.isFloat && bytes_ > 4)) {
            err = TR(L"この WAV の形式には対応していません"); return false;
        }
        if (valid_ > 0 && valid_ < info_.bits && !info_.isFloat) info_.bits = valid_;
        info_.total = dataSize_ / (uint64_t)blockAlign_;
        info_.codec = L"WAV";
        src_->seek(dataPos_);
        return true;
    }
    const SrcInfo& info() const override { return info_; }
    size_t read_pcm(int32_t* out, size_t frames) override {
        uint64_t left = info_.total - cur_;
        if (frames > left) frames = (size_t)left;
        if (!frames) return 0;
        raw_.resize(frames * (size_t)blockAlign_);
        size_t got = src_->read(raw_.data(), raw_.size()) / (size_t)blockAlign_;
        size_t n = got * (size_t)info_.channels;
        const uint8_t* p = raw_.data();
        if (info_.isFloat) {
            for (size_t i = 0; i < n; i++, p += bytes_) {
                double v;
                if (bytes_ == 4) { float f; memcpy(&f, p, 4); v = f; } else memcpy(&v, p, 8);
                v *= 2147483648.0;
                if (!(v == v)) v = 0;
                if (v > 2147483647.0) v = 2147483647.0;
                if (v < -2147483648.0) v = -2147483648.0;
                out[i] = (int32_t)std::llround(v);
            }
        } else switch (bytes_) {
        case 1: for (size_t i = 0; i < n; i++) out[i] = (int32_t)((uint32_t)(p[i] ^ 0x80) << 24); break;
        case 2: for (size_t i = 0; i < n; i++, p += 2) out[i] = (int32_t)(((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 24)); break;
        case 3: for (size_t i = 0; i < n; i++, p += 3) out[i] = (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24)); break;
        case 4: memcpy(out, p, n * 4); break;
        }
        cur_ += got;
        return got;
    }
    bool seek(uint64_t unit) override {
        if (unit > info_.total) unit = info_.total;
        if (!src_->seek(dataPos_ + unit * (uint64_t)blockAlign_)) return false;
        cur_ = unit;
        return true;
    }
private:
    std::unique_ptr<ByteSource> src_;
    SrcInfo info_;
    uint64_t dataPos_ = 0, dataSize_ = 0, cur_ = 0;
    int blockAlign_ = 0, bytes_ = 0, valid_ = 0;
    std::vector<uint8_t> raw_;
};
} // namespace

Decoder* op_new_wav(std::unique_ptr<ByteSource>& src, std::wstring& err) {
    WavDecoder* d = new WavDecoder(src);
    if (!d->open(err)) { delete d; return nullptr; }
    return d;
}
