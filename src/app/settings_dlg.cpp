// settings_dlg.cpp - 「出力と音質の設定」ダイアログ (リソースを使わずコードで組み立てる)
//
// 使い方の流れ:
//   1. 下の欄で出力方式・デバイス・受け渡しの調整を決める
//   2. 「この設定で試す」で実際に鳴らして確かめる (登録済みのプリセットは変わらない)
//   3. 鳴ったら「第1に登録」「第2に登録」「第3に登録」のどれかで、優先順位を選んで登録する
// 再生時は第1から順に試し、最初に開けたデバイスプリセットで鳴らす。
#include "../common/lang.h"
#include "app.h"
#include <commctrl.h>
#include <initializer_list>
#include <vector>
#include <cwchar>
#include <cstdio>

namespace {
enum {
    IDC_OUT = 1001, IDC_DEV, IDC_VENDOR, IDC_HZ, IDC_DRIVE, IDC_SPIN, IDC_PREFILL, IDC_KSQ, IDC_RTLEAD, IDC_SILENCE,
    IDC_ASIOCH, IDC_PRIO, IDC_CORE, IDC_DCORE, IDC_TIMER, IDC_PROC, IDC_DSD, IDC_DOPMAX, IDC_MEMLOCK, IDC_MEMPLAY,
    IDC_KSFB, IDC_DITHER, IDC_CUEGAP, IDC_TEMPLATE, IDC_NAME, IDC_TRY, IDC_STATUS,
    IDC_USE1 = 1100, IDC_USE2, IDC_USE3, IDC_SUM1 = 1110, IDC_SUM2, IDC_SUM3, IDC_LOAD1 = 1120, IDC_LOAD2, IDC_LOAD3,
    IDC_REG1 = 1130, IDC_REG2, IDC_REG3
};

struct Dlg {
    HWND hwnd = nullptr, owner = nullptr;
    HFONT font = nullptr, fontBold = nullptr;
    UINT dpi = 96;
    bool done = false;
    bool trying = false;          // 「この設定で試す」で鳴らしている
    PlayerConfig work;            // 登録済みのプリセットと共通設定
    DevPreset edit;               // 下の欄で調整中の設定
    std::vector<BsDeviceInfo> devs;
    int missingIndex = -1;        // devs の中で、今つながっていないデバイスの行
    std::wstring lastStatus;
    int S(int v) const { return MulDiv(v, (int)dpi, 96); }
};
Dlg* g_d = nullptr;

const int kOutTypes[] = { BS_OUT_WASAPI, BS_OUT_WASAPI_SHARED, BS_OUT_KS_AUTO, BS_OUT_KS_PACKET, BS_OUT_KS_RT, BS_OUT_ASIO, BS_OUT_NULL };
const int kNumTypes = (int)(sizeof kOutTypes / sizeof kOutTypes[0]);

HWND mk(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, g_d->S(x), g_d->S(y), g_d->S(w), g_d->S(h),
                             g_d->hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_d->font, TRUE);
    return c;
}
void label(const wchar_t* t, int x, int y, int w) { mk(L"STATIC", t, SS_LEFT, x, y + 3, w, 18, -1); }
HWND combo(int id, int x, int y, int w) { return mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x, y, w, 300, id); }
HWND edit(int id, int x, int y, int w) { return mk(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, x, y, w, 22, id, WS_EX_CLIENTEDGE); }
HWND check(int id, const wchar_t* t, int x, int y, int w) { return mk(L"BUTTON", t, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 20, id); }
HWND button(int id, const wchar_t* t, int x, int y, int w, bool def = false) { return mk(L"BUTTON", t, (def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON) | WS_TABSTOP, x, y, w, 26, id); }
void group(const wchar_t* t, int x, int y, int w, int h) { mk(L"BUTTON", t, BS_GROUPBOX, x, y, w, h, -1); }

void add(int id, const wchar_t* s) { SendDlgItemMessageW(g_d->hwnd, id, CB_ADDSTRING, 0, (LPARAM)s); }
void sel(int id, int i) { SendDlgItemMessageW(g_d->hwnd, id, CB_SETCURSEL, (WPARAM)i, 0); }
int cur(int id) { return (int)SendDlgItemMessageW(g_d->hwnd, id, CB_GETCURSEL, 0, 0); }
void set_num(int id, double v, int prec = 0) { wchar_t b[32]; swprintf(b, 32, L"%.*f", prec, v); SetDlgItemTextW(g_d->hwnd, id, b); }
double get_num(int id) { wchar_t b[32] = {0}; GetDlgItemTextW(g_d->hwnd, id, b, 32); return _wtof(b); }
void set_chk(int id, int v) { CheckDlgButton(g_d->hwnd, id, v ? BST_CHECKED : BST_UNCHECKED); }
int get_chk(int id) { return IsDlgButtonChecked(g_d->hwnd, id) == BST_CHECKED; }

int out_type_sel() { int i = cur(IDC_OUT); return i >= 0 && i < kNumTypes ? kOutTypes[i] : BS_OUT_WASAPI; }

std::wstring* dev_field(BsSettings& s, int type) {
    switch (type) {
    case BS_OUT_ASIO: return &s.devAsio;
    case BS_OUT_WASAPI: return &s.devWasapi;
    case BS_OUT_WASAPI_SHARED: return &s.devShared;
    case BS_OUT_KS_AUTO: case BS_OUT_KS_PACKET: case BS_OUT_KS_RT: return &s.devKs;
    }
    return nullptr;
}

// デバイスの一覧を作り直す。保存してあるデバイスが今つながっていなくても、設定は消さずに残す。
void fill_devices() {
    int type = out_type_sel();
    HWND c = GetDlgItem(g_d->hwnd, IDC_DEV);
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    std::vector<BsDeviceInfo>& devs = g_d->devs;
    devs.clear();
    g_d->missingIndex = -1;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    bs_enum_devices(type, devs);
    SetCursor(old);
    std::wstring* f = dev_field(g_d->edit.s, type);
    std::wstring want = f ? *f : std::wstring();
    int pick = -1;
    for (size_t i = 0; i < devs.size(); i++) {
        SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)devs[i].name.c_str());
        if (devs[i].id == want) pick = (int)i;
    }
    if (pick < 0 && !want.empty()) {
        std::wstring n = g_d->edit.devName.empty() ? TR(L"（未接続のデバイス）") : g_d->edit.devName + TR(L"（未接続）");
        devs.push_back(BsDeviceInfo{ want, n });
        g_d->missingIndex = (int)devs.size() - 1;
        SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)n.c_str());
        pick = (int)devs.size() - 1;
    }
    if (pick < 0 && !devs.empty()) pick = 0;
    SendMessageW(c, CB_SETCURSEL, (WPARAM)pick, 0);
    EnableWindow(GetDlgItem(g_d->hwnd, IDC_VENDOR), type == BS_OUT_ASIO);
}

// 調整中の設定 (edit) → 画面
void to_controls() {
    const DevPreset& d = g_d->edit;
    const BsSettings& s = d.s;
    for (int i = 0; i < kNumTypes; i++) if (kOutTypes[i] == s.outType) sel(IDC_OUT, i);
    fill_devices();
    SetDlgItemTextW(g_d->hwnd, IDC_NAME, d.name.c_str());
    set_num(IDC_HZ, s.pacerHz, s.pacerHz == (int)s.pacerHz ? 0 : 1);
    sel(IDC_DRIVE, s.driveMode);
    set_num(IDC_SPIN, s.spinUs);
    set_num(IDC_PREFILL, s.prefillSec, 1);
    set_num(IDC_KSQ, s.ksQueue);
    set_num(IDC_RTLEAD, s.rtLeadMs);
    set_num(IDC_SILENCE, s.startSilenceMs);
    set_num(IDC_ASIOCH, s.asioFirstCh);
    sel(IDC_PRIO, s.outPriority);
    sel(IDC_CORE, s.cpuCore + 1);
    sel(IDC_DCORE, d.decodeCore + 1);
    sel(IDC_TIMER, s.timerRes);
    sel(IDC_PROC, d.procPriority);
    sel(IDC_DSD, s.dsdMode);
    sel(IDC_DOPMAX, s.dopMax);
    set_chk(IDC_MEMLOCK, s.memLock);
    set_chk(IDC_KSFB, s.ksFallback);
}

// 画面 → 調整中の設定 (edit)
void from_controls() {
    DevPreset& d = g_d->edit;
    BsSettings& s = d.s;
    s.outType = out_type_sel();
    int i = cur(IDC_DEV);
    if (i >= 0 && i < (int)g_d->devs.size()) {
        if (std::wstring* f = dev_field(s, s.outType)) *f = g_d->devs[(size_t)i].id;
        // つながっていないデバイスの行 (「…（未接続）」) を選んでいるときは、保存してある表示名をそのまま使う
        if (i != g_d->missingIndex) d.devName = g_d->devs[(size_t)i].name;
    }
    wchar_t nb[64] = {0}; GetDlgItemTextW(g_d->hwnd, IDC_NAME, nb, 64);
    d.name = nb;
    s.pacerHz = get_num(IDC_HZ);
    s.driveMode = cur(IDC_DRIVE);
    s.spinUs = (int)get_num(IDC_SPIN);
    s.prefillSec = get_num(IDC_PREFILL);
    s.ksQueue = (int)get_num(IDC_KSQ);
    s.rtLeadMs = (int)get_num(IDC_RTLEAD);
    s.startSilenceMs = (int)get_num(IDC_SILENCE);
    s.asioFirstCh = (int)get_num(IDC_ASIOCH);
    s.outPriority = cur(IDC_PRIO);
    s.cpuCore = cur(IDC_CORE) - 1;
    d.decodeCore = cur(IDC_DCORE) - 1;
    s.timerRes = cur(IDC_TIMER);
    d.procPriority = cur(IDC_PROC);
    s.dsdMode = cur(IDC_DSD);
    s.dopMax = cur(IDC_DOPMAX);
    s.memLock = get_chk(IDC_MEMLOCK);
    s.ksFallback = get_chk(IDC_KSFB);
    PlayerConfig tmp; tmp.dev[0] = d; op_config_clamp(tmp);   // 範囲外の値を丸める
    int en = d.enabled; d = tmp.dev[0]; d.enabled = en;
}

// 登録済みプリセットの 1 行の説明: 「名前 ― 方式 / デバイス / 10 Hz」
std::wstring summary(const DevPreset& d) {
    wchar_t hz[32]; swprintf(hz, 32, L"%.4g Hz", d.s.pacerHz);
    std::wstring t = d.name.empty() ? TR(L"(名前なし)") : d.name;
    t += TR(L" ― "); t += bs_out_type_name(d.s.outType);
    BsSettings tmp = d.s;
    std::wstring* f = dev_field(tmp, d.s.outType);
    if (!d.devName.empty()) t += L" / " + d.devName;
    else if (f && f->empty() && (d.s.outType == BS_OUT_WASAPI || d.s.outType == BS_OUT_WASAPI_SHARED)) t += TR(L" / 既定の出力デバイス");
    if (d.s.outType != BS_OUT_WASAPI_SHARED) t += std::wstring(L" / ") + hz;
    return t;
}
void show_presets() {
    for (int i = 0; i < 3; i++) {
        SetDlgItemTextW(g_d->hwnd, IDC_SUM1 + i, summary(g_d->work.dev[i]).c_str());
        set_chk(IDC_USE1 + i, g_d->work.dev[i].enabled);
        EnableWindow(GetDlgItem(g_d->hwnd, IDC_SUM1 + i), g_d->work.dev[i].enabled);
    }
}

// 登録済みのプリセットと共通設定を保存して、再生エンジンへ渡す
void commit(bool restart) {
    g_d->work.memPlay = get_chk(IDC_MEMPLAY);
    g_d->work.dither = get_chk(IDC_DITHER);
    g_d->work.cueGap = get_chk(IDC_CUEGAP);
    op_config_clamp(g_d->work);
    g_app.cfg = g_d->work;
    app_save_settings();
    g_player.set_config(g_app.cfg, restart);
}

void set_status(const std::wstring& t) {
    if (t == g_d->lastStatus) return;
    g_d->lastStatus = t;
    SetDlgItemTextW(g_d->hwnd, IDC_STATUS, t.c_str());
}

// 「この設定で試す」: 登録はせず、下の欄の設定だけで鳴らしてみる
void try_now() {
    from_controls();
    to_controls();
    commit(false);                 // メモリ再生などの共通設定は先に反映
    g_player.set_trial(&g_d->edit, true);
    g_d->trying = true;
    set_status(TR(L"試しています..."));
}

// 第 n (0〜2) に登録する
void register_to(int n) {
    from_controls();
    DevPreset d = g_d->edit;
    d.enabled = 1;
    if (d.name.empty()) { wchar_t b[32]; swprintf(b, 32, TR(L"第%dデバイス"), n + 1); d.name = b; }
    g_d->work.dev[n] = d;
    g_d->edit = d;
    to_controls();
    show_presets();
    // 試している最中ならそのまま鳴らし続ける (閉じたときに通常の優先順位に戻る)。そうでなければ今の再生に反映する。
    commit(!g_d->trying);
    wchar_t b[96]; swprintf(b, 96, TR(L"第%dに登録しました。"), n + 1);
    set_status(b);
}

// 第 n のプリセットを下の欄に呼び出す
void load_from(int n) {
    g_d->edit = g_d->work.dev[n];
    to_controls();
    wchar_t b[96]; swprintf(b, 96, TR(L"第%dの設定を呼び出しました。変えたあと「この設定で試す」で確かめられます。"), n + 1);
    set_status(b);
}

// 調整のひな形: 出力方式とデバイスはそのままに、受け渡しまわりだけを入れ替える
void load_template(int i) {
    from_controls();
    DevPreset& d = g_d->edit;
    BsSettings keep = d.s;
    BsSettings s;   // 既定値
    s.outType = keep.outType; s.devWasapi = keep.devWasapi; s.devShared = keep.devShared; s.devKs = keep.devKs; s.devAsio = keep.devAsio;
    s.asioFirstCh = keep.asioFirstCh; s.dsdMode = keep.dsdMode; s.dopMax = keep.dopMax;
    d.procPriority = 0; d.decodeCore = -1;
    switch (i) {
    case 1:   // 標準
        break;
    case 2:   // まとめて渡す
        s.pacerHz = 1; s.driveMode = BS_DRIVE_EVENT; s.prefillSec = 10; s.memLock = 1;
        s.outPriority = BS_PRIO_CRITICAL; s.ksQueue = 2;
        break;
    case 3:   // 細かく渡す
        s.pacerHz = 700; s.driveMode = BS_DRIVE_TIMER_SPIN; s.spinUs = 100; s.prefillSec = 2;
        s.outPriority = BS_PRIO_TIMECRITICAL; s.timerRes = BS_TIMER_05MS; s.ksQueue = 4; d.procPriority = 1;
        break;
    case 4:   // 控えめ
        s.pacerHz = 5; s.driveMode = BS_DRIVE_EVENT; s.prefillSec = 5; s.outPriority = BS_PRIO_MMCSS; s.ksQueue = 4;
        break;
    }
    d.s = s;
    to_controls();
}

// 試している結果を表示する (タイマーで定期的に呼ぶ)
void poll_status() {
    if (!g_d->trying) return;
    PlayerStatus st;
    g_player.get_status(st);
    if (!st.lastError.empty()) { set_status(TR(L"鳴らせませんでした: ") + st.lastError); return; }
    if (st.path.empty()) { set_status(TR(L"曲が開かれていません。メイン画面で曲を開いてから試してください。")); return; }
    if (st.streamOpen && st.preset == 3) {
        wchar_t b[64]; swprintf(b, 64, TR(L" / 途切れ %u 回"), st.underruns);
        set_status(TR(L"この設定で再生中: ") + st.deviceName + L" / " + st.backendInfo + b);
    } else set_status(TR(L"試しています..."));
}

void build() {
    const int L1 = 16, C1 = 150, L2 = 330, C2 = 470, CW = 140, R = 24;
    int y = 8;
    group(TR(L"登録済みのデバイスプリセット（再生時は第1から順に試し、最初に使えたもので鳴らします）"), 8, y, 624, 22 + R * 3);
    for (int i = 0; i < 3; i++) {
        wchar_t b[16]; swprintf(b, 16, TR(L"第%d"), i + 1);
        HWND c = check(IDC_USE1 + i, b, L1, y + 21 + R * i, 50);
        if (i == 0) EnableWindow(c, FALSE);
        mk(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX, L1 + 54, y + 23 + R * i, 460, 18, IDC_SUM1 + i);
        mk(L"BUTTON", TR(L"呼び出す"), BS_PUSHBUTTON | WS_TABSTOP, 540, y + 17 + R * i, 80, 24, IDC_LOAD1 + i);
    }
    y += 26 + R * 3;

    group(TR(L"調整する設定（鳴ることを確かめてから、下のボタンで登録します）"), 8, y, 624, 20 + R * 2);
    label(TR(L"出力方式"), L1, y + 19, 130); combo(IDC_OUT, C1, y + 17, 220);
    mk(L"BUTTON", TR(L"ASIO パネル..."), BS_PUSHBUTTON | WS_TABSTOP, 500, y + 17, 120, 24, IDC_VENDOR);
    label(TR(L"デバイス"), L1, y + 19 + R, 130); combo(IDC_DEV, C1, y + 17 + R, 470);
    y += 24 + R * 2;

    group(TR(L"DAC への受け渡し"), 8, y, 624, 20 + R * 4);
    label(TR(L"受け渡し周期 (Hz)"), L1, y + 19, 130); edit(IDC_HZ, C1, y + 17, 70);
    label(TR(L"駆動方式"), L2, y + 19, 130); combo(IDC_DRIVE, C2, y + 17, CW);
    label(TR(L"先読みバッファ (秒)"), L1, y + 19 + R, 130); edit(IDC_PREFILL, C1, y + 17 + R, 70);
    label(TR(L"スピン時間 (μs)"), L2, y + 19 + R, 130); edit(IDC_SPIN, C2, y + 17 + R, 70);
    label(TR(L"KS キュー数"), L1, y + 19 + R * 2, 130); edit(IDC_KSQ, C1, y + 17 + R * 2, 70);
    label(TR(L"WaveRT 先行量 (ms)"), L2, y + 19 + R * 2, 130); edit(IDC_RTLEAD, C2, y + 17 + R * 2, 70);
    label(TR(L"開始時の無音 (ms)"), L1, y + 19 + R * 3, 130); edit(IDC_SILENCE, C1, y + 17 + R * 3, 70);
    label(TR(L"ASIO 先頭チャンネル"), L2, y + 19 + R * 3, 130); edit(IDC_ASIOCH, C2, y + 17 + R * 3, 70);
    y += 24 + R * 4;

    group(TR(L"スレッドと OS"), 8, y, 624, 20 + R * 3);
    label(TR(L"出力スレッド優先度"), L1, y + 19, 130); combo(IDC_PRIO, C1, y + 17, 170);
    label(TR(L"タイマー分解能"), L2, y + 19, 130); combo(IDC_TIMER, C2, y + 17, CW);
    label(TR(L"出力スレッドのコア"), L1, y + 19 + R, 130); combo(IDC_CORE, C1, y + 17 + R, 100);
    label(TR(L"デコードのコア"), L2, y + 19 + R, 130); combo(IDC_DCORE, C2, y + 17 + R, 100);
    label(TR(L"プロセス優先度"), L1, y + 19 + R * 2, 130); combo(IDC_PROC, C1, y + 17 + R * 2, 100);
    check(IDC_MEMLOCK, TR(L"バッファを物理メモリに固定する"), L2, y + 19 + R * 2, 280);
    y += 24 + R * 3;

    group(TR(L"DSD ほか"), 8, y, 624, 20 + R * 2);
    label(TR(L"DSD の送り方"), L1, y + 19, 130); combo(IDC_DSD, C1, y + 17, 170);
    label(TR(L"DoP で送る上限"), L2, y + 19, 130); combo(IDC_DOPMAX, C2, y + 17, CW);
    label(TR(L"調整のひな形"), L1, y + 19 + R, 130); combo(IDC_TEMPLATE, C1, y + 17 + R, 170);
    check(IDC_KSFB, TR(L"KS で開けないときは WASAPI 排他に切り替える"), L2, y + 19 + R, 290);
    y += 26 + R * 2;

    // 試す → 登録
    label(TR(L"プリセットの名前"), L1, y + 2, 130); edit(IDC_NAME, C1, y, 170);
    button(IDC_TRY, TR(L"この設定で試す"), 330, y - 2, 110, true);
    button(IDC_REG1, TR(L"第1に登録"), 446, y - 2, 60);
    button(IDC_REG2, TR(L"第2に登録"), 508, y - 2, 60);
    button(IDC_REG3, TR(L"第3に登録"), 570, y - 2, 60);
    y += 30;
    mk(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, L1, y, 610, 32, IDC_STATUS);
    y += 34;

    group(TR(L"全デバイス共通"), 8, y, 624, 20 + 22 * 2);
    check(IDC_MEMPLAY, TR(L"ファイル全体をメモリに読み込んでから再生する"), L1, y + 17, 300);
    check(IDC_CUEGAP, TR(L"CUE のプリギャップを再現する"), L2, y + 17, 290);
    check(IDC_DITHER, TR(L"音量を下げたときに TPDF ディザをかける"), L1, y + 40, 300);
    button(IDCANCEL, TR(L"閉じる"), 534, y + 30, 86);
    y += 26 + 22 * 2;

    for (int t : kOutTypes) add(IDC_OUT, bs_out_type_name(t));
    add(IDC_DRIVE, TR(L"イベント")); add(IDC_DRIVE, TR(L"タイマー")); add(IDC_DRIVE, TR(L"タイマー＋スピン"));
    add(IDC_PRIO, TR(L"MMCSS 通常")); add(IDC_PRIO, L"MMCSS Critical"); add(IDC_PRIO, L"TIME_CRITICAL");
    add(IDC_TIMER, TR(L"OS 既定")); add(IDC_TIMER, L"1 ms"); add(IDC_TIMER, L"0.5 ms");
    add(IDC_PROC, TR(L"通常")); add(IDC_PROC, TR(L"高"));
    add(IDC_DSD, TR(L"自動 (ネイティブ優先)")); add(IDC_DSD, TR(L"ネイティブのみ")); add(IDC_DSD, TR(L"DoP のみ"));
    add(IDC_DOPMAX, L"DSD64"); add(IDC_DOPMAX, L"DSD128"); add(IDC_DOPMAX, L"DSD256"); add(IDC_DOPMAX, L"DSD512");
    SYSTEM_INFO si; GetSystemInfo(&si);
    int ncpu = (int)si.dwNumberOfProcessors; if (ncpu > 64) ncpu = 64;
    for (int id : { (int)IDC_CORE, (int)IDC_DCORE }) {
        add(id, TR(L"自動"));
        for (int i = 0; i < ncpu; i++) { wchar_t b[16]; swprintf(b, 16, TR(L"コア %d"), i); add(id, b); }
    }
    add(IDC_TEMPLATE, TR(L"（選ぶと置き換えます）"));
    add(IDC_TEMPLATE, TR(L"標準 (10 Hz・イベント)"));
    add(IDC_TEMPLATE, TR(L"まとめて渡す (1 Hz)"));
    add(IDC_TEMPLATE, TR(L"細かく渡す (700 Hz)"));
    add(IDC_TEMPLATE, TR(L"控えめ (5 Hz)"));
    sel(IDC_TEMPLATE, 0);
    set_chk(IDC_MEMPLAY, g_d->work.memPlay);
    set_chk(IDC_DITHER, g_d->work.dither);
    set_chk(IDC_CUEGAP, g_d->work.cueGap);
    to_controls();
    show_presets();
    set_status(TR(L"下の欄を調整して「この設定で試す」で鳴らし、鳴ったら「第1〜第3に登録」で優先順位を選んで登録します。"));

    RECT rc = { 0, 0, g_d->S(640), g_d->S(y + 8) };
    AdjustWindowRectEx(&rc, (DWORD)GetWindowLongPtrW(g_d->hwnd, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrW(g_d->hwnd, GWL_EXSTYLE));
    RECT orc; GetWindowRect(g_d->owner, &orc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    int x = orc.left + 30, yy = orc.top + 30;
    HMONITOR mon = MonitorFromWindow(g_d->owner, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(mon, &mi)) {
        if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
        if (yy + h > mi.rcWork.bottom) yy = mi.rcWork.bottom - h;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (yy < mi.rcWork.top) yy = mi.rcWork.top;
    }
    SetWindowPos(g_d->hwnd, nullptr, x, yy, w, h, SWP_NOZORDER);
}

LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id >= IDC_REG1 && id <= IDC_REG3) { register_to(id - IDC_REG1); return 0; }
        if (id >= IDC_LOAD1 && id <= IDC_LOAD3) { load_from(id - IDC_LOAD1); return 0; }
        if (id >= IDC_USE2 && id <= IDC_USE3) {
            g_d->work.dev[id - IDC_USE1].enabled = get_chk(id);
            show_presets();
            commit(!g_d->trying);
            return 0;
        }
        switch (id) {
        case IDOK: case IDC_TRY: try_now(); return 0;      // Enter は「試す」
        case IDCANCEL: g_d->done = true; return 0;
        case IDC_OUT: if (HIWORD(w) == CBN_SELCHANGE) fill_devices(); return 0;
        case IDC_TEMPLATE:
            if (HIWORD(w) == CBN_SELCHANGE) { int i = cur(IDC_TEMPLATE); if (i > 0) load_template(i); sel(IDC_TEMPLATE, 0); }
            return 0;
        case IDC_MEMPLAY: case IDC_DITHER: case IDC_CUEGAP:
            if (HIWORD(w) == BN_CLICKED) commit(!g_d->trying && id != IDC_DITHER);
            return 0;
        case IDC_VENDOR:
            // 下の欄で選んでいる ASIO ドライバのパネルを開く
            from_controls();
            g_player.set_trial(&g_d->edit, false);
            g_d->trying = true;
            g_player.vendor_panel(3);
            return 0;
        }
        break;
    }
    case WM_TIMER: poll_status(); return 0;
    case WM_CLOSE: g_d->done = true; return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w;
        SetBkMode(dc, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    }
    return DefWindowProcW(h, m, w, l);
}
} // namespace

void app_show_settings(HWND owner) {
    if (g_d) return;
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = proc; wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszClassName = L"OtonumaPlayerSettings";
        RegisterClassW(&wc);
        reg = true;
    }
    Dlg d; g_d = &d;
    d.owner = owner; d.work = g_app.cfg;
    // 最初は、今鳴らしているプリセット (なければ第1) を下の欄に出す
    PlayerStatus st; g_player.get_status(st);
    d.edit = d.work.dev[st.preset >= 0 && st.preset < 3 ? st.preset : 0];
    d.dpi = app_window_dpi(owner);
    d.font = app_make_font(d.dpi, 9, false);
    d.hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, L"OtonumaPlayerSettings", TR(L"出力と音質の設定"),
                             WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, 100, 100, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    build();
    SetTimer(d.hwnd, 1, 300, nullptr);
    EnableWindow(owner, FALSE);
    ShowWindow(d.hwnd, SW_SHOW);
    SetFocus(GetDlgItem(d.hwnd, IDC_OUT));
    MSG msg;
    while (!d.done) {
        BOOL r = GetMessageW(&msg, nullptr, 0, 0);
        if (r <= 0) { if (r == 0) PostQuitMessage((int)msg.wParam); break; }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && (msg.hwnd == d.hwnd || IsChild(d.hwnd, msg.hwnd))) { d.done = true; continue; }
        if (IsDialogMessageW(d.hwnd, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    KillTimer(d.hwnd, 1);
    // 共通設定を保存し、試し鳴らしをやめて通常の優先順位 (第1から順) に戻す
    commit(false);
    if (d.trying) g_player.set_trial(nullptr, true);
    EnableWindow(owner, TRUE);
    DestroyWindow(d.hwnd);
    DeleteObject(d.font);
    SetForegroundWindow(owner);
    g_d = nullptr;
}
