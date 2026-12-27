// main.cpp - OtonumaPlayer 本体 (ウインドウ・操作・表示)
//
// MPC 風の素朴な画面: メニュー、黒い情報欄、シークバー、操作ボタン、音量、ステータス行。
// 子コントロールは使わず、全部このウインドウに自前で描く (キー操作が常にこのウインドウに届く)。
#include "../common/lang.h"
#include "app.h"
#include "playlist.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>
#include <vector>
#include <cmath>
#include <cwchar>
#include <cstdio>

#ifdef _MSC_VER
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

AppState g_app;
Player g_player;

namespace {
const wchar_t kClass[] = L"OtonumaPlayerMain";
const wchar_t kProgId[] = L"OtonumaPlayer.Audio";
const wchar_t* kExts[] = { L".flac", L".wav", L".dsf", L".dff" };
const UINT kCopyOpen = 0x4F50;   // WM_COPYDATA の識別子

enum {
    IDM_OPEN = 100, IDM_OPENFOLDER, IDM_EXIT,
    IDM_PLAYPAUSE, IDM_STOP, IDM_BACK, IDM_FWD, IDM_PREV, IDM_NEXT, IDM_VOLUP, IDM_VOLDOWN, IDM_MUTE, IDM_END_0, IDM_END_1, IDM_END_2, IDM_END_3,
    IDM_DETAIL, IDM_TOPMOST,
    IDM_SETTINGS, IDM_VENDOR, IDM_ASSOC, IDM_UNASSOC,
    IDM_MANUAL, IDM_ABOUT, IDM_LANG_JA, IDM_LANG_EN
};
enum { BTN_PLAY, BTN_PAUSE, BTN_STOP, BTN_PREV, BTN_BACK, BTN_FWD, BTN_NEXT, BTN_COUNT };
enum { HIT_NONE = -1, HIT_SEEK = 100, HIT_VOL, HIT_MUTE, HIT_ENDMODE };

HWND g_wnd = nullptr;
HMENU g_menu = nullptr;
UINT g_dpi = 96;
HFONT g_font = nullptr, g_fontBig = nullptr, g_fontInfo = nullptr, g_fontInfoBold = nullptr;
PlayerStatus g_st;
std::wstring g_osd; DWORD g_osdUntil = 0;
int g_hot = HIT_NONE, g_down = HIT_NONE;
bool g_dragSeek = false, g_dragVol = false;
double g_dragPos = 0;
int g_wheelAcc = 0;
uint32_t g_lastSerial = 0;
std::wstring g_titlePath;

struct Layout { RECT info, panel, seek, btn[BTN_COUNT], mute, vol, status, endMode; } g_lay;

// トラックリスト (複数の曲を開いたとき)。デコードスレッドからも次の曲を引くのでロックで守る。
SRWLOCK g_plLock = SRWLOCK_INIT;
std::vector<std::wstring> g_pl;       // 再生するパス (CUE のトラックは「CUE のパス*番号」)
std::vector<std::wstring> g_plName;   // リストに出す名前
int g_plSel = -1, g_plScroll = 0, g_plHover = -1;
RECT g_listRect = { 0, 0, 0, 0 };
int g_rowH = 18;
DWORD g_lastOpenTick = 0;

int S(int v) { return MulDiv(v, (int)g_dpi, 96); }

// ---------- 小物 ----------
std::wstring file_name(const std::wstring& p) { size_t i = p.find_last_of(L"\\/"); return i == std::wstring::npos ? p : p.substr(i + 1); }
std::wstring dir_name(const std::wstring& p) { size_t i = p.find_last_of(L"\\/"); return i == std::wstring::npos ? std::wstring() : p.substr(0, i); }

// 画面に出す名前。CUE のトラック (「CUE のパス*番号」) は「CUE のファイル名 Track 番号」にする。
std::wstring shown_name(const std::wstring& path) {
    std::wstring cue; int tr = 0;
    if (!op_is_cue_vpath(path, &cue, &tr)) return file_name(path);
    wchar_t b[32]; swprintf(b, 32, L" Track %02d", tr);
    return file_name(cue) + b;
}
std::wstring real_file(const std::wstring& path) {
    std::wstring cue;
    return op_is_cue_vpath(path, &cue) ? cue : path;
}

std::wstring fmt_time(double sec) {
    if (sec < 0) sec = 0;
    int t = (int)sec; wchar_t b[32];
    if (t >= 3600) swprintf(b, 32, L"%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
    else swprintf(b, 32, L"%02d:%02d", t / 60, t % 60);
    return b;
}

void osd(const std::wstring& s) { g_osd = s; g_osdUntil = GetTickCount() + 1800; InvalidateRect(g_wnd, &g_lay.panel, FALSE); }

double volume_gain() {
    if (g_app.mute) return 0.0;
    double v = g_app.volume / 100.0;
    return v * v;   // 50% で約 -12 dB
}
std::wstring volume_text() {
    wchar_t b[64];
    if (g_app.mute) return TR(L"ミュート");
    if (g_app.volume >= 100) return TR(L"音量 100% (0 dB・そのまま)");
    if (g_app.volume <= 0) return TR(L"音量 0%");
    swprintf(b, 64, TR(L"音量 %d%% (%.1f dB)"), g_app.volume, 40.0 * std::log10(g_app.volume / 100.0));
    return b;
}
void apply_volume(bool show) {
    g_player.set_gain(volume_gain());
    if (show) osd(g_st.volumeFixed && g_st.state != OPS_STOPPED ? TR(L"DSD は音量を変えられません (DAC・アンプ側で調整)") : volume_text());
}
void set_volume(int v, bool show = true) {
    g_app.volume = v < 0 ? 0 : (v > 100 ? 100 : v);
    if (g_app.mute && show) g_app.mute = false;
    apply_volume(show);
}

// フォルダ内の対応ファイルを名前順 (エクスプローラーと同じ並び) に列挙して、前後のファイルを返す
std::wstring neighbor_file(const std::wstring& path, int dir, bool wrap = false) {
    std::wstring d = dir_name(path);
    if (d.empty()) return std::wstring();
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((d + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (op_is_supported_ext(fd.cFileName)) names.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) { return StrCmpLogicalW(a.c_str(), b.c_str()) < 0; });
    std::wstring me = file_name(path);
    for (size_t i = 0; i < names.size(); i++) {
        if (_wcsicmp(names[i].c_str(), me.c_str()) == 0) {
            long long j = (long long)i + dir;
            if (j < 0 || j >= (long long)names.size()) {
                if (!wrap) return std::wstring();
                j = j < 0 ? (long long)names.size() - 1 : 0;   // 端まで来たら反対の端へ
            }
            return d + L"\\" + names[(size_t)j];
        }
    }
    return std::wstring();
}

void play_path(const std::wstring& path) {
    if (path.empty()) return;
    g_player.open(path);
}

std::wstring full_path(const std::wstring& p) {
    wchar_t full[MAX_PATH * 4];
    DWORD n = GetFullPathNameW(p.c_str(), (DWORD)(sizeof full / sizeof full[0]), full, nullptr);
    return n && n < sizeof full / sizeof full[0] ? std::wstring(full) : p;
}

bool natural_less(const std::wstring& a, const std::wstring& b) { return StrCmpLogicalW(a.c_str(), b.c_str()) < 0; }

struct PlItem { std::wstring path, name; };

bool has_ext(const std::wstring& p, const wchar_t* ext) {
    size_t d = p.find_last_of(L'.');
    return d != std::wstring::npos && _wcsicmp(p.c_str() + d, ext) == 0;
}
std::wstring lower(std::wstring s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return s; }

// CUE を開いて、オーディオトラックを 1 曲ずつ並べる。refs には CUE が指すファイル (BIN など) を足す。
bool add_cue(const std::wstring& cue, std::vector<PlItem>& out, std::vector<std::wstring>* refs, std::wstring* err = nullptr) {
    CueList cl; std::wstring e;
    if (!op_cue_list(cue, cl, e)) { if (err) *err = e; return false; }
    for (auto& it : cl.items) {
        wchar_t b[32]; swprintf(b, 32, L"Track %02d", it.number);
        std::wstring name = it.title.empty() ? std::wstring(b) : it.title;
        if (!it.performer.empty() && it.performer != cl.performer) name += L" / " + it.performer;
        out.push_back({ it.vpath, name });
    }
    if (refs) for (auto& f : cl.files) refs->push_back(lower(f));
    return true;
}

// フォルダの中の対応ファイルを集める (ファイルを名前順に、そのあとサブフォルダを名前順に)。
// CUE があればトラックに展開し、その CUE が指す BIN / WAV / FLAC は重ねて並べない。
void collect_folder(const std::wstring& dir, std::vector<PlItem>& out, int depth = 0) {
    if (depth > 8 || out.size() > 20000) return;
    std::vector<std::wstring> files, dirs;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) dirs.push_back(fd.cFileName);
        } else if (op_is_supported_ext(fd.cFileName) || has_ext(fd.cFileName, L".cue")) files.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(files.begin(), files.end(), natural_less);
    std::sort(dirs.begin(), dirs.end(), natural_less);
    std::vector<PlItem> items; std::vector<std::wstring> refs;
    for (auto& f : files) {
        std::wstring p = dir + L"\\" + f;
        if (has_ext(f, L".cue")) add_cue(p, items, &refs);
        else items.push_back({ p, f });
    }
    for (auto& it : items) {
        if (!op_is_cue_vpath(it.path) && std::find(refs.begin(), refs.end(), lower(it.path)) != refs.end()) continue;
        out.push_back(it);
    }
    for (auto& d : dirs) collect_folder(dir + L"\\" + d, out, depth + 1);
}

int pl_count() { AcquireSRWLockShared(&g_plLock); int n = (int)g_pl.size(); ReleaseSRWLockShared(&g_plLock); return n; }
bool list_mode() { return pl_count() > 1; }
int pl_index_of(const std::wstring& path) {
    int r = -1;
    AcquireSRWLockShared(&g_plLock);
    for (size_t i = 0; i < g_pl.size(); i++) if (_wcsicmp(g_pl[i].c_str(), path.c_str()) == 0) { r = (int)i; break; }
    ReleaseSRWLockShared(&g_plLock);
    return r;
}
std::wstring pl_name_at(int i) {
    std::wstring r;
    AcquireSRWLockShared(&g_plLock);
    if (i >= 0 && i < (int)g_plName.size()) r = g_plName[(size_t)i];
    ReleaseSRWLockShared(&g_plLock);
    return r;
}
std::wstring pl_at(int i) {
    std::wstring r;
    AcquireSRWLockShared(&g_plLock);
    if (i >= 0 && i < (int)g_pl.size()) r = g_pl[(size_t)i];
    ReleaseSRWLockShared(&g_plLock);
    return r;
}

// 前後の曲。トラックリストがあればその並び、なければ同じフォルダの名前順。wrap なら端で反対の端へ回る。
std::wstring next_path(const std::wstring& cur, int dir, bool wrap = false) {
    if (list_mode()) {
        int i = pl_index_of(cur), n = pl_count();
        if (i < 0) return std::wstring();
        int j = i + dir;
        if (wrap && n > 0) j = (j % n + n) % n;
        return pl_at(j);
    }
    return neighbor_file(cur, dir, wrap);
}

// 曲が終わったあとに自動で再生する曲 (「再生終了後の処理」の設定に従う)。空なら停止。
// デコードスレッドからも呼ばれる (ギャップレスでつなぐ次の曲を決めるため)。
std::wstring auto_next(const std::wstring& cur) {
    switch (g_app.endMode) {
    case 0: return next_path(cur, 1);          // 次の曲へ。アルバムの最後で停止
    case 1: {                                  // 次の曲へ。最後まで行ったら 1 曲目から
        std::wstring n = next_path(cur, 1, true);
        return n.empty() ? cur : n;
    }
    case 2: return cur;                        // 今の曲を繰り返す
    }
    return std::wstring();                     // 停止
}

const wchar_t* end_mode_name(int m) {
    switch (m) {
    case 0: return TR(L"次の曲を続けて再生し、アルバムの最後で停止");
    case 1: return TR(L"次の曲を続けて再生し、アルバムの最後で 1 曲目からループ");
    case 2: return TR(L"現在の曲をループ再生");
    }
    return TR(L"再生を停止");
}

void fit_window_to_list(int count);

// プレイリストを開いたときに飛ばした曲の数 (画面に知らせるため)
struct PlSkip { int missing = 0, url = 0, unsupported = 0; };

// プレイリストファイルを読んで、書かれた順に曲を並べる。中身はファイル・フォルダ・CUE・別のプレイリストのどれでもよい。
// seen は読んだプレイリスト (自分自身を指す輪になっていても止まるように)。
bool add_playlist(const std::wstring& pl, std::vector<PlItem>& out, std::vector<std::wstring>& refs, std::vector<std::wstring>& seen,
                  PlSkip& skip, int depth = 0) {
    std::wstring k = lower(pl);
    if (depth > 4 || std::find(seen.begin(), seen.end(), k) != seen.end()) return true;
    seen.push_back(k);
    std::vector<PlaylistEntry> ents; int urls = 0;
    if (!op_read_playlist(pl, ents, &urls)) return false;
    skip.url += urls;
    for (auto& e : ents) {
        if (out.size() > 20000) break;
        DWORD a = GetFileAttributesW(e.path.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) { skip.missing++; continue; }
        if (a & FILE_ATTRIBUTE_DIRECTORY) collect_folder(e.path, out);
        else if (op_is_playlist_ext(e.path)) add_playlist(e.path, out, refs, seen, skip, depth + 1);
        else if (has_ext(e.path, L".cue")) add_cue(e.path, out, &refs);
        else if (op_is_supported_ext(e.path)) out.push_back({ e.path, e.title.empty() ? file_name(e.path) : e.title });
        else skip.unsupported++;
    }
    return true;
}

// ファイルやフォルダ (複数可) を開く。append なら今のリストの後ろに足す (再生は止めない)。
void open_items(const std::vector<std::wstring>& items, bool append) {
    std::vector<PlItem> found; std::vector<std::wstring> refs, cues;
    std::wstring cueErr;
    std::vector<std::wstring> seenPl; PlSkip skip; bool hadPlaylist = false;
    auto take_cue = [&](const std::wstring& cue) {
        std::wstring k = lower(cue);
        if (std::find(cues.begin(), cues.end(), k) != cues.end()) return true;   // BIN と CUE を一緒に渡されたとき用
        cues.push_back(k);
        return add_cue(cue, found, &refs, &cueErr);
    };
    for (auto& it : items) {
        std::wstring p = full_path(it);
        while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
        DWORD a = GetFileAttributesW(p.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) continue;
        if (a & FILE_ATTRIBUTE_DIRECTORY) collect_folder(p, found);
        else if (has_ext(p, L".cue")) take_cue(p);
        else if (op_is_playlist_ext(p)) {
            hadPlaylist = true;
            if (!add_playlist(p, found, refs, seenPl, skip)) cueErr = TR(L"プレイリストを読めません");
        }
        else if (has_ext(p, L".bin") || has_ext(p, L".img")) {
            // BIN だけ渡されたら、同じ名前の CUE を探す
            size_t d = p.find_last_of(L'.');
            std::wstring cue = p.substr(0, d) + L".cue";
            if (GetFileAttributesW(cue.c_str()) != INVALID_FILE_ATTRIBUTES) take_cue(cue);
            else cueErr = TR(L"BIN の再生には同じ名前の CUE ファイルが必要です");
        }
        else found.push_back({ p, file_name(p) });
    }
    // CUE と、その CUE が指すファイルを一緒に渡されたときは CUE のほうだけ使う
    found.erase(std::remove_if(found.begin(), found.end(), [&](const PlItem& x) {
        return !op_is_cue_vpath(x.path) && std::find(refs.begin(), refs.end(), lower(x.path)) != refs.end(); }), found.end());
    if (hadPlaylist) {
        // 同じ曲が 2 回書かれていたら 1 つにする (リストは曲の場所で「いまどこ」を見分けているため)
        std::vector<std::wstring> keys; std::vector<PlItem> uniq;
        for (auto& f : found) {
            std::wstring k = lower(f.path);
            if (std::find(keys.begin(), keys.end(), k) != keys.end()) continue;
            keys.push_back(k); uniq.push_back(f);
        }
        found.swap(uniq);
    }
    const int skipped = skip.missing + skip.url + skip.unsupported;
    std::wstring skipMsg;
    if (skipped > 0) {
        wchar_t b[200];
        swprintf(b, 200, TR(L"プレイリストの %d 曲を飛ばしました (見つからない %d / ネット上 %d / 非対応の形式 %d)"), skipped, skip.missing, skip.url, skip.unsupported);
        skipMsg = b;
    }
    if (found.empty()) { osd(!skipMsg.empty() ? skipMsg : cueErr.empty() ? TR(L"再生できるファイルが見つかりません") : cueErr); return; }
    g_lastOpenTick = GetTickCount();
    if (append && !g_st.path.empty()) {
        AcquireSRWLockExclusive(&g_plLock);
        if (g_pl.empty()) { g_pl.push_back(g_st.path); g_plName.push_back(g_st.src.title.empty() ? shown_name(g_st.path) : g_st.src.title); }
        for (auto& f : found) { g_pl.push_back(f.path); g_plName.push_back(f.name); }
        int n = (int)g_pl.size();
        ReleaseSRWLockExclusive(&g_plLock);
        fit_window_to_list(n);
        InvalidateRect(g_wnd, nullptr, FALSE);
        if (!skipMsg.empty()) osd(skipMsg);
        return;
    }
    AcquireSRWLockExclusive(&g_plLock);
    g_pl.clear(); g_plName.clear();
    for (auto& f : found) { g_pl.push_back(f.path); g_plName.push_back(f.name); }
    ReleaseSRWLockExclusive(&g_plLock);
    g_plSel = found.size() > 1 ? 0 : -1; g_plScroll = 0; g_plHover = -1;
    if (found.size() > 1) fit_window_to_list((int)found.size());
    play_path(found[0].path);
    InvalidateRect(g_wnd, nullptr, FALSE);
    if (!skipMsg.empty()) { osd(skipMsg); g_osdUntil = GetTickCount() + 5000; }
}

void open_dialog() {
    static wchar_t file[32768];
    file[0] = 0;
    std::wstring initDir = dir_name(real_file(g_st.path));
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof of; of.hwndOwner = g_wnd;
    std::wstring filter = std::wstring(TR(L"音楽ファイル")) + L" (*.flac;*.wav;*.dsf;*.dff;*.mp3;*.m4a;*.ogg;*.cue;*.m3u ...)";
    filter.push_back(L'\0'); filter += L"*.flac;*.fla;*.wav;*.dsf;*.dff;*.mp3;*.m4a;*.ogg;*.oga;*.cue;*.m3u;*.m3u8;*.pls;*.wpl;*.zpl;*.xspf;*.asx;*.wax"; filter.push_back(L'\0');
    filter += std::wstring(TR(L"プレイリスト")) + L" (*.m3u;*.m3u8;*.pls;*.wpl;*.zpl;*.xspf;*.asx;*.wax)";
    filter.push_back(L'\0'); filter += L"*.m3u;*.m3u8;*.pls;*.wpl;*.zpl;*.xspf;*.asx;*.wax"; filter.push_back(L'\0');
    filter += std::wstring(TR(L"すべてのファイル")) + L" (*.*)"; filter.push_back(L'\0'); filter += L"*.*"; filter.push_back(L'\0');
    of.lpstrFilter = filter.c_str();
    of.lpstrFile = file; of.nMaxFile = (DWORD)(sizeof file / sizeof file[0]);
    of.lpstrInitialDir = initDir.empty() ? nullptr : initDir.c_str();
    of.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_ALLOWMULTISELECT;
    if (!GetOpenFileNameW(&of)) return;
    // 複数選んだときは「フォルダ\0ファイル1\0ファイル2\0\0」の形で返る
    std::vector<std::wstring> items;
    std::wstring first = file;
    const wchar_t* p = file + first.size() + 1;
    if (!*p) items.push_back(first);
    else {
        for (; *p; p += wcslen(p) + 1) items.push_back(first + L"\\" + p);
        std::sort(items.begin(), items.end(), natural_less);
    }
    open_items(items, false);
}

// ---------- 関連付け (HKCU だけに書く。管理者権限は不要) ----------
bool reg_set(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& val) {
    HKEY k;
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    LONG r = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}
std::wstring reg_get(HKEY root, const std::wstring& key, const wchar_t* name) {
    wchar_t b[512] = {0}; DWORD sz = sizeof b - 2;
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ, nullptr, b, &sz) != ERROR_SUCCESS) return std::wstring();
    return b;
}

void register_assoc() {
    wchar_t exe[MAX_PATH * 2]; GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof exe / sizeof exe[0]));
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" \"%1\"";
    const std::wstring cls = L"Software\\Classes\\";
    bool ok = true;
    ok &= reg_set(HKEY_CURRENT_USER, cls + kProgId, nullptr, TR(L"音楽ファイル (OtonumaPlayer)"));
    ok &= reg_set(HKEY_CURRENT_USER, cls + kProgId + L"\\DefaultIcon", nullptr, L"\"" + std::wstring(exe) + L"\",0");
    ok &= reg_set(HKEY_CURRENT_USER, cls + kProgId + L"\\shell\\open\\command", nullptr, cmd);
    const std::wstring app = cls + L"Applications\\OtonumaPlayer.exe";
    ok &= reg_set(HKEY_CURRENT_USER, app, L"FriendlyAppName", L"OtonumaPlayer");
    ok &= reg_set(HKEY_CURRENT_USER, app + L"\\shell\\open\\command", nullptr, cmd);
    for (auto e : kExts) {
        ok &= reg_set(HKEY_CURRENT_USER, app + L"\\SupportedTypes", e, L"");
        ok &= reg_set(HKEY_CURRENT_USER, cls + e + L"\\OpenWithProgids", kProgId, L"");
        std::wstring curDef = reg_get(HKEY_CURRENT_USER, cls + e, nullptr);
        if (curDef != kProgId) {
            reg_set(HKEY_CURRENT_USER, cls + e, L"OtonumaPlayer.Backup", curDef);
            ok &= reg_set(HKEY_CURRENT_USER, cls + e, nullptr, kProgId);
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (!ok) { MessageBoxW(g_wnd, TR(L"レジストリへの書き込みに失敗しました。"), OP_APP_NAME_W, MB_ICONWARNING); return; }
    std::wstring msg = std::wstring(TR(L"FLAC / WAV / DSF / DFF を OtonumaPlayer に関連付けました。\n\n")) +
        TR(L"すでに別のアプリが既定になっている拡張子は、Windows の仕様でアプリ側からは切り替えられません。") +
        TR(L"その場合は、ファイルを右クリック →「プログラムから開く」→「別のプログラムを選択」で OtonumaPlayer を選び、「常に使う」を押してください。\n\n") +
        TR(L"Windows の「既定のアプリ」設定を開きますか？");
    int r = MessageBoxW(g_wnd, msg.c_str(), OP_APP_NAME_W, MB_YESNO | MB_ICONINFORMATION);
    if (r == IDYES) ShellExecuteW(g_wnd, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
}

void unregister_assoc() {
    const std::wstring cls = L"Software\\Classes\\";
    for (auto e : kExts) {
        HKEY k;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, (cls + e + L"\\OpenWithProgids").c_str(), 0, KEY_WRITE, &k) == ERROR_SUCCESS) { RegDeleteValueW(k, kProgId); RegCloseKey(k); }
        if (reg_get(HKEY_CURRENT_USER, cls + e, nullptr) == kProgId) {
            std::wstring bak = reg_get(HKEY_CURRENT_USER, cls + e, L"OtonumaPlayer.Backup");
            if (RegOpenKeyExW(HKEY_CURRENT_USER, (cls + e).c_str(), 0, KEY_WRITE, &k) == ERROR_SUCCESS) {
                if (bak.empty()) RegDeleteValueW(k, nullptr);
                else RegSetValueExW(k, nullptr, 0, REG_SZ, (const BYTE*)bak.c_str(), (DWORD)((bak.size() + 1) * sizeof(wchar_t)));
                RegDeleteValueW(k, L"OtonumaPlayer.Backup");
                RegCloseKey(k);
            }
        }
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, (cls + kProgId).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (cls + L"Applications\\OtonumaPlayer.exe").c_str());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    MessageBoxW(g_wnd, TR(L"関連付けを解除しました。"), OP_APP_NAME_W, MB_ICONINFORMATION);
}

// ---------- 配置 ----------
void do_layout() {
    RECT rc; GetClientRect(g_wnd, &rc);
    Layout& L = g_lay;
    int hSeek = S(22), hBtn = S(30), hStat = S(22);
    int panelH = hSeek + hBtn + hStat + S(4);
    L.panel = rc; L.panel.top = std::max<LONG>(rc.bottom - panelH, 0);
    L.info = rc; L.info.bottom = L.panel.top;
    int y = L.panel.top + S(2);
    L.seek = { rc.left + S(8), y, rc.right - S(8), y + hSeek };
    y += hSeek;
    int bw = S(26), bh = S(24), x = rc.left + S(6), by = y + (hBtn - bh) / 2;
    for (int i = 0; i < BTN_COUNT; i++) {
        if (i == BTN_PREV) x += S(10);
        L.btn[i] = { x, by, x + bw, by + bh };
        x += bw + S(1);
    }
    int vw = S(70);
    L.vol = { rc.right - S(10) - vw, by + S(2), rc.right - S(10), by + bh - S(2) };
    L.mute = { L.vol.left - S(28), by, L.vol.left - S(4), by + bh };
    L.endMode = { L.mute.left - S(30), by, L.mute.left - S(2), by + bh };
    y += hBtn;
    L.status = { rc.left, y, rc.right, rc.bottom };
}

int hit_test(POINT pt) {
    for (int i = 0; i < BTN_COUNT; i++) if (PtInRect(&g_lay.btn[i], pt)) return i;
    RECT s = g_lay.seek; InflateRect(&s, S(6), 0);
    if (PtInRect(&s, pt)) return HIT_SEEK;
    RECT v = g_lay.vol; InflateRect(&v, S(4), S(4));
    if (PtInRect(&v, pt)) return HIT_VOL;
    if (PtInRect(&g_lay.mute, pt)) return HIT_MUTE;
    if (PtInRect(&g_lay.endMode, pt)) return HIT_ENDMODE;
    return HIT_NONE;
}

double seek_pos_from_x(int x) {
    const RECT& s = g_lay.seek;
    int w = s.right - s.left - S(8);
    double f = w > 0 ? (double)(x - s.left - S(4)) / w : 0;
    f = f < 0 ? 0 : (f > 1 ? 1 : f);
    return f * g_st.durSec;
}
int vol_from_x(int x) {
    const RECT& v = g_lay.vol;
    int w = v.right - v.left;
    int p = w > 0 ? (int)std::lround(100.0 * (x - v.left) / w) : 0;
    return p < 0 ? 0 : (p > 100 ? 100 : p);
}

// ---------- 描画 ----------
void fill(HDC dc, const RECT& r, COLORREF c) { SetDCBrushColor(dc, c); FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH)); }
void poly(HDC dc, const POINT* p, int n, COLORREF c) {
    SetDCBrushColor(dc, c); SetDCPenColor(dc, c);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH)), op = SelectObject(dc, GetStockObject(DC_PEN));
    Polygon(dc, p, n);
    SelectObject(dc, ob); SelectObject(dc, op);
}

void draw_button(HDC dc, int id, bool enabled) {
    RECT r = g_lay.btn[id];
    bool down = g_down == id && g_hot == id;
    if (down) DrawEdge(dc, &r, BDR_SUNKENOUTER, BF_RECT);
    else if (g_hot == id && enabled) DrawEdge(dc, &r, BDR_RAISEDINNER, BF_RECT);
    COLORREF c = enabled ? GetSysColor(COLOR_BTNTEXT) : GetSysColor(COLOR_GRAYTEXT);
    int cx = (r.left + r.right) / 2 + (down ? 1 : 0), cy = (r.top + r.bottom) / 2 + (down ? 1 : 0);
    int u = S(5);   // 図形の半分の大きさ
    auto tri_r = [&](int x) { POINT p[3] = { { x, cy - u }, { x + u, cy }, { x, cy + u } }; poly(dc, p, 3, c); };
    auto tri_l = [&](int x) { POINT p[3] = { { x, cy - u }, { x - u, cy }, { x, cy + u } }; poly(dc, p, 3, c); };
    auto bar = [&](int x, int w) { RECT b = { x, cy - u, x + w, cy + u + 1 }; fill(dc, b, c); };
    switch (id) {
    case BTN_PLAY: { POINT p[3] = { { cx - u + 1, cy - u - 1 }, { cx + u + 1, cy }, { cx - u + 1, cy + u + 1 } }; poly(dc, p, 3, c); break; }
    case BTN_PAUSE: bar(cx - u + 1, S(3)); bar(cx + 1, S(3)); break;
    case BTN_STOP: { RECT b = { cx - u + 1, cy - u + 1, cx + u, cy + u }; fill(dc, b, c); break; }
    case BTN_PREV: bar(cx - u - 1, S(2)); tri_l(cx + 1); tri_l(cx + u + 1); break;
    case BTN_BACK: tri_l(cx); tri_l(cx + u); break;
    case BTN_FWD: tri_r(cx - u); tri_r(cx); break;
    case BTN_NEXT: tri_r(cx - u - 1); tri_r(cx - 1); bar(cx + u, S(2)); break;
    }
}

void draw_panel(HDC dc) {
    const Layout& L = g_lay;
    fill(dc, L.panel, GetSysColor(COLOR_BTNFACE));
    bool loaded = !g_st.path.empty();

    // シークバー
    RECT ch = L.seek; int mid = (ch.top + ch.bottom) / 2;
    ch.top = mid - S(3); ch.bottom = mid + S(3);
    fill(dc, ch, GetSysColor(COLOR_WINDOW));
    DrawEdge(dc, &ch, BDR_SUNKENOUTER, BF_RECT);
    if (loaded && g_st.durSec > 0) {
        double pos = g_dragSeek ? g_dragPos : g_st.posSec;
        int w = L.seek.right - L.seek.left - S(8);
        int x = L.seek.left + S(4) + (int)(w * (pos / g_st.durSec));
        RECT th = { x - S(4), mid - S(8), x + S(4), mid + S(8) };
        fill(dc, th, GetSysColor(COLOR_BTNFACE));
        DrawEdge(dc, &th, EDGE_RAISED, BF_RECT);
    }

    // ボタン
    for (int i = 0; i < BTN_COUNT; i++) draw_button(dc, i, loaded || i == BTN_PLAY);
    RECT sep = { L.btn[BTN_PREV].left - S(6), L.btn[0].top + S(2), L.btn[BTN_PREV].left - S(4), L.btn[0].bottom - S(2) };
    DrawEdge(dc, &sep, EDGE_ETCHED, BF_LEFT);

    // 再生終了後の処理のボタン (クリックで 4 つを順に切り替える)
    {
        RECT r = L.endMode;
        const bool down = g_down == HIT_ENDMODE && g_hot == HIT_ENDMODE;
        if (down) DrawEdge(dc, &r, BDR_SUNKENOUTER, BF_RECT);
        else if (g_hot == HIT_ENDMODE) DrawEdge(dc, &r, BDR_RAISEDINNER, BF_RECT);
        const COLORREF c = GetSysColor(COLOR_BTNTEXT);
        const int cx = (r.left + r.right) / 2 + (down ? 1 : 0), cy = (r.top + r.bottom) / 2 + (down ? 1 : 0);
        const int u = S(4), w = S(8), hh = S(5);
        HPEN pen = CreatePen(PS_SOLID, std::max(1, S(1)), c);
        HGDIOBJ op = SelectObject(dc, pen);
        auto line = [&](int x0, int y0, int x1, int y1) { MoveToEx(dc, x0, y0, nullptr); LineTo(dc, x1, y1); };
        auto head_r = [&](int x, int y) { POINT p[3] = { { x, y - u + 1 }, { x + u, y }, { x, y + u - 1 } }; poly(dc, p, 3, c); };
        auto head_l = [&](int x, int y) { POINT p[3] = { { x, y - u + 1 }, { x - u, y }, { x, y + u - 1 } }; poly(dc, p, 3, c); };
        auto loop = [&] {   // 上の辺が右向き、下の辺が左向きの、ぐるっと回る矢印
            line(cx - w, cy - hh, cx + w - u, cy - hh); head_r(cx + w - u, cy - hh);
            line(cx + w, cy - hh + u, cx + w, cy + hh + 1);
            line(cx + w, cy + hh, cx - w + u, cy + hh); head_l(cx - w + u, cy + hh);
            line(cx - w, cy + hh - u, cx - w, cy - hh - 1);
        };
        switch (g_app.endMode) {
        case 0:   // → |  : 順に進んで、最後で止まる
            line(cx - w, cy, cx + w - u - S(3), cy); head_r(cx + w - u - S(3), cy);
            { RECT b = { cx + w - S(1), cy - hh, cx + w + S(1), cy + hh + 1 }; fill(dc, b, c); }
            break;
        case 1: loop(); break;
        case 2: {   // ループの中に 1
            loop();
            // 字を使うと小さくつぶれるので、太めの四角で 1 を描く
            RECT stem = { cx - S(1), cy - S(3), cx + S(1), cy + S(3) + 1 }; fill(dc, stem, c);
            RECT flag = { cx - S(2), cy - S(2), cx - S(1), cy - S(1) }; fill(dc, flag, c);
            break;
        }
        default: {   // ▶■ : 今の曲を鳴らして止まる
            POINT p[3] = { { cx - w, cy - hh }, { cx - w + hh + 1, cy }, { cx - w, cy + hh } };
            poly(dc, p, 3, c);
            RECT b = { cx + S(1), cy - hh + 1, cx + w, cy + hh };
            fill(dc, b, c);
            break;
        }
        }
        SelectObject(dc, op);
        DeleteObject(pen);
    }

    // 音量 (スピーカーの絵 + くさび形)
    {
        COLORREF c = GetSysColor(COLOR_BTNTEXT);
        int cx = (L.mute.left + L.mute.right) / 2, cy = (L.mute.top + L.mute.bottom) / 2, u = S(4);
        POINT sp[6] = { { cx - u * 2, cy - u / 2 - 1 }, { cx - u, cy - u / 2 - 1 }, { cx, cy - u - 2 }, { cx, cy + u + 2 }, { cx - u, cy + u / 2 + 1 }, { cx - u * 2, cy + u / 2 + 1 } };
        poly(dc, sp, 6, g_app.mute ? GetSysColor(COLOR_GRAYTEXT) : RGB(200, 160, 0));
        SetDCPenColor(dc, c);
        HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
        MoveToEx(dc, sp[0].x, sp[0].y, nullptr);
        for (int i = 1; i < 6; i++) LineTo(dc, sp[i].x, sp[i].y);
        LineTo(dc, sp[0].x, sp[0].y);
        if (g_app.mute) {
            MoveToEx(dc, cx + S(2), cy - S(3), nullptr); LineTo(dc, cx + S(8), cy + S(4));
            MoveToEx(dc, cx + S(8), cy - S(3), nullptr); LineTo(dc, cx + S(2), cy + S(4));
        }
        SelectObject(dc, op);

        const RECT& v = L.vol;
        POINT wedge[3] = { { v.left, v.bottom - 1 }, { v.right, v.bottom - 1 }, { v.right, v.top } };
        poly(dc, wedge, 3, GetSysColor(COLOR_BTNSHADOW));
        int vx = v.left + (v.right - v.left) * g_app.volume / 100;
        if (vx > v.left) {
            int vy = v.bottom - 1 - (int)((double)(v.bottom - 1 - v.top) * (vx - v.left) / (v.right - v.left));
            POINT fillp[3] = { { v.left, v.bottom - 1 }, { vx, v.bottom - 1 }, { vx, vy } };
            poly(dc, fillp, 3, g_app.volume >= 100 && !g_app.mute ? GetSysColor(COLOR_BTNTEXT) : GetSysColor(COLOR_HIGHLIGHT));
        }
        RECT th = { vx - S(2), v.top - S(1), vx + S(3), v.bottom + S(1) };
        fill(dc, th, GetSysColor(COLOR_BTNFACE));
        DrawEdge(dc, &th, EDGE_RAISED, BF_RECT);
    }

    // ステータス行
    RECT st = L.status;
    RECT line = { st.left, st.top, st.right, st.top + 2 };
    DrawEdge(dc, &line, EDGE_ETCHED, BF_TOP);
    SelectObject(dc, g_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    std::wstring left;
    if (!g_osd.empty() && (int)(g_osdUntil - GetTickCount()) > 0) left = g_osd;
    else {
        switch (g_st.state) {
        case OPS_PLAYING: left = TR(L"再生中"); break;
        case OPS_PAUSED: left = TR(L"一時停止"); break;
        case OPS_OPENING: left = TR(L"開いています..."); break;
        default: left = loaded ? TR(L"停止") : L""; break;
        }
        if (g_st.state == OPS_PLAYING) {
            if (g_st.src.dsd) left += g_st.fmt.kind == BS_KIND_DSD_NATIVE ? TR(L"  [DSD ネイティブ]") : L"  [DSD DoP]";
            else left += g_st.bitPerfect ? TR(L"  [ビットパーフェクト]") : (L"  [" + g_st.bitNote + L"]");
        }
    }
    std::wstring right;
    if (loaded) right = fmt_time(g_dragSeek ? g_dragPos : g_st.posSec) + L" / " + fmt_time(g_st.durSec);
    RECT tr = { st.left + S(8), st.top + 2, st.right - S(8), st.bottom };
    SIZE sz = { 0, 0 };
    GetTextExtentPoint32W(dc, right.c_str(), (int)right.size(), &sz);
    DrawTextW(dc, right.c_str(), -1, &tr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    tr.right -= sz.cx + S(10);
    DrawTextW(dc, left.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

std::wstring rate_text(const SrcInfo& s) {
    wchar_t b[96];
    if (s.dsd) {
        int mult = (int)(s.rate / 44100.0 + 0.5);
        swprintf(b, 96, L"%ls  DSD%d (%.4g MHz) / 1 bit / %d ch", s.codec.c_str(), mult, s.rate / 1e6, s.channels);
    } else {
        if (s.lossy) swprintf(b, 96, L"%ls  %.6g kHz / %d ch", s.codec.c_str(), s.rate / 1000.0, s.channels);   // 圧縮音源にビット数は無い
        else swprintf(b, 96, L"%ls  %.6g kHz / %d bit%ls / %d ch", s.codec.c_str(), s.rate / 1000.0, s.bits, s.isFloat ? L" float" : L"", s.channels);
    }
    return b;
}

int font_height(HDC dc, HFONT f) {
    SelectObject(dc, f);
    TEXTMETRICW tm; GetTextMetricsW(dc, &tm);
    return tm.tmHeight;
}

void list_metrics(int& rows, int& count) {
    count = pl_count();
    int h = g_listRect.bottom - g_listRect.top;
    rows = g_rowH > 0 ? h / g_rowH : 0;
    if (rows < 0) rows = 0;
}
void clamp_scroll() {
    int rows, count; list_metrics(rows, count);
    int mx = count - rows; if (mx < 0) mx = 0;
    if (g_plScroll > mx) g_plScroll = mx;
    if (g_plScroll < 0) g_plScroll = 0;
}
void scroll_to_row(int i) {
    int rows, count; list_metrics(rows, count);
    if (i < 0 || rows <= 0) return;
    if (i < g_plScroll) g_plScroll = i;
    else if (i >= g_plScroll + rows) g_plScroll = i - rows + 1;
    clamp_scroll();
}
int row_from_point(POINT pt) {
    if (!list_mode() || !PtInRect(&g_listRect, pt) || g_rowH <= 0) return -1;
    int i = g_plScroll + (pt.y - g_listRect.top) / g_rowH;
    return i < pl_count() ? i : -1;
}

// 「出力: デバイス名 〔プリセット名〕」。どのデバイスプリセットで鳴っているかがわかるようにする。
std::wstring out_line() {
    std::wstring t = TR(L"出力: ") + g_st.deviceName;
    if (g_st.preset == 3) t += TR(L" 〔設定画面で試聴中〕");
    else if (g_st.preset >= 0 && g_st.preset < 3) {
        const std::wstring& n = g_app.cfg.dev[g_st.preset].name;
        wchar_t b[16]; swprintf(b, 16, TR(L"第%d"), g_st.preset + 1);
        t += TR(L" 〔") + (n.empty() ? std::wstring(b) : n) + TR(L"〕");
    }
    return t;
}
// ASIO パネルを開く対象: 再生中ならそのプリセット、そうでなければ最初の ASIO のプリセット
int asio_preset() {
    if (g_st.preset >= 0 && g_st.preset < 3 && g_app.cfg.dev[g_st.preset].s.outType == BS_OUT_ASIO) return g_st.preset;
    for (int i = 0; i < 3; i++) if (g_app.cfg.dev[i].enabled && g_app.cfg.dev[i].s.outType == BS_OUT_ASIO) return i;
    return -1;
}

void draw_info(HDC dc) {
    const RECT& r = g_lay.info;
    fill(dc, r, RGB(0, 0, 0));
    SetBkMode(dc, TRANSPARENT);
    SetRectEmpty(&g_listRect);
    int x = r.left + S(12), y = r.top + S(8), w = r.right - r.left - S(24);
    if (w <= 0) return;
    auto text = [&](const std::wstring& s, HFONT f, COLORREF c, bool wrap = false) {
        if (s.empty()) return;
        SelectObject(dc, f); SetTextColor(dc, c);
        RECT tr = { x, y, x + w, r.bottom };
        UINT fl = DT_LEFT | DT_NOPREFIX | (wrap ? DT_WORDBREAK : (DT_SINGLELINE | DT_END_ELLIPSIS));
        RECT calc = tr;
        int h = DrawTextW(dc, s.c_str(), -1, &calc, fl | DT_CALCRECT);
        if (y + h <= r.bottom) DrawTextW(dc, s.c_str(), -1, &tr, fl);
        y += h + S(3);
    };
    // 黒地でもはっきり読めるよう、どの行も明るい色で描く
    const COLORREF cMain = RGB(255, 255, 255), cSub = RGB(232, 232, 232), cDim = RGB(196, 204, 212), cErr = RGB(255, 170, 70);
    const bool lm = list_mode();
    if (g_st.path.empty()) {
        text(L"OtonumaPlayer", g_fontBig, cMain);
        y += S(4);
        text(TR(L"FLAC / WAV / DSF / DFF / MP3 / M4A / OGG・CUE・プレイリストやフォルダをここへドロップするか、Ctrl+O で開きます。"), g_fontInfo, cSub, true);
        text(TR(L"Space: 再生/一時停止   ←→: 10 秒移動   ↑↓・ホイール: 音量   O: 設定"), g_fontInfo, cDim, true);
        if (!g_st.lastError.empty()) { y += S(4); text(g_st.lastError, g_fontInfo, cErr, true); }
        return;
    }
    text(g_st.src.title.empty() ? shown_name(g_st.path) : g_st.src.title, g_fontBig, cMain);
    std::wstring who = g_st.src.artist;
    if (!g_st.src.album.empty()) who += (who.empty() ? L"" : L" / ") + g_st.src.album;
    if (!who.empty()) text(who, g_fontInfo, cSub);
    if (!lm) y += S(4);
    std::wstring fmtLine = g_st.src.codec.empty() ? std::wstring() : rate_text(g_st.src);
    if (lm) {
        // リスト表示のときは形式と出力先を 1 行にまとめて、リストに場所を譲る
        if (g_st.streamOpen) fmtLine += (fmtLine.empty() ? L"" : L"   ") + out_line();
        text(fmtLine, g_fontInfo, cSub);
    } else {
        text(fmtLine, g_fontInfo, cSub);
        if (g_st.streamOpen) text(out_line(), g_fontInfo, cSub);
    }
    if (g_st.streamOpen && g_app.detail) {
        text(g_st.backendInfo, g_fontInfo, cDim, true);
        wchar_t b[256];
        double rate = g_st.fmt.deviceRate > 0 ? g_st.fmt.deviceRate : 1;
        swprintf(b, 256, TR(L"受け渡し %.1f Hz (%u フレーム) / 先読み %.1f / %.1f 秒 / 出力側 %.0f ms%ls"),
                 g_st.hzEff, g_st.chunkFrames, g_st.ringFill / rate, g_st.ringCap / rate, g_st.latencyMs, g_st.inMemory ? TR(L" / メモリ再生") : L"");
        text(b, g_fontInfo, cDim, true);
        if (g_st.wakeCount > 4)
            swprintf(b, 256, TR(L"起床のずれ 中央 %.0f μs / 99%% %.0f μs / 最大 %.0f μs   途切れ %u 回"), g_st.wakeMedianUs, g_st.wakeP99Us, g_st.wakeMaxUs, g_st.underruns);
        else
            swprintf(b, 256, TR(L"途切れ %u 回"), g_st.underruns);
        text(b, g_fontInfo, g_st.underruns ? cErr : cDim, true);
    }
    if (!g_st.lastError.empty()) { text(g_st.lastError, g_fontInfo, cErr, true); }
    if (!lm) return;

    // ---- トラックリスト ----
    y += S(3);
    RECT sep = { r.left, y, r.right, y + 1 };
    fill(dc, sep, RGB(90, 90, 90));
    y += S(3);
    g_rowH = font_height(dc, g_fontInfo) + S(5);
    g_listRect = { r.left, y, r.right, r.bottom };
    int rows, count; list_metrics(rows, count);
    clamp_scroll();
    if (rows <= 0) return;
    const bool overflow = count > rows;
    const int sbw = overflow ? S(8) : 0;
    int cur = pl_index_of(g_st.path);
    wchar_t num[16];
    swprintf(num, 16, L"%d.", count);
    SIZE nsz = { 0, 0 };
    SelectObject(dc, g_fontInfo);
    GetTextExtentPoint32W(dc, num, (int)wcslen(num), &nsz);
    for (int k = 0; k < rows && g_plScroll + k < count; k++) {
        int i = g_plScroll + k;
        RECT row = { r.left, y + k * g_rowH, r.right - sbw, y + (k + 1) * g_rowH };
        if (i == g_plSel) fill(dc, row, RGB(38, 79, 140));
        else if (i == g_plHover) fill(dc, row, RGB(44, 44, 44));
        const bool isCur = i == cur;
        const COLORREF c = isCur ? RGB(255, 222, 90) : cMain;
        int tx = r.left + S(10);
        if (isCur) {   // 再生中の曲の印
            int cy = (row.top + row.bottom) / 2, u = S(4);
            POINT tri[3] = { { tx, cy - u }, { tx + u, cy }, { tx, cy + u } };
            poly(dc, tri, 3, c);
        }
        tx += S(10);
        SelectObject(dc, isCur ? g_fontInfoBold : g_fontInfo);
        SetTextColor(dc, c);
        swprintf(num, 16, L"%d.", i + 1);
        RECT nr = { tx, row.top, tx + nsz.cx + S(4), row.bottom };
        DrawTextW(dc, num, -1, &nr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        RECT tr = { nr.right + S(8), row.top, row.right - S(6), row.bottom };
        std::wstring name = pl_name_at(i);
        DrawTextW(dc, name.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    if (overflow) {   // 位置を示す細いバー
        RECT track = { r.right - sbw + S(2), y, r.right - S(2), y + rows * g_rowH };
        fill(dc, track, RGB(40, 40, 40));
        int th = std::max(S(16), (int)((long long)(track.bottom - track.top) * rows / count));
        int ty = track.top + (int)((long long)(track.bottom - track.top - th) * g_plScroll / std::max(1, count - rows));
        RECT thumb = { track.left, ty, track.right, ty + th };
        fill(dc, thumb, RGB(150, 150, 150));
    }
}

// トラックリストが数行しか見えない大きさなら、ウインドウを縦に広げる (最大 12 行ぶん。画面からははみ出さない)
void fit_window_to_list(int count) {
    if (!g_wnd || count < 2 || IsZoomed(g_wnd) || IsIconic(g_wnd)) return;
    int want = S(150) + (count < 12 ? count : 12) * (g_rowH > 0 ? g_rowH : S(22));
    int have = g_lay.info.bottom - g_lay.info.top;
    if (have >= want) return;
    RECT wr; GetWindowRect(g_wnd, &wr);
    int nh = (wr.bottom - wr.top) + (want - have);
    MONITORINFO mi; mi.cbSize = sizeof mi;
    int top = wr.top;
    if (GetMonitorInfoW(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), &mi)) {
        int maxH = mi.rcWork.bottom - mi.rcWork.top;
        if (nh > maxH) nh = maxH;
        if (top + nh > mi.rcWork.bottom) top = mi.rcWork.bottom - nh;
        if (top < mi.rcWork.top) top = mi.rcWork.top;
    }
    SetWindowPos(g_wnd, nullptr, wr.left, top, wr.right - wr.left, nh, SWP_NOZORDER | SWP_NOACTIVATE);
}

void paint(HWND h) {
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT rc; GetClientRect(h, &rc);
    int w = rc.right, hh = rc.bottom;
    if (w > 0 && hh > 0) {
        HDC dc = CreateCompatibleDC(wdc);
        HBITMAP bmp = CreateCompatibleBitmap(wdc, w, hh);
        HGDIOBJ ob = SelectObject(dc, bmp);
        draw_info(dc);
        draw_panel(dc);
        BitBlt(wdc, 0, 0, w, hh, dc, 0, 0, SRCCOPY);
        SelectObject(dc, ob);
        DeleteObject(bmp); DeleteDC(dc);
    }
    EndPaint(h, &ps);
}

// ---------- 操作 ----------
void update_title() {
    if (g_st.path == g_titlePath) return;
    g_titlePath = g_st.path;
    std::wstring t = g_st.path.empty() ? std::wstring(OP_APP_NAME_W) : shown_name(g_st.path) + L" - " OP_APP_NAME_W;
    SetWindowTextW(g_wnd, t.c_str());
}

void update_menu() {
    CheckMenuRadioItem(g_menu, IDM_END_0, IDM_END_3, IDM_END_0 + g_app.endMode, MF_BYCOMMAND);
    CheckMenuItem(g_menu, IDM_DETAIL, g_app.detail ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(g_menu, IDM_TOPMOST, g_app.topMost ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(g_menu, IDM_MUTE, g_app.mute ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuRadioItem(g_menu, IDM_LANG_JA, IDM_LANG_EN, g_app.lang == OP_LANG_EN ? IDM_LANG_EN : IDM_LANG_JA, MF_BYCOMMAND);
    EnableMenuItem(g_menu, IDM_VENDOR, asio_preset() >= 0 ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(g_menu, IDM_OPENFOLDER, g_st.path.empty() ? MF_GRAYED : MF_ENABLED);
}

void go_neighbor(int dir) {
    if (g_st.path.empty()) return;
    std::wstring n = next_path(g_st.path, dir, g_app.endMode == 1);   // アルバムをループする設定なら、手動の曲送りも端で回る
    if (!n.empty()) play_path(n);
    else osd(dir > 0 ? TR(L"最後の曲です") : TR(L"最初の曲です"));
}

HMENU build_menu();

// 再生終了後の処理を切り替える。先読みしてある「次の曲」は設定が変わると合わなくなるので、選び直させる。
void set_end_mode(int m) {
    g_app.endMode = m < 0 || m > 3 ? 0 : m;
    g_player.refresh_next();
    osd(end_mode_name(g_app.endMode));
}

void command(int id) {
    switch (id) {
    case IDM_OPEN: open_dialog(); break;
    case IDM_OPENFOLDER:
        if (!g_st.path.empty()) {
            std::wstring arg = L"/select,\"" + real_file(g_st.path) + L"\"";
            ShellExecuteW(g_wnd, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
        }
        break;
    case IDM_EXIT: PostMessageW(g_wnd, WM_CLOSE, 0, 0); break;
    case IDM_PLAYPAUSE:
        if (g_st.path.empty()) open_dialog();
        else g_player.toggle_pause();
        break;
    case IDM_STOP: g_player.stop(); break;
    case IDM_BACK: if (!g_st.path.empty()) g_player.seek_rel(-10); break;
    case IDM_FWD: if (!g_st.path.empty()) g_player.seek_rel(10); break;
    case IDM_PREV:
        if (g_st.posSec > 3.0 && g_st.state == OPS_PLAYING) g_player.seek_to(0);
        else go_neighbor(-1);
        break;
    case IDM_NEXT: go_neighbor(1); break;
    case IDM_VOLUP: set_volume(g_app.volume + 5); break;
    case IDM_VOLDOWN: set_volume(g_app.volume - 5); break;
    case IDM_MUTE: g_app.mute = !g_app.mute; apply_volume(true); break;
    case IDM_END_0: case IDM_END_1: case IDM_END_2: case IDM_END_3:
        set_end_mode(id - IDM_END_0);
        break;
    case IDM_DETAIL: g_app.detail = !g_app.detail; break;
    case IDM_TOPMOST:
        g_app.topMost = !g_app.topMost;
        SetWindowPos(g_wnd, g_app.topMost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        break;
    case IDM_SETTINGS: app_show_settings(g_wnd); break;
    case IDM_VENDOR: if (asio_preset() >= 0) g_player.vendor_panel(asio_preset()); break;
    case IDM_ASSOC: register_assoc(); break;
    case IDM_UNASSOC: unregister_assoc(); break;
    case IDM_MANUAL: {
        // 英語のときは英語版のマニュアル (無ければ日本語版) を開く
        std::wstring p;
        const wchar_t* names[2] = { g_app.lang == OP_LANG_EN ? L"manual_en.html" : L"manual.html", L"manual.html" };
        for (int k = 0; k < 2 && p.empty(); k++)
            for (const wchar_t* sub : { L"\\", L"\\docs\\" }) {
                std::wstring q = app_exe_dir() + sub + names[k];
                if (GetFileAttributesW(q.c_str()) != INVALID_FILE_ATTRIBUTES) { p = q; break; }
            }
        if ((INT_PTR)ShellExecuteW(g_wnd, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL) <= 32)
            MessageBoxW(g_wnd, TR(L"manual.html が見つかりません。OtonumaPlayer.exe と同じフォルダに置いてください。"), OP_APP_NAME_W, MB_ICONINFORMATION);
        break;
    }
    case IDM_LANG_JA: case IDM_LANG_EN: {
        // 言語を切り替える。メニューは作り直し、ほかの文字は次の描画から変わる。
        g_app.lang = id == IDM_LANG_EN ? OP_LANG_EN : OP_LANG_JA;
        op_set_lang(g_app.lang);
        HMENU old = g_menu;
        g_menu = build_menu();
        SetMenu(g_wnd, g_menu);
        if (old) DestroyMenu(old);
        app_save_settings();
        break;
    }
    case IDM_ABOUT: {
        std::wstring msg = std::wstring(OP_APP_NAME_W L" " OP_VERSION_STR_W L"\n\n") +
            TR(L"FLAC / DSD をダブルクリックですぐ鳴らすための、素朴な音楽プレーヤー。\n") +
            TR(L"出力: WASAPI 排他 / Kernel Streaming / ASIO\n\n") +
            TR(L"FLAC の読み取りに dr_flac (David Reid, public domain / MIT-0) を使用しています。\n") +
            TR(L"ASIO は Steinberg Media Technologies GmbH の商標です。");
        MessageBoxW(g_wnd, msg.c_str(), TR(L"バージョン情報"), MB_ICONINFORMATION);
    }
        break;
    }
    update_menu();
    InvalidateRect(g_wnd, nullptr, FALSE);
}

void button_click(int id) {
    switch (id) {
    case BTN_PLAY:
        if (g_st.path.empty()) open_dialog();
        else if (g_st.state != OPS_PLAYING) g_player.toggle_pause();
        break;
    case BTN_PAUSE: if (g_st.state == OPS_PLAYING) g_player.toggle_pause(); break;
    case BTN_STOP: command(IDM_STOP); break;
    case BTN_PREV: command(IDM_PREV); break;
    case BTN_BACK: command(IDM_BACK); break;
    case BTN_FWD: command(IDM_FWD); break;
    case BTN_NEXT: command(IDM_NEXT); break;
    }
}

void tick() {
    g_player.get_status(g_st);
    if (g_st.ended) {
        // 最後まで鳴らし終えた。連続再生なら次のファイルへ、なければ停止して先頭に戻す。
        std::wstring n = auto_next(g_st.path);
        if (!n.empty()) play_path(n); else g_player.stop();
    }
    if (g_st.trackSerial != g_lastSerial) {
        g_lastSerial = g_st.trackSerial; update_menu();
        int i = pl_index_of(g_st.path);      // 曲が変わったら、リストの選択と表示位置を合わせる
        if (i >= 0) { g_plSel = i; scroll_to_row(i); }
    }
    update_title();
    if (!IsIconic(g_wnd)) InvalidateRect(g_wnd, nullptr, FALSE);
}

HMENU build_menu() {
    HMENU bar = CreateMenu();
    HMENU f = CreatePopupMenu();
    AppendMenuW(f, MF_STRING, IDM_OPEN, TR(L"開く(&O)...\tCtrl+O"));
    AppendMenuW(f, MF_STRING, IDM_OPENFOLDER, TR(L"再生中のファイルの場所を開く(&L)"));
    AppendMenuW(f, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(f, MF_STRING, IDM_EXIT, TR(L"終了(&X)\tAlt+F4"));
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)f, TR(L"ファイル(&F)"));
    HMENU p = CreatePopupMenu();
    AppendMenuW(p, MF_STRING, IDM_PLAYPAUSE, TR(L"再生/一時停止(&P)\tSpace"));
    AppendMenuW(p, MF_STRING, IDM_STOP, TR(L"停止(&S)\t."));
    AppendMenuW(p, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(p, MF_STRING, IDM_BACK, TR(L"10 秒戻る(&B)\t←"));
    AppendMenuW(p, MF_STRING, IDM_FWD, TR(L"10 秒進む(&F)\t→"));
    AppendMenuW(p, MF_STRING, IDM_PREV, TR(L"前のファイル(&R)\tPageUp"));
    AppendMenuW(p, MF_STRING, IDM_NEXT, TR(L"次のファイル(&N)\tPageDown"));
    AppendMenuW(p, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(p, MF_STRING, IDM_VOLUP, TR(L"音量を上げる(&U)\t↑"));
    AppendMenuW(p, MF_STRING, IDM_VOLDOWN, TR(L"音量を下げる(&D)\t↓"));
    AppendMenuW(p, MF_STRING, IDM_MUTE, TR(L"ミュート(&M)\tCtrl+M"));
    AppendMenuW(p, MF_SEPARATOR, 0, nullptr);
    HMENU em = CreatePopupMenu();
    AppendMenuW(em, MF_STRING, IDM_END_0, TR(L"次の曲を続けて再生し、アルバムの最後で停止(&1)"));
    AppendMenuW(em, MF_STRING, IDM_END_1, TR(L"次の曲を続けて再生し、アルバムの最後で 1 曲目からループ(&2)"));
    AppendMenuW(em, MF_STRING, IDM_END_2, TR(L"現在の曲をループ再生(&3)"));
    AppendMenuW(em, MF_STRING, IDM_END_3, TR(L"再生を停止(&4)"));
    AppendMenuW(p, MF_POPUP, (UINT_PTR)em, TR(L"再生終了後の処理(&E)"));
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)p, TR(L"再生(&P)"));
    HMENU v = CreatePopupMenu();
    AppendMenuW(v, MF_STRING, IDM_DETAIL, TR(L"詳細情報(&D)\tCtrl+I"));
    AppendMenuW(v, MF_STRING, IDM_TOPMOST, TR(L"常に手前に表示(&T)\tCtrl+A"));
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)v, TR(L"表示(&V)"));
    HMENU o = CreatePopupMenu();
    AppendMenuW(o, MF_STRING, IDM_SETTINGS, TR(L"出力と音質の設定(&O)...\tO"));
    AppendMenuW(o, MF_STRING, IDM_VENDOR, TR(L"ASIO コントロールパネル(&A)..."));
    AppendMenuW(o, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(o, MF_STRING, IDM_ASSOC, TR(L"FLAC / WAV / DSF / DFF を関連付ける(&R)"));
    AppendMenuW(o, MF_STRING, IDM_UNASSOC, TR(L"関連付けを解除する(&U)"));
    AppendMenuW(o, MF_SEPARATOR, 0, nullptr);
    HMENU lg = CreatePopupMenu();
    AppendMenuW(lg, MF_STRING, IDM_LANG_JA, L"日本語");
    AppendMenuW(lg, MF_STRING, IDM_LANG_EN, L"English");
    AppendMenuW(o, MF_POPUP, (UINT_PTR)lg, TR(L"言語 / Language"));
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)o, TR(L"設定(&O)"));
    HMENU hl = CreatePopupMenu();
    AppendMenuW(hl, MF_STRING, IDM_MANUAL, TR(L"マニュアル(&M)\tF1"));
    AppendMenuW(hl, MF_STRING, IDM_ABOUT, TR(L"バージョン情報(&A)"));
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)hl, TR(L"ヘルプ(&H)"));
    return bar;
}

void make_fonts() {
    if (g_font) DeleteObject(g_font);
    if (g_fontBig) DeleteObject(g_fontBig);
    if (g_fontInfo) DeleteObject(g_fontInfo);
    if (g_fontInfoBold) DeleteObject(g_fontInfoBold);
    g_font = app_make_font(g_dpi, 9, false);
    // 黒い欄はメイリオ系の太めの字形で、小さくても潰れないようにする
    g_fontBig = app_make_font(g_dpi, 13, true, L"Meiryo UI");
    g_fontInfo = app_make_font(g_dpi, 10, false, L"Meiryo UI");
    g_fontInfoBold = app_make_font(g_dpi, 10, true, L"Meiryo UI");
}

LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        g_dpi = app_window_dpi(h);
        make_fonts();
        DragAcceptFiles(h, TRUE);
        SetTimer(h, 1, 100, nullptr);
        return 0;
    case WM_SIZE: do_layout(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mi = (MINMAXINFO*)l;
        mi->ptMinTrackSize.x = S(360); mi->ptMinTrackSize.y = S(150);
        return 0;
    }
    case WM_DPICHANGED: {
        g_dpi = HIWORD(w);
        make_fonts();
        RECT* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        do_layout();
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(h); return 0;
    case WM_TIMER: tick(); return 0;
    case WM_COMMAND: command(LOWORD(w)); return 0;
    case WM_INITMENUPOPUP: update_menu(); return 0;
    case WM_KEYDOWN: {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        switch (w) {
        case VK_SPACE: if (!(l & 0x40000000)) command(IDM_PLAYPAUSE); return 0;
        case VK_LEFT: command(IDM_BACK); return 0;
        case VK_RIGHT: command(IDM_FWD); return 0;
        case VK_UP: command(IDM_VOLUP); return 0;
        case VK_DOWN: command(IDM_VOLDOWN); return 0;
        case VK_PRIOR: command(IDM_PREV); return 0;
        case VK_NEXT: command(IDM_NEXT); return 0;
        case VK_OEM_PERIOD: case VK_DECIMAL: command(IDM_STOP); return 0;
        case VK_HOME: if (!g_st.path.empty()) g_player.seek_to(0); return 0;
        case VK_RETURN: if (list_mode() && g_plSel >= 0) play_path(pl_at(g_plSel)); return 0;
        case VK_F1: command(IDM_MANUAL); return 0;
        case 'O': command(ctrl ? IDM_OPEN : IDM_SETTINGS); return 0;
        case 'M': if (ctrl) command(IDM_MUTE); return 0;
        case 'I': if (ctrl) command(IDM_DETAIL); return 0;
        case 'A': if (ctrl) command(IDM_TOPMOST); return 0;
        }
        break;
    }
    case WM_APPCOMMAND:
        switch (GET_APPCOMMAND_LPARAM(l)) {
        case APPCOMMAND_MEDIA_PLAY_PAUSE: command(IDM_PLAYPAUSE); return TRUE;
        case APPCOMMAND_MEDIA_PLAY: if (g_st.state != OPS_PLAYING) command(IDM_PLAYPAUSE); return TRUE;
        case APPCOMMAND_MEDIA_PAUSE: if (g_st.state == OPS_PLAYING) command(IDM_PLAYPAUSE); return TRUE;
        case APPCOMMAND_MEDIA_STOP: command(IDM_STOP); return TRUE;
        case APPCOMMAND_MEDIA_NEXTTRACK: command(IDM_NEXT); return TRUE;
        case APPCOMMAND_MEDIA_PREVIOUSTRACK: command(IDM_PREV); return TRUE;
        }
        break;
    case WM_MOUSEWHEEL: {
        g_wheelAcc += GET_WHEEL_DELTA_WPARAM(w);
        int steps = g_wheelAcc / WHEEL_DELTA;
        {   // リストが収まりきらないとき、リストの上ではホイールでスクロールする (それ以外は音量)
            POINT wp = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
            ScreenToClient(h, &wp);
            int rows, count; list_metrics(rows, count);
            if (list_mode() && count > rows && PtInRect(&g_listRect, wp)) {
                if (steps) { g_wheelAcc -= steps * WHEEL_DELTA; g_plScroll -= steps * 3; clamp_scroll(); InvalidateRect(h, nullptr, FALSE); }
                return 0;
            }
        }
        if (steps) { g_wheelAcc -= steps * WHEEL_DELTA; set_volume(g_app.volume + steps * 5); InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        int row = row_from_point(pt);
        if (row >= 0) { g_plSel = row; play_path(pl_at(row)); InvalidateRect(h, nullptr, FALSE); return 0; }
        return SendMessageW(h, WM_LBUTTONDOWN, w, l);   // ボタンの連打などは普通のクリックとして扱う
    }
    case WM_LBUTTONDOWN: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        int hit = hit_test(pt);
        if (hit == HIT_NONE) {
            if (list_mode() && PtInRect(&g_listRect, pt)) {
                int row = row_from_point(pt);
                if (row >= 0) { g_plSel = row; InvalidateRect(h, nullptr, FALSE); }
                return 0;
            }
            if (PtInRect(&g_lay.info, pt) && !g_st.path.empty()) command(IDM_PLAYPAUSE);   // 黒い欄のクリックで再生/一時停止
            return 0;
        }
        SetCapture(h);
        g_down = hit; g_hot = hit;
        if (hit == HIT_SEEK && !g_st.path.empty() && g_st.durSec > 0) {
            // 押した位置へすぐ移動する。押したまま動かすと、離した位置へもう一度移動する。
            g_dragSeek = true; g_dragPos = seek_pos_from_x(pt.x);
            g_player.seek_to(g_dragPos);
        }
        else if (hit == HIT_VOL) { g_dragVol = true; set_volume(vol_from_x(pt.x)); }
        InvalidateRect(h, &g_lay.panel, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (g_dragSeek) g_dragPos = seek_pos_from_x(pt.x);
        else if (g_dragVol) set_volume(vol_from_x(pt.x));
        int hit = hit_test(pt);
        if (hit != g_hot || g_dragSeek || g_dragVol) {
            if (hit == HIT_ENDMODE && g_hot != HIT_ENDMODE) osd(end_mode_name(g_app.endMode));   // 絵だけではわかりにくいので、乗せたら説明を出す
            g_hot = hit; InvalidateRect(h, &g_lay.panel, FALSE);
        }
        int row = (g_dragSeek || g_dragVol) ? -1 : row_from_point(pt);
        if (row != g_plHover) { g_plHover = row; InvalidateRect(h, &g_lay.info, FALSE); }
        TRACKMOUSEEVENT te = { sizeof te, TME_LEAVE, h, 0 };
        TrackMouseEvent(&te);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hot != HIT_NONE || g_plHover != -1) { g_hot = HIT_NONE; g_plHover = -1; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONUP: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        // ReleaseCapture は WM_CAPTURECHANGED を呼んで下の状態を消すので、先に控えておく
        const int hit = hit_test(pt), down = g_down;
        const bool wasSeek = g_dragSeek, wasVol = g_dragVol;
        const double startPos = g_dragPos;
        g_dragSeek = g_dragVol = false; g_down = HIT_NONE;
        if (GetCapture() == h) ReleaseCapture();
        if (wasSeek) {
            double p = seek_pos_from_x(pt.x);
            if (p != startPos) g_player.seek_to(p);
        }
        else if (wasVol) {}
        else if (down == hit && hit >= 0 && hit < BTN_COUNT) button_click(hit);
        else if (down == hit && hit == HIT_MUTE) command(IDM_MUTE);
        else if (down == hit && hit == HIT_ENDMODE) { set_end_mode((g_app.endMode + 1) % 4); update_menu(); }
        InvalidateRect(h, &g_lay.panel, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED: g_dragSeek = g_dragVol = false; g_down = HIT_NONE; return 0;
    case WM_DROPFILES: {
        HDROP d = (HDROP)w;
        std::vector<std::wstring> items;
        UINT n = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; i++) {
            wchar_t f[MAX_PATH * 4];
            if (DragQueryFileW(d, i, f, (UINT)(sizeof f / sizeof f[0]))) items.push_back(f);
        }
        DragFinish(d);
        std::sort(items.begin(), items.end(), natural_less);
        open_items(items, false);
        SetForegroundWindow(h);
        return 0;
    }
    case WM_COPYDATA: {
        COPYDATASTRUCT* cd = (COPYDATASTRUCT*)l;
        if (cd && cd->dwData == kCopyOpen && cd->cbData >= sizeof(wchar_t)) {
            std::wstring p((const wchar_t*)cd->lpData, cd->cbData / sizeof(wchar_t));
            while (!p.empty() && p.back() == L'\0') p.pop_back();
            std::vector<std::wstring> items;
            for (size_t a = 0; a <= p.size();) {
                size_t b = p.find(L'\n', a);
                if (b == std::wstring::npos) b = p.size();
                if (b > a) items.push_back(p.substr(a, b - a));
                a = b + 1;
            }
            // エクスプローラーで複数選んで開くと 1 曲ずつ立て続けに届くので、続けて届いた分はリストに足す
            open_items(items, GetTickCount() - g_lastOpenTick < 1500);
            if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
            return TRUE;
        }
        return FALSE;
    }
    case WM_CLOSE: {
        WINDOWPLACEMENT wp; wp.length = sizeof wp;
        if (GetWindowPlacement(h, &wp)) {
            g_app.winX = wp.rcNormalPosition.left; g_app.winY = wp.rcNormalPosition.top;
            g_app.winW = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
            g_app.winH = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
        }
        app_save_settings();
        DestroyWindow(h);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(h, 1);
        g_player.shutdown();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
} // namespace

// ---------- 共有関数 ----------
UINT app_window_dpi(HWND h) {
    UINT d = GetDpiForWindow(h);
    return d ? d : 96;
}

HFONT app_make_font(UINT dpi, int pt, bool bold, const wchar_t* face) {
    NONCLIENTMETRICSW ncm; ncm.cbSize = sizeof ncm;
    LOGFONTW lf = {};
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0)) lf = ncm.lfMessageFont;
    else wcscpy(lf.lfFaceName, L"Yu Gothic UI");
    if (face) { wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1); lf.lfFaceName[LF_FACESIZE - 1] = 0; }
    lf.lfHeight = -MulDiv(pt, (int)dpi, 72);
    lf.lfWidth = 0;
    lf.lfWeight = bold ? FW_BOLD : FW_NORMAL;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lf.lfCharSet = DEFAULT_CHARSET;
    return CreateFontIndirectW(&lf);
}

std::wstring app_exe_dir() {
    wchar_t exe[MAX_PATH * 2]; GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof exe / sizeof exe[0]));
    return dir_name(exe);
}

bool g_iniIsNew = false;   // 今回の起動で INI を新しく作った (= 初回起動)

// 設定は EXE と同じフォルダの OtonumaPlayer.ini (書き込めない場所なら %APPDATA%\OtonumaPlayer)
std::wstring app_ini_path() {
    static std::wstring cached;
    if (!cached.empty()) return cached;
    std::wstring p = app_exe_dir() + L"\\OtonumaPlayer.ini";
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        wchar_t ad[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, ad))) {
            std::wstring d = std::wstring(ad) + L"\\OtonumaPlayer";
            CreateDirectoryW(d.c_str(), nullptr);
            p = d + L"\\OtonumaPlayer.ini";
            h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        }
    }
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz; sz.QuadPart = 0; GetFileSizeEx(h, &sz);
        if (sz.QuadPart == 0) {   // 日本語のデバイス名を保存できるよう UTF-16 で作る
            g_iniIsNew = true;
            const wchar_t head[] = L"\xFEFF[OtonumaPlayer]\r\n";
            DWORD wr; WriteFile(h, head, (DWORD)(wcslen(head) * sizeof(wchar_t)), &wr, nullptr);
        }
        CloseHandle(h);
    }
    cached = p;
    return cached;
}

void app_set_defaults(PlayerConfig& c) {
    c = PlayerConfig();
    c.dev[0].name = TR(L"第1デバイス");
    // 第1 (WASAPI 排他) で開けない機器 (Bluetooth ヘッドセットなど) でも、何もしなくても鳴るようにしておく
    c.dev[1].name = TR(L"第2デバイス"); c.dev[1].s.outType = BS_OUT_WASAPI_SHARED; c.dev[1].enabled = 1;
    c.dev[2].name = TR(L"第3デバイス"); c.dev[2].s.outType = BS_OUT_WASAPI_SHARED; c.dev[2].enabled = 0;
}

namespace {
const wchar_t kSec[] = L"OtonumaPlayer";
int ini_int_s(const wchar_t* sec, const wchar_t* k, int def) { return (int)GetPrivateProfileIntW(sec, k, def, app_ini_path().c_str()); }
double ini_dbl_s(const wchar_t* sec, const wchar_t* k, double def) {
    wchar_t b[64]; GetPrivateProfileStringW(sec, k, L"", b, 64, app_ini_path().c_str());
    return b[0] ? _wtof(b) : def;
}
std::wstring ini_str_s(const wchar_t* sec, const wchar_t* k, const std::wstring& def = std::wstring()) {
    wchar_t b[1024]; GetPrivateProfileStringW(sec, k, L"\x01", b, 1024, app_ini_path().c_str());
    return b[0] == 1 ? def : std::wstring(b);
}
void put_int_s(const wchar_t* sec, const wchar_t* k, int v) { wchar_t b[32]; swprintf(b, 32, L"%d", v); WritePrivateProfileStringW(sec, k, b, app_ini_path().c_str()); }
void put_dbl_s(const wchar_t* sec, const wchar_t* k, double v) { wchar_t b[32]; swprintf(b, 32, L"%.3f", v); WritePrivateProfileStringW(sec, k, b, app_ini_path().c_str()); }
void put_str_s(const wchar_t* sec, const wchar_t* k, const std::wstring& v) { WritePrivateProfileStringW(sec, k, (L"\"" + v + L"\"").c_str(), app_ini_path().c_str()); }
int ini_int(const wchar_t* k, int def) { return ini_int_s(kSec, k, def); }
void put_int(const wchar_t* k, int v) { put_int_s(kSec, k, v); }

// 出力先 1 つぶんの調整値を、指定したセクションから読む / 書く
void load_out(const wchar_t* sec, BsSettings& s) {
    s.outType = ini_int_s(sec, L"OutType", s.outType);
    s.devWasapi = ini_str_s(sec, L"DeviceWasapi", s.devWasapi); s.devShared = ini_str_s(sec, L"DeviceShared", s.devShared);
    s.devKs = ini_str_s(sec, L"DeviceKs", s.devKs); s.devAsio = ini_str_s(sec, L"DeviceAsio", s.devAsio);
    s.pacerHz = ini_dbl_s(sec, L"PacerHz", s.pacerHz);
    s.prefillSec = ini_dbl_s(sec, L"PrefillSec", s.prefillSec);
    s.driveMode = ini_int_s(sec, L"DriveMode", s.driveMode);
    s.spinUs = ini_int_s(sec, L"SpinUs", s.spinUs);
    s.ksQueue = ini_int_s(sec, L"KsQueue", s.ksQueue);
    s.rtLeadMs = ini_int_s(sec, L"RtLeadMs", s.rtLeadMs);
    s.startSilenceMs = ini_int_s(sec, L"StartSilenceMs", s.startSilenceMs);
    s.asioFirstCh = ini_int_s(sec, L"AsioFirstCh", s.asioFirstCh);
    s.outPriority = ini_int_s(sec, L"OutPriority", s.outPriority);
    s.cpuCore = ini_int_s(sec, L"OutCore", s.cpuCore);
    s.timerRes = ini_int_s(sec, L"TimerRes", s.timerRes);
    s.memLock = ini_int_s(sec, L"MemLock", s.memLock);
    s.dsdMode = ini_int_s(sec, L"DsdMode", s.dsdMode);
    s.dopMax = ini_int_s(sec, L"DopMax", s.dopMax);
    s.ksFallback = ini_int_s(sec, L"KsFallback", s.ksFallback);
}
void save_out(const wchar_t* sec, const BsSettings& s) {
    put_int_s(sec, L"OutType", s.outType);
    put_str_s(sec, L"DeviceWasapi", s.devWasapi); put_str_s(sec, L"DeviceShared", s.devShared);
    put_str_s(sec, L"DeviceKs", s.devKs); put_str_s(sec, L"DeviceAsio", s.devAsio);
    put_dbl_s(sec, L"PacerHz", s.pacerHz); put_dbl_s(sec, L"PrefillSec", s.prefillSec);
    put_int_s(sec, L"DriveMode", s.driveMode); put_int_s(sec, L"SpinUs", s.spinUs); put_int_s(sec, L"KsQueue", s.ksQueue);
    put_int_s(sec, L"RtLeadMs", s.rtLeadMs); put_int_s(sec, L"StartSilenceMs", s.startSilenceMs); put_int_s(sec, L"AsioFirstCh", s.asioFirstCh);
    put_int_s(sec, L"OutPriority", s.outPriority); put_int_s(sec, L"OutCore", s.cpuCore); put_int_s(sec, L"TimerRes", s.timerRes);
    put_int_s(sec, L"MemLock", s.memLock); put_int_s(sec, L"DsdMode", s.dsdMode); put_int_s(sec, L"DopMax", s.dopMax); put_int_s(sec, L"KsFallback", s.ksFallback);
}
const wchar_t* kDevSec[3] = { L"Device1", L"Device2", L"Device3" };
}

void app_load_settings() {
    PlayerConfig& c = g_app.cfg;
    app_set_defaults(c);
    if (ini_int_s(kDevSec[0], L"OutType", -999) != -999) {
        // デバイスプリセットごとのセクション [Device1]〜[Device3]
        for (int i = 0; i < 3; i++) {
            DevPreset& d = c.dev[i];
            d.name = ini_str_s(kDevSec[i], L"Name", d.name);
            d.devName = ini_str_s(kDevSec[i], L"DeviceName", d.devName);
            d.enabled = ini_int_s(kDevSec[i], L"Enabled", d.enabled);
            load_out(kDevSec[i], d.s);
            d.procPriority = ini_int_s(kDevSec[i], L"ProcPriority", d.procPriority);
            d.decodeCore = ini_int_s(kDevSec[i], L"DecodeCore", d.decodeCore);
        }
    } else if (ini_int(L"OutType", -999) != -999) {
        // v1.2.0 までの INI (出力先 1 つ + 第2・第3候補) を引き継ぐ。調整値は第1のものを全部に写す。
        DevPreset& d0 = c.dev[0];
        load_out(kSec, d0.s);
        d0.procPriority = ini_int(L"ProcPriority", 0); d0.decodeCore = ini_int(L"DecodeCore", -1);
        const wchar_t* tk[2] = { L"Alt1Type", L"Alt2Type" }; const wchar_t* dk[2] = { L"Alt1Device", L"Alt2Device" };
        for (int i = 0; i < 2; i++) {
            DevPreset& d = c.dev[i + 1];
            int t = ini_int(tk[i], i == 0 ? BS_OUT_WASAPI_SHARED : -1);
            std::wstring name = d.name;
            d = d0; d.name = name; d.enabled = t >= 0;
            d.s.outType = t >= 0 ? t : BS_OUT_WASAPI_SHARED;
            std::wstring dev = ini_str_s(kSec, dk[i]);
            switch (d.s.outType) {
            case BS_OUT_ASIO: d.s.devAsio = dev; break;
            case BS_OUT_WASAPI: d.s.devWasapi = dev; break;
            case BS_OUT_WASAPI_SHARED: d.s.devShared = dev; break;
            case BS_OUT_KS_AUTO: case BS_OUT_KS_PACKET: case BS_OUT_KS_RT: d.s.devKs = dev; break;
            }
        }
    }
    c.memPlay = ini_int(L"MemPlay", c.memPlay);
    c.dither = ini_int(L"Dither", c.dither);
    c.cueGap = ini_int(L"CueGap", c.cueGap);
    op_config_clamp(c);
    g_app.volume = ini_int(L"Volume", 100);
    if (g_app.volume < 0 || g_app.volume > 100) g_app.volume = 100;
    // v1.3.0 までの「次の曲を続けて再生」のオン/オフを引き継ぐ (オフ = 停止)
    g_app.endMode = ini_int(L"EndMode", ini_int(L"AutoNext", 1) != 0 ? 0 : 3);
    if (g_app.endMode < 0 || g_app.endMode > 3) g_app.endMode = 0;
    g_app.topMost = ini_int(L"TopMost", 0) != 0;
    g_app.detail = ini_int(L"Detail", 1) != 0;
    g_app.winX = ini_int(L"WinX", CW_USEDEFAULT); g_app.winY = ini_int(L"WinY", CW_USEDEFAULT);
    g_app.winW = ini_int(L"WinW", 0); g_app.winH = ini_int(L"WinH", 0);
}

void app_save_settings() {
    const PlayerConfig& c = g_app.cfg;
    for (int i = 0; i < 3; i++) {
        const DevPreset& d = c.dev[i];
        put_str_s(kDevSec[i], L"Name", d.name);
        put_str_s(kDevSec[i], L"DeviceName", d.devName);
        put_int_s(kDevSec[i], L"Enabled", d.enabled);
        save_out(kDevSec[i], d.s);
        put_int_s(kDevSec[i], L"ProcPriority", d.procPriority);
        put_int_s(kDevSec[i], L"DecodeCore", d.decodeCore);
    }
    put_int(L"MemPlay", c.memPlay); put_int(L"Dither", c.dither); put_int(L"CueGap", c.cueGap);
    put_str_s(kSec, L"Lang", g_app.lang == OP_LANG_EN ? L"en" : L"ja");
    put_int(L"Volume", g_app.volume);
    put_int(L"EndMode", g_app.endMode); put_int(L"AutoNext", g_app.endMode != 3); put_int(L"TopMost", g_app.topMost); put_int(L"Detail", g_app.detail);
    put_int(L"WinX", g_app.winX); put_int(L"WinY", g_app.winY); put_int(L"WinW", g_app.winW); put_int(L"WinH", g_app.winH);
}
namespace {
// 初回起動時の言語選択。日本語 / English の 2 つのボタンだけの小さなウインドウ。
int g_langPick = -1;
LRESULT CALLBACK lang_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == 1 || LOWORD(w) == 2) { g_langPick = LOWORD(w) == 2 ? OP_LANG_EN : OP_LANG_JA; DestroyWindow(h); }
        return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_CTLCOLORSTATIC: SetBkMode((HDC)w, TRANSPARENT); return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    return DefWindowProcW(h, m, w, l);
}

int system_lang() { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_JAPANESE ? OP_LANG_JA : OP_LANG_EN; }

int ask_language(HINSTANCE inst) {
    const int def = system_lang();
    WNDCLASSW wc = {};
    wc.lpfnWndProc = lang_proc; wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = L"OtonumaPlayerLang";
    RegisterClassW(&wc);
    const UINT dpi = GetDpiForSystem();
    auto S2 = [dpi](int v) { return MulDiv(v, (int)dpi, 96); };
    RECT rc = { 0, 0, S2(340), S2(130) };
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&rc, style, FALSE, WS_EX_DLGMODALFRAME);
    int w = rc.right - rc.left, hgt = rc.bottom - rc.top;
    HWND h = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, wc.lpszClassName, L"OtonumaPlayer", style,
                             (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - hgt) / 2, w, hgt,
                             nullptr, nullptr, inst, nullptr);
    if (!h) return def;
    HFONT font = app_make_font(dpi, 10, false);
    auto mk = [&](const wchar_t* cls, const wchar_t* t, DWORD st, int x, int y, int cw, int ch, int id) {
        HWND c = CreateWindowExW(0, cls, t, WS_CHILD | WS_VISIBLE | st, S2(x), S2(y), S2(cw), S2(ch), h, (HMENU)(INT_PTR)id, inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
        return c;
    };
    mk(L"STATIC", L"表示する言語を選んでください。\nChoose the display language.", SS_CENTER, 10, 16, 320, 44, -1);
    HWND bj = mk(L"BUTTON", L"日本語", (def == OP_LANG_JA ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON) | WS_TABSTOP, 40, 76, 120, 34, 1);
    HWND be = mk(L"BUTTON", L"English", (def == OP_LANG_EN ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON) | WS_TABSTOP, 180, 76, 120, 34, 2);
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(def == OP_LANG_EN ? be : bj);
    g_langPick = -1;
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {   // Enter はフォーカスのあるボタン
            HWND f = GetFocus();
            if (f == bj || f == be) { SendMessageW(h, WM_COMMAND, f == be ? 2 : 1, 0); continue; }
        }
        if (IsDialogMessageW(h, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    DeleteObject(font);
    return g_langPick >= 0 ? g_langPick : def;   // 選ばずに閉じたら Windows の表示言語に合わせる
}
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int show) {
    // コマンドライン: 最初の引数を再生するファイルとして扱う
    std::vector<std::wstring> args;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            for (int i = 1; i < argc; i++) if (argv[i][0]) args.push_back(full_path(argv[i]));
            LocalFree(argv);
        }
    }
    // 二重起動はしない。すでに動いていれば、そちらにファイルを渡して終わる。
    HANDLE mtx = CreateMutexW(nullptr, FALSE, L"Local\\OtonumaPlayer.Single");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = nullptr;
        for (int i = 0; i < 50 && !other; i++) { other = FindWindowW(kClass, nullptr); if (!other) Sleep(40); }
        if (other) {
            if (!args.empty()) {
                std::wstring file;
                for (auto& a : args) { if (!file.empty()) file += L'\n'; file += a; }
                COPYDATASTRUCT cd; cd.dwData = kCopyOpen;
                cd.cbData = (DWORD)((file.size() + 1) * sizeof(wchar_t)); cd.lpData = (PVOID)file.c_str();
                DWORD_PTR res = 0;
                SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 5000, &res);
            }
            if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
            return 0;
        }
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);
    // 言語: 初回起動 (INI が無い) なら選んでもらう。INI に指定が無ければ Windows の表示言語に合わせる。
    app_ini_path();
    if (g_iniIsNew) g_app.lang = ask_language(inst);
    else {
        std::wstring lg = ini_str_s(kSec, L"Lang");
        g_app.lang = lg == L"en" ? OP_LANG_EN : (lg == L"ja" ? OP_LANG_JA : system_lang());
    }
    op_set_lang(g_app.lang);
    { int lang = g_app.lang; app_load_settings(); g_app.lang = lang; }
    if (g_iniIsNew) app_save_settings();

    WNDCLASSEXW wc = {}; wc.cbSize = sizeof wc;
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc; wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    g_menu = build_menu();
    UINT sysDpi = GetDpiForSystem();
    int w = g_app.winW > 0 ? g_app.winW : MulDiv(440, (int)sysDpi, 96);
    int hgt = g_app.winH > 0 ? g_app.winH : MulDiv(300, (int)sysDpi, 96);
    int x = g_app.winX, y = g_app.winY;
    if (x != CW_USEDEFAULT) {   // 保存した位置が画面の外なら既定の位置に戻す
        RECT r = { x, y, x + w, y + hgt };
        if (!MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) x = y = CW_USEDEFAULT;
    }
    HWND hwnd = CreateWindowExW(g_app.topMost ? WS_EX_TOPMOST : 0, kClass, OP_APP_NAME_W, WS_OVERLAPPEDWINDOW,
                                x, y, w, hgt, nullptr, g_menu, inst, nullptr);
    if (!hwnd) return 1;

    g_player.init(hwnd);
    g_player.set_config(g_app.cfg, false);
    g_player.set_gain(volume_gain());
    g_player.set_next_provider([](const std::wstring& cur) { return auto_next(cur); });
    do_layout();
    if (!args.empty()) open_items(args, false);   // ウインドウを出す前に再生の準備を始める

    update_menu();
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (mtx) CloseHandle(mtx);
    return (int)msg.wParam;
}
