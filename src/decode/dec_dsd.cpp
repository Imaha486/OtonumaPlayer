// dec_dsd.cpp - DSF / DFF (DSDIFF、非圧縮のみ)
#include "../common/lang.h"
#include "decoder.h"
#include <algorithm>
#include <vector>
#include <cstring>

namespace {
uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
uint64_t le64(const uint8_t* p) { return le32(p) | ((uint64_t)le32(p + 4) << 32); }
uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
uint64_t be64(const uint8_t* p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }
uint16_t be16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }

uint8_t g_rev[256];
struct RevInit { RevInit() { for (int i = 0; i < 256; i++) { uint8_t r = 0; for (int b = 0; b < 8; b++) if (i & (1 << b)) r |= (uint8_t)(0x80 >> b); g_rev[i] = r; } } } g_revInit;

// ---- DSF: チャンネルごとに 4096 バイトのブロックが交互に並ぶ ----
class DsfDecoder : public Decoder {
public:
    explicit DsfDecoder(std::unique_ptr<ByteSource>& src) : src_(std::move(src)) {}
    bool open(std::wstring& err) {
        uint8_t h[28 + 52 + 12];
        if (src_->read(h, sizeof h) != sizeof h || memcmp(h, "DSD ", 4) || memcmp(h + 28, "fmt ", 4)) { err = TR(L"DSF として読めません"); return false; }
        uint64_t fmtSize = le64(h + 32);
        const uint8_t* f = h + 28 + 12;
        uint32_t formatId = le32(f + 4);
        info_.channels = (int)le32(f + 12);
        info_.rate = (double)le32(f + 16);
        uint32_t bps = le32(f + 20);
        uint64_t samples = le64(f + 24);
        block_ = le32(f + 32);
        if (formatId != 0) { err = TR(L"圧縮された DSF には対応していません"); return false; }
        if (info_.channels < 1 || info_.channels > 8 || info_.rate < 1e6 || block_ == 0 || block_ > (1u << 20) || (bps != 1 && bps != 8)) { err = TR(L"DSF のヘッダが不正です"); return false; }
        lsbFirst_ = bps == 1;
        uint64_t pos = 28 + fmtSize;
        uint8_t d[12];
        if (!src_->seek(pos) || src_->read(d, 12) != 12 || memcmp(d, "data", 4)) { err = TR(L"DSF の data チャンクがありません"); return false; }
        dataPos_ = pos + 12;
        uint64_t dataBytes = le64(d + 4) >= 12 ? le64(d + 4) - 12 : 0;
        uint64_t left = src_->size() - dataPos_;
        if (dataBytes == 0 || dataBytes > left) dataBytes = left;
        uint64_t perCh = dataBytes / (uint64_t)info_.channels;
        info_.total = (samples + 7) / 8;
        if (info_.total == 0 || info_.total > perCh) info_.total = perCh;
        info_.dsd = true; info_.bits = 1; info_.codec = L"DSF";
        buf_.resize((size_t)block_ * info_.channels);
        blockIdx_ = ~0ull;
        return true;
    }
    const SrcInfo& info() const override { return info_; }
    size_t read_dsd(uint8_t* out, size_t n) override {
        const int nch = info_.channels;
        size_t done = 0;
        while (done < n && cur_ < info_.total) {
            uint64_t bi = cur_ / block_;
            if (bi != blockIdx_ && !load(bi)) break;
            size_t off = (size_t)(cur_ % block_);
            size_t k = std::min<uint64_t>(std::min<uint64_t>(n - done, block_ - off), info_.total - cur_);
            if (k > bufValid_ - std::min(bufValid_, off)) k = bufValid_ - std::min(bufValid_, off);
            if (!k) break;
            for (int c = 0; c < nch; c++) {
                const uint8_t* s = buf_.data() + (size_t)c * block_ + off;
                uint8_t* d = out + done * nch + c;
                if (lsbFirst_) for (size_t i = 0; i < k; i++, d += nch) *d = g_rev[s[i]];
                else for (size_t i = 0; i < k; i++, d += nch) *d = s[i];
            }
            done += k; cur_ += k;
        }
        return done;
    }
    bool seek(uint64_t unit) override { cur_ = unit > info_.total ? info_.total : unit; return true; }
private:
    bool load(uint64_t bi) {
        uint64_t p = dataPos_ + bi * (uint64_t)block_ * info_.channels;
        if (!src_->seek(p)) return false;
        size_t got = src_->read(buf_.data(), buf_.size());
        // 最後のブロックが途中で切れているファイルもあるので、チャンネル全部が揃っている分だけ使う
        if (got == buf_.size()) bufValid_ = block_;
        else {
            size_t lastStart = (size_t)(info_.channels - 1) * block_;
            bufValid_ = got > lastStart ? got - lastStart : 0;
        }
        blockIdx_ = bi;
        return bufValid_ > 0;
    }
    std::unique_ptr<ByteSource> src_;
    SrcInfo info_;
    uint64_t dataPos_ = 0, cur_ = 0, blockIdx_ = ~0ull;
    uint32_t block_ = 4096;
    size_t bufValid_ = 0;
    bool lsbFirst_ = true;
    std::vector<uint8_t> buf_;
};

// ---- DFF (DSDIFF): 1 バイトずつチャンネル交互・上位ビットが先 ----
class DffDecoder : public Decoder {
public:
    explicit DffDecoder(std::unique_ptr<ByteSource>& src) : src_(std::move(src)) {}
    bool open(std::wstring& err) {
        uint8_t h[16];
        if (src_->read(h, 16) != 16 || memcmp(h, "FRM8", 4) || memcmp(h + 12, "DSD ", 4)) { err = TR(L"DFF として読めません"); return false; }
        uint64_t pos = 16, end = src_->size();
        bool haveProp = false;
        while (pos + 12 <= end) {
            uint8_t c[12];
            if (!src_->seek(pos) || src_->read(c, 12) != 12) break;
            uint64_t size = be64(c + 4);
            pos += 12;
            if (!memcmp(c, "PROP", 4)) {
                uint8_t t[4];
                if (src_->read(t, 4) == 4 && !memcmp(t, "SND ", 4)) {
                    uint64_t p = pos + 4, pe = pos + size;
                    while (p + 12 <= pe) {
                        uint8_t s[12];
                        if (!src_->seek(p) || src_->read(s, 12) != 12) break;
                        uint64_t ss = be64(s + 4);
                        uint8_t v[8] = {0};
                        src_->read(v, (size_t)std::min<uint64_t>(ss, 8));
                        if (!memcmp(s, "FS  ", 4)) info_.rate = (double)be32(v);
                        else if (!memcmp(s, "CHNL", 4)) info_.channels = be16(v);
                        else if (!memcmp(s, "CMPR", 4)) { if (memcmp(v, "DSD ", 4)) { err = TR(L"DST 圧縮の DFF には対応していません"); return false; } }
                        p += 12 + ss + (ss & 1);
                    }
                    haveProp = true;
                }
            } else if (!memcmp(c, "DSD ", 4)) {
                dataPos_ = pos;
                if (size > end - pos) size = end - pos;
                dataSize_ = size;
                break;
            } else if (!memcmp(c, "DST ", 4)) {
                err = TR(L"DST 圧縮の DFF には対応していません"); return false;
            }
            pos += size + (size & 1);
        }
        if (!haveProp || !dataPos_ || info_.channels < 1 || info_.channels > 8 || info_.rate < 1e6) { err = TR(L"DFF のヘッダが不正です"); return false; }
        info_.total = dataSize_ / (uint64_t)info_.channels;
        info_.dsd = true; info_.bits = 1; info_.codec = L"DFF";
        src_->seek(dataPos_);
        return true;
    }
    const SrcInfo& info() const override { return info_; }
    size_t read_dsd(uint8_t* out, size_t n) override {
        uint64_t left = info_.total - cur_;
        if (n > left) n = (size_t)left;
        if (!n) return 0;
        size_t got = src_->read(out, n * (size_t)info_.channels) / (size_t)info_.channels;
        cur_ += got;
        return got;
    }
    bool seek(uint64_t unit) override {
        if (unit > info_.total) unit = info_.total;
        if (!src_->seek(dataPos_ + unit * (uint64_t)info_.channels)) return false;
        cur_ = unit;
        return true;
    }
private:
    std::unique_ptr<ByteSource> src_;
    SrcInfo info_;
    uint64_t dataPos_ = 0, dataSize_ = 0, cur_ = 0;
};
} // namespace

Decoder* op_new_dsf(std::unique_ptr<ByteSource>& src, std::wstring& err) {
    DsfDecoder* d = new DsfDecoder(src);
    if (!d->open(err)) { delete d; return nullptr; }
    return d;
}
Decoder* op_new_dff(std::unique_ptr<ByteSource>& src, std::wstring& err) {
    DffDecoder* d = new DffDecoder(src);
    if (!d->open(err)) { delete d; return nullptr; }
    return d;
}
