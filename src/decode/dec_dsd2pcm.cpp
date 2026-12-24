// dec_dsd2pcm.cpp - DSD を PCM に変換する (WASAPI 共有など、DSD をそのまま送れない出力先用)
//
// DSD (1bit) にローパスフィルターをかけながら間引いて、88.2 kHz (48k 系の DSD なら 96 kHz) の PCM にする。
// フィルターは窓関数法 (カイザー窓) の FIR。1 バイト (8 サンプル) 単位の表引きで計算する。
#include "../common/lang.h"
#include "decoder.h"
#include <algorithm>
#include <vector>
#include <cmath>
#include <cstring>

namespace {
double bessel_i0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 60; k++) { term *= (x / (2.0 * k)) * (x / (2.0 * k)); sum += term; if (term < 1e-12 * sum) break; }
    return sum;
}

class DsdPcmDecoder : public Decoder {
public:
    explicit DsdPcmDecoder(std::unique_ptr<Decoder> in) : in_(std::move(in)) {
        const SrcInfo& si = in_->info();
        nch_ = si.channels;
        // 出力 1 フレームあたりの DSD バイト数 (DSD64 なら 4 バイト = 32 サンプル → 88.2 kHz)
        bpo_ = (int)(si.rate / 8.0 / 88200.0 + 0.5);
        if (bpo_ < 1) bpo_ = 1;
        const int decim = bpo_ * 8;
        tb_ = bpo_ * 16;                      // フィルター長 (バイト)。タップ数 = tb_ * 8
        const int taps = tb_ * 8;
        // カットオフは出力のナイキスト周波数の少し下。20 kHz までは平坦で、折り返して可聴域に落ちる成分を十分に落とす。
        std::vector<double> h((size_t)taps);
        const double fc = 0.5 / decim * 0.9, beta = 9.0, i0b = bessel_i0(beta), mid = (taps - 1) / 2.0;
        const double pi = 3.14159265358979323846;
        double sum = 0;
        for (int i = 0; i < taps; i++) {
            double t = i - mid;
            double sinc = t == 0 ? 2 * fc : std::sin(2 * pi * fc * t) / (pi * t);
            double r = t / mid;
            double w = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
            h[(size_t)i] = sinc * w; sum += h[(size_t)i];
        }
        // +6 dB: SACD の基準レベル (0 dB = 変調度 50%) を PCM のフルスケールに合わせる慣例
        const double gain = 2.0 / sum;
        table_.resize((size_t)tb_ * 256);
        for (int j = 0; j < tb_; j++)
            for (int v = 0; v < 256; v++) {
                double a = 0;
                for (int b = 0; b < 8; b++) a += h[(size_t)(j * 8 + b)] * ((v & (0x80 >> b)) ? 1.0 : -1.0);
                table_[(size_t)j * 256 + v] = (float)(a * gain);
            }
        info_ = si;
        info_.dsd = false;
        info_.rate = si.rate / 8.0 / bpo_;
        info_.bits = 32;
        info_.isFloat = false;
        info_.total = si.total / (uint64_t)bpo_;
        info_.codec = si.codec + TR(L"→PCM");
        info_.converted = true;
    }
    std::unique_ptr<Decoder> release_inner() { return std::move(in_); }
    const SrcInfo& info() const override { return info_; }

    size_t read_pcm(int32_t* out, size_t frames) override {
        uint64_t left = info_.total - cur_;
        if (frames > left) frames = (size_t)left;
        if (!frames) return 0;
        // 必要な範囲 [cur*bpo, cur*bpo + (frames-1)*bpo + tb) のバイトをそろえる
        const uint64_t start = cur_ * (uint64_t)bpo_;
        const size_t need = (frames - 1) * (size_t)bpo_ + (size_t)tb_;
        if (bufStart_ != start) {
            if (start > bufStart_ && start - bufStart_ < bufLen_) {
                size_t drop = (size_t)(start - bufStart_);
                memmove(buf_.data(), buf_.data() + drop * nch_, (bufLen_ - drop) * (size_t)nch_);
                bufLen_ -= drop;
            } else bufLen_ = 0;
            bufStart_ = start;
        }
        if (buf_.size() < need * (size_t)nch_) buf_.resize(need * (size_t)nch_);
        while (bufLen_ < need) {
            size_t got = eof_ ? 0 : in_->read_dsd(buf_.data() + bufLen_ * nch_, need - bufLen_);
            if (got == 0) {   // 曲の終わりから先は DSD の無音パターンで埋める
                eof_ = true;
                memset(buf_.data() + bufLen_ * nch_, 0x69, (need - bufLen_) * (size_t)nch_);
                bufLen_ = need;
                break;
            }
            bufLen_ += got;
        }
        const float* T = table_.data();
        for (size_t f = 0; f < frames; f++) {
            const uint8_t* p = buf_.data() + f * (size_t)bpo_ * nch_;
            for (int c = 0; c < nch_; c++) {
                double acc = 0;
                const uint8_t* q = p + c;
                for (int j = 0; j < tb_; j++, q += nch_) acc += T[(size_t)j * 256 + *q];
                double v = acc * 2147483648.0;
                if (v > 2147483647.0) v = 2147483647.0;
                if (v < -2147483648.0) v = -2147483648.0;
                out[f * (size_t)nch_ + c] = (int32_t)std::llround(v);
            }
        }
        cur_ += frames;
        return frames;
    }
    bool seek(uint64_t unit) override {
        if (unit > info_.total) unit = info_.total;
        if (!in_->seek(unit * (uint64_t)bpo_)) return false;
        cur_ = unit; bufStart_ = unit * (uint64_t)bpo_; bufLen_ = 0; eof_ = false;
        return true;
    }
private:
    std::unique_ptr<Decoder> in_;
    SrcInfo info_;
    int nch_ = 2, bpo_ = 4, tb_ = 64;
    std::vector<float> table_;
    std::vector<uint8_t> buf_;
    uint64_t bufStart_ = 0, cur_ = 0;
    size_t bufLen_ = 0;
    bool eof_ = false;
};
} // namespace

std::unique_ptr<Decoder> op_dsd_to_pcm(std::unique_ptr<Decoder> d) {
    if (!d || !d->info().dsd) return d;
    return std::unique_ptr<Decoder>(new DsdPcmDecoder(std::move(d)));
}

std::unique_ptr<Decoder> op_dsd_unwrap(std::unique_ptr<Decoder> d) {
    if (!d || !d->info().converted) return d;
    std::unique_ptr<Decoder> inner = static_cast<DsdPcmDecoder*>(d.get())->release_inner();
    if (inner) inner->seek(0);
    return inner;
}
