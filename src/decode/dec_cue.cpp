// dec_cue.cpp - CUE シート (BIN+CUE、WAV/FLAC+CUE) の読み取り
//
// CUE の 1 トラックを「元ファイルの一部の区間」として開く。
// トラックの区間は INDEX 01 から次のトラックの INDEX 01 まで。つまり次の曲のプリギャップ (INDEX 00〜01) は
// 前の曲の末尾に含まれる。CD プレーヤーと同じ区切り方で、続けて再生すれば元の音が 1 サンプルも欠けずにつながる。
#include "../common/lang.h"
#include "decoder.h"
#include <algorithm>
#include <vector>
#include <cstring>
#include <cwchar>

namespace {
struct CTrack {
    int number = 0;
    bool audio = false;
    int sector = 2352;
    std::wstring title, performer;
    int f0 = -1, f1 = -1;          // INDEX 00 / 01 があるファイル
    int64_t i0 = -1, i1 = -1;      // 位置 (1/75 秒単位)
    int64_t pregap = 0, postgap = 0;
};
struct CFile { std::wstring path, type; };
struct Sheet {
    std::vector<CFile> files;
    std::vector<CTrack> tracks;
    std::wstring title, performer;
};

std::wstring dir_of(const std::wstring& p) { size_t i = p.find_last_of(L"\\/"); return i == std::wstring::npos ? std::wstring() : p.substr(0, i + 1); }
bool exists(const std::wstring& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
std::wstring strip_ext(const std::wstring& p) {
    size_t d = p.find_last_of(L'.'), s = p.find_last_of(L"\\/");
    return (d == std::wstring::npos || (s != std::wstring::npos && d < s)) ? p : p.substr(0, d);
}
const wchar_t* ext_of(const std::wstring& p) { size_t d = p.find_last_of(L'.'); return d == std::wstring::npos ? L"" : p.c_str() + d; }

bool valid_utf8(const std::string& s) {
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        int k = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (k < 0 || i + k >= n + (k == 0 ? 1 : 0)) return false;
        for (int j = 1; j <= k; j++) if (((unsigned char)s[i + j] & 0xC0) != 0x80) return false;
        i += (size_t)k + 1;
    }
    return true;
}

// CUE のテキストを読む。UTF-8 / UTF-16 (BOM 付き) / それ以外は Windows の既定の文字コード (日本語なら Shift_JIS)
bool read_text(const std::wstring& path, std::wstring& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz; sz.QuadPart = 0; GetFileSizeEx(h, &sz);
    if (sz.QuadPart > (4 << 20)) { CloseHandle(h); return false; }
    std::string raw((size_t)sz.QuadPart, '\0');
    DWORD got = 0;
    if (!raw.empty()) ReadFile(h, &raw[0], (DWORD)raw.size(), &got, nullptr);
    CloseHandle(h);
    raw.resize(got);
    if (raw.size() >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) {
        out.assign((const wchar_t*)(raw.data() + 2), (raw.size() - 2) / 2);
        return true;
    }
    UINT cp = CP_ACP; size_t skip = 0;
    if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF) { cp = CP_UTF8; skip = 3; }
    else if (valid_utf8(raw)) cp = CP_UTF8;
    int len = MultiByteToWideChar(cp, 0, raw.data() + skip, (int)(raw.size() - skip), nullptr, 0);
    out.assign((size_t)len, L'\0');
    if (len) MultiByteToWideChar(cp, 0, raw.data() + skip, (int)(raw.size() - skip), &out[0], len);
    return true;
}

// 1 行を単語に分ける ("..." はひとまとまり)
std::vector<std::wstring> tokens(const std::wstring& line) {
    std::vector<std::wstring> t;
    size_t i = 0, n = line.size();
    while (i < n) {
        while (i < n && (line[i] == L' ' || line[i] == L'\t')) i++;
        if (i >= n) break;
        if (line[i] == L'"') {
            size_t e = line.find(L'"', i + 1);
            if (e == std::wstring::npos) e = n;
            t.push_back(line.substr(i + 1, e - i - 1));
            i = e + 1;
        } else {
            size_t e = i;
            while (e < n && line[e] != L' ' && line[e] != L'\t') e++;
            t.push_back(line.substr(i, e - i));
            i = e;
        }
    }
    return t;
}

int64_t msf(const std::wstring& s) {
    int m = 0, sec = 0, f = 0;
    if (swscanf(s.c_str(), L"%d:%d:%d", &m, &sec, &f) != 3) return -1;
    return ((int64_t)m * 60 + sec) * 75 + f;
}

int sector_size(const std::wstring& mode) {
    if (!_wcsicmp(mode.c_str(), L"MODE1/2048") || !_wcsicmp(mode.c_str(), L"MODE2/2048")) return 2048;
    if (!_wcsicmp(mode.c_str(), L"MODE2/2336") || !_wcsicmp(mode.c_str(), L"CDI/2336")) return 2336;
    if (!_wcsicmp(mode.c_str(), L"MODE2/2324")) return 2324;
    if (!_wcsicmp(mode.c_str(), L"CDG")) return 2448;
    return 2352;
}

// CUE に書かれた名前のファイルが無いとき、拡張子違い (wav と書いてあるが実物は flac など) を探す
std::wstring resolve_file(const std::wstring& cuePath, const std::wstring& name) {
    std::wstring p = (name.size() > 2 && (name[1] == L':' || name.compare(0, 2, L"\\\\") == 0)) ? name : dir_of(cuePath) + name;
    if (exists(p)) return p;
    size_t s = name.find_last_of(L"\\/");
    std::wstring local = dir_of(cuePath) + (s == std::wstring::npos ? name : name.substr(s + 1));
    if (exists(local)) return local;
    static const wchar_t* alt[] = { L".flac", L".wav", L".bin", L".img" };
    for (auto e : alt) { std::wstring q = strip_ext(local) + e; if (exists(q)) return q; }
    for (auto e : alt) { std::wstring q = strip_ext(cuePath) + e; if (exists(q)) return q; }
    return p;
}

bool parse(const std::wstring& cuePath, Sheet& sh, std::wstring& err) {
    std::wstring text;
    if (!read_text(cuePath, text)) { err = TR(L"CUE ファイルを読めません"); return false; }
    int curFile = -1;
    CTrack* tr = nullptr;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t e = text.find_first_of(L"\r\n", pos);
        if (e == std::wstring::npos) e = text.size();
        std::vector<std::wstring> t = tokens(text.substr(pos, e - pos));
        pos = e + 1;
        if (t.empty()) continue;
        const wchar_t* c = t[0].c_str();
        if (!_wcsicmp(c, L"FILE") && t.size() >= 2) {
            CFile f; f.path = resolve_file(cuePath, t[1]); f.type = t.size() >= 3 ? t[2] : L"BINARY";
            sh.files.push_back(f); curFile = (int)sh.files.size() - 1;
        } else if (!_wcsicmp(c, L"TRACK") && t.size() >= 3) {
            CTrack n; n.number = _wtoi(t[1].c_str());
            n.audio = !_wcsicmp(t[2].c_str(), L"AUDIO");
            n.sector = sector_size(t[2]);
            sh.tracks.push_back(n); tr = &sh.tracks.back();
        } else if (!_wcsicmp(c, L"INDEX") && t.size() >= 3 && tr && curFile >= 0) {
            int no = _wtoi(t[1].c_str()); int64_t v = msf(t[2]);
            if (v >= 0 && no == 0) { tr->f0 = curFile; tr->i0 = v; }
            if (v >= 0 && no == 1) { tr->f1 = curFile; tr->i1 = v; }
        } else if (!_wcsicmp(c, L"PREGAP") && t.size() >= 2 && tr) { int64_t v = msf(t[1]); if (v > 0) tr->pregap = v; }
        else if (!_wcsicmp(c, L"POSTGAP") && t.size() >= 2 && tr) { int64_t v = msf(t[1]); if (v > 0) tr->postgap = v; }
        else if (!_wcsicmp(c, L"TITLE") && t.size() >= 2) { (tr ? tr->title : sh.title) = t[1]; }
        else if (!_wcsicmp(c, L"PERFORMER") && t.size() >= 2) { (tr ? tr->performer : sh.performer) = t[1]; }
    }
    if (sh.tracks.empty() || sh.files.empty()) { err = TR(L"CUE にトラックがありません"); return false; }
    return true;
}

bool is_raw(const CFile& f) {
    if (!_wcsicmp(f.type.c_str(), L"BINARY") || !_wcsicmp(f.type.c_str(), L"MOTOROLA")) return true;
    const wchar_t* e = ext_of(f.path);
    return !_wcsicmp(e, L".bin") || !_wcsicmp(e, L".img") || !_wcsicmp(e, L".raw");
}

// BIN の中で、時刻 t (1/75 秒単位) が何バイト目か。途中にデータトラック (セクタ長が違う) があっても正しく数える。
int64_t byte_at(const Sheet& sh, int file, int64_t t) {
    struct Pt { int64_t t; int sector; };
    std::vector<Pt> pts;
    for (auto& k : sh.tracks) {
        if (k.f0 == file && k.i0 >= 0) pts.push_back({ k.i0, k.sector });
        if (k.f1 == file && k.i1 >= 0) pts.push_back({ k.i1, k.sector });
    }
    std::sort(pts.begin(), pts.end(), [](const Pt& a, const Pt& b) { return a.t < b.t; });
    int64_t byte = 0, prev = 0; int sec = pts.empty() ? 2352 : pts[0].sector;
    for (auto& p : pts) {
        if (p.t > t) break;
        byte += (p.t - prev) * sec; prev = p.t; sec = p.sector;
    }
    return byte + (t - prev) * sec;
}

// ---- BIN の中身 (CD-DA: 44.1 kHz / 16 bit / 2 ch) ----
class RawCdDecoder : public Decoder {
public:
    RawCdDecoder(std::unique_ptr<ByteSource>& src, bool bigEndian) : src_(std::move(src)), be_(bigEndian) {
        info_.rate = 44100; info_.channels = 2; info_.bits = 16; info_.codec = L"CD-DA";
        info_.total = src_->size() / 4;
    }
    const SrcInfo& info() const override { return info_; }
    size_t read_pcm(int32_t* out, size_t frames) override {
        uint64_t left = info_.total - cur_;
        if (frames > left) frames = (size_t)left;
        if (!frames) return 0;
        raw_.resize(frames * 4);
        size_t got = src_->read(raw_.data(), raw_.size()) / 4;
        const uint8_t* p = raw_.data();
        const int lo = be_ ? 1 : 0, hi = be_ ? 0 : 1;
        for (size_t i = 0; i < got * 2; i++, p += 2) out[i] = (int32_t)(((uint32_t)p[lo] << 16) | ((uint32_t)p[hi] << 24));
        cur_ += got;
        return got;
    }
    bool seek(uint64_t unit) override {
        if (unit > info_.total) unit = info_.total;
        if (!src_->seek(unit * 4)) return false;
        cur_ = unit;
        return true;
    }
private:
    std::unique_ptr<ByteSource> src_;
    bool be_;
    SrcInfo info_;
    uint64_t cur_ = 0;
    std::vector<uint8_t> raw_;
};

// ---- 元ファイルの一部の区間 (+ 末尾に無音) を 1 曲として見せる ----
class RangeDecoder : public Decoder {
public:
    RangeDecoder(std::unique_ptr<Decoder> inner, uint64_t start, uint64_t end, uint64_t silence)
        : in_(std::move(inner)), start_(start), len_(end - start), sil_(silence) {
        info_ = in_->info();
        info_.total = len_ + sil_;
        in_->seek(start_);
    }
    SrcInfo& edit_info() { return info_; }
    const SrcInfo& info() const override { return info_; }
    size_t read_pcm(int32_t* out, size_t frames) override {
        size_t done = 0;
        if (cur_ < len_) {
            size_t n = (size_t)std::min<uint64_t>(frames, len_ - cur_);
            done = in_->read_pcm(out, n);
            cur_ += done;
            if (done < n) { cur_ = len_; }   // 元ファイルが短かった。残りは無音区間へ
            if (done < frames && cur_ < len_) return done;
        }
        if (done < frames && cur_ >= len_ && cur_ < len_ + sil_) {
            size_t n = (size_t)std::min<uint64_t>(frames - done, len_ + sil_ - cur_);
            memset(out + done * (size_t)info_.channels, 0, n * (size_t)info_.channels * sizeof(int32_t));
            done += n; cur_ += n;
        }
        return done;
    }
    bool seek(uint64_t unit) override {
        if (unit > len_ + sil_) unit = len_ + sil_;
        if (unit < len_ && !in_->seek(start_ + unit)) return false;
        cur_ = unit;
        return true;
    }
private:
    std::unique_ptr<Decoder> in_;
    uint64_t start_, len_, sil_, cur_ = 0;
    SrcInfo info_;
};
} // namespace

bool op_is_cue_vpath(const std::wstring& path, std::wstring* cuePath, int* track) {
    size_t s = path.find_last_of(L'*');
    if (s == std::wstring::npos || s + 1 >= path.size()) return false;
    if (cuePath) *cuePath = path.substr(0, s);
    if (track) *track = _wtoi(path.c_str() + s + 1);
    return true;
}

bool op_cue_list(const std::wstring& cuePath, CueList& out, std::wstring& err) {
    Sheet sh;
    if (!parse(cuePath, sh, err)) return false;
    out.album = sh.title; out.performer = sh.performer;
    for (auto& f : sh.files) out.files.push_back(f.path);
    for (auto& t : sh.tracks) {
        if (!t.audio || t.i1 < 0 || t.f1 < 0) continue;
        CueList::Item it;
        wchar_t b[16]; swprintf(b, 16, L"*%02d", t.number);
        it.vpath = cuePath + b;
        it.number = t.number;
        it.title = t.title; it.performer = t.performer;
        out.items.push_back(it);
    }
    if (out.items.empty()) { err = TR(L"CUE にオーディオトラックがありません"); return false; }
    return true;
}

static std::unique_ptr<Decoder> open_cue_track(const std::wstring& cuePath, int number, bool toMemory, bool lockMem,
                                               uint64_t memLimit, bool gaps, bool* inMem, std::wstring& err) {
    Sheet sh;
    if (!parse(cuePath, sh, err)) return nullptr;
    int k = -1;
    for (size_t i = 0; i < sh.tracks.size(); i++) if (sh.tracks[i].number == number && sh.tracks[i].audio) { k = (int)i; break; }
    if (k < 0 || sh.tracks[k].i1 < 0) { err = TR(L"CUE にそのトラックがありません"); return nullptr; }
    const CTrack& t = sh.tracks[k];
    const CTrack* prev = k > 0 ? &sh.tracks[k - 1] : nullptr;
    const CTrack* next = k + 1 < (int)sh.tracks.size() ? &sh.tracks[k + 1] : nullptr;
    const CFile& f = sh.files[t.f1];
    const bool raw = is_raw(f);

    std::wstring e2;
    auto src = op_open_source(f.path, toMemory, lockMem, memLimit, e2);
    if (!src) { err = TR(L"CUE が指すファイルを開けません: ") + f.path; return nullptr; }
    if (inMem) *inMem = src->in_memory();
    std::unique_ptr<Decoder> inner;
    if (raw) inner.reset(new RawCdDecoder(src, !_wcsicmp(f.type.c_str(), L"MOTOROLA")));
    else inner = op_open_decoder(std::move(src), err);
    if (!inner) return nullptr;
    if (inner->info().dsd) { err = TR(L"DSD ファイルの CUE には対応していません"); return nullptr; }
    const double rate = inner->info().rate;
    const uint64_t total = inner->info().total;
    auto to_unit = [&](int64_t time) -> uint64_t {
        if (raw) return (uint64_t)(byte_at(sh, t.f1, time) / 4);
        return (uint64_t)((double)time * rate / 75.0 + 0.5);
    };

    // 開始位置: ふつうは INDEX 01。前の曲が別ファイルで、プリギャップ (INDEX 00〜) がこの曲のファイルの頭に
    // 入っている形式では、プリギャップから再生する (そうしないとその部分がどの曲にも含まれなくなる)。
    int64_t startT = t.i1;
    if (gaps && prev && t.i0 >= 0 && t.f0 == t.f1 && prev->f1 != t.f1) startT = t.i0;
    // 終了位置: 同じファイルに次の曲があればその INDEX 01 (次の曲のプリギャップはこの曲の末尾に含む)。なければファイルの最後。
    uint64_t end = total;
    if (next && next->f1 == t.f1 && next->i1 >= 0) {
        int64_t endT = next->i1;
        if (!next->audio && next->f0 == t.f1 && next->i0 >= 0) endT = next->i0;   // 次がデータトラックならその手前まで
        end = to_unit(endT);
    }
    uint64_t start = to_unit(startT);
    if (end > total) end = total;
    if (start > end) start = end;
    // PREGAP / POSTGAP: ファイルに入っていない無音。CD と同じ間になるよう、この曲の末尾に足す。
    uint64_t silence = 0;
    if (gaps) {
        int64_t g = t.postgap + (next && next->audio ? next->pregap : 0);
        silence = (uint64_t)((double)g * rate / 75.0 + 0.5);
    }
    RangeDecoder* rd = new RangeDecoder(std::move(inner), start, end, silence);
    SrcInfo& si = rd->edit_info();
    wchar_t b[32]; swprintf(b, 32, L"Track %02d", t.number);
    si.title = t.title.empty() ? std::wstring(b) : t.title;
    si.artist = t.performer.empty() ? sh.performer : t.performer;
    si.album = sh.title;
    si.codec += L" (CUE)";
    return std::unique_ptr<Decoder>(rd);
}

std::unique_ptr<Decoder> op_open_path(const std::wstring& path, bool toMemory, bool lockMem, uint64_t memLimit,
                                      bool cueGaps, bool* inMem, std::wstring& err) {
    std::wstring cue; int track = 0;
    if (op_is_cue_vpath(path, &cue, &track)) return open_cue_track(cue, track, toMemory, lockMem, memLimit, cueGaps, inMem, err);
    auto src = op_open_source(path, toMemory, lockMem, memLimit, err);
    if (!src) return nullptr;
    if (inMem) *inMem = src->in_memory();
    return op_open_decoder(std::move(src), err);
}
