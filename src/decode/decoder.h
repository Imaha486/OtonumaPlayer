// decoder.h - 音楽ファイルの読み取り (FLAC / WAV / DSF / DFF / MP3 / M4A / Ogg Vorbis)
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <stdint.h>
#include <string>
#include <memory>
#include <vector>

// ファイルの読み口。メモリに全部読み込む方式と、その都度読む方式がある。
class ByteSource {
public:
    virtual ~ByteSource() {}
    virtual size_t read(void* dst, size_t n) = 0;
    virtual bool seek(uint64_t pos) = 0;
    virtual uint64_t tell() const = 0;
    virtual uint64_t size() const = 0;
    virtual bool in_memory() const = 0;
};

// toMemory: ファイル全体をメモリに読み込む (lockMem なら物理メモリに固定を試みる)
// memLimit を超える大きさのファイルは、toMemory でもその都度読む方式になる。
std::unique_ptr<ByteSource> op_open_source(const std::wstring& path, bool toMemory, bool lockMem,
                                           uint64_t memLimit, std::wstring& err);

struct SrcInfo {
    bool dsd = false;
    double rate = 0;          // PCM: サンプルレート / DSD: 1bit のレート (2822400 など)
    int channels = 2;
    int bits = 16;            // PCM の量子化ビット数 (DSD は 1)
    bool isFloat = false;
    bool lossy = false;       // 圧縮音源 (MP3 / AAC / Vorbis)。ビット数は決まっていないので bits は目安 (24)
    uint64_t total = 0;       // PCM: フレーム数 / DSD: チャンネルあたりのバイト数 (1 バイト = 8 サンプル)
    std::wstring codec;       // "FLAC" "WAV" "DSF" "DFF" "MP3" "AAC" "ALAC" "Vorbis"
    std::wstring title, artist, album;
    bool converted = false;   // DSD を PCM に変換して渡している
    // 再生位置の単位 (PCM: 1 フレーム, DSD: 1 バイト) が 1 秒にいくつあるか
    double units_per_sec() const { return dsd ? rate / 8.0 : rate; }
};

class Decoder {
public:
    virtual ~Decoder() {}
    virtual const SrcInfo& info() const = 0;
    // PCM: 上位詰め 32bit・インターリーブ (チャンネル数はファイルのまま)。読めたフレーム数を返す。
    virtual size_t read_pcm(int32_t* out, size_t frames) { (void)out; (void)frames; return 0; }
    // DSD: 1 バイト = 8 サンプル (古いサンプルが上位ビット)・チャンネルごとにインターリーブ。
    //      読めた「チャンネルあたりのバイト数」を返す。
    virtual size_t read_dsd(uint8_t* out, size_t bytesPerCh) { (void)out; (void)bytesPerCh; return 0; }
    virtual bool seek(uint64_t unit) = 0;
};

// 拡張子ではなく中身で判定して開く
std::unique_ptr<Decoder> op_open_decoder(std::unique_ptr<ByteSource> src, std::wstring& err);

Decoder* op_new_flac(std::unique_ptr<ByteSource>& src, std::wstring& err);
Decoder* op_new_wav(std::unique_ptr<ByteSource>& src, std::wstring& err);
Decoder* op_new_dsf(std::unique_ptr<ByteSource>& src, std::wstring& err);
Decoder* op_new_dff(std::unique_ptr<ByteSource>& src, std::wstring& err);
Decoder* op_new_mp3(std::unique_ptr<ByteSource>& src, std::wstring& err);      // dr_mp3
Decoder* op_new_vorbis(std::unique_ptr<ByteSource>& src, std::wstring& err);   // stb_vorbis
Decoder* op_new_m4a(std::unique_ptr<ByteSource>& src, std::wstring& err);      // Windows の Media Foundation (AAC / Apple Lossless)

// 浮動小数 (±1.0) のサンプルを上位詰め 32bit にする (圧縮音源のデコード結果用。範囲を超えた分は頭打ち)
inline void op_float_to_s32(const float* in, int32_t* out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        double v = (double)in[i] * 2147483648.0;
        out[i] = v >= 2147483647.0 ? 2147483647 : v <= -2147483648.0 ? (int32_t)(-2147483647 - 1) : (int32_t)(v < 0 ? v - 0.5 : v + 0.5);
    }
}

// ---- CUE シート ----
// CUE の 1 トラックは「CUE のパス*トラック番号」(例: C:\\music\\album.cue*03) という名前で扱う。
struct CueList {
    struct Item { std::wstring vpath; int number = 0; std::wstring title, performer; };
    std::vector<Item> items;           // オーディオトラックだけ
    std::vector<std::wstring> files;   // CUE が指しているファイル (BIN / WAV / FLAC)
    std::wstring album, performer;
};
bool op_cue_list(const std::wstring& cuePath, CueList& out, std::wstring& err);
bool op_is_cue_vpath(const std::wstring& path, std::wstring* cuePath = nullptr, int* track = nullptr);

// ファイルまたは CUE のトラックを開く。cueGaps: CUE のプリギャップ (PREGAP の無音など) を再現する。
std::unique_ptr<Decoder> op_open_path(const std::wstring& path, bool toMemory, bool lockMem, uint64_t memLimit,
                                      bool cueGaps, bool* inMem, std::wstring& err);

// DSD を PCM に変換して読むデコーダーで包む / 元に戻す (DSD でなければ何もしない)
std::unique_ptr<Decoder> op_dsd_to_pcm(std::unique_ptr<Decoder> d);
std::unique_ptr<Decoder> op_dsd_unwrap(std::unique_ptr<Decoder> d);

// 対応する拡張子か (関連付け・フォルダ内の次の曲探しに使う)
bool op_is_supported_ext(const std::wstring& path);
