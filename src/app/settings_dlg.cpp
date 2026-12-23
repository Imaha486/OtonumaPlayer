// settings_dlg.cpp - 「出力と音質の設定」ダイアログ (リソースを使わずコードで組み立てる)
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
    IDC_KSFB, IDC_DITHER, IDC_PRESET, IDC_APPLY, IDC_NOTE
};

struct Dlg {
    HWND hwnd = nullptr, owner = nullptr;
    HFONT font = nullptr;
    UINT dpi = 96;
    bool done = false;
    PlayerConfig work;
    std::vector<BsDeviceInfo> devs;
    int S(int v) const { return MulDiv(v, (int)dpi, 96); }
};
Dlg* g_d = nullptr;

const int kOutTypes[] = { BS_OUT_WASAPI, BS_OUT_KS_AUTO, BS_OUT_KS_PACKET, BS_OUT_KS_RT, BS_OUT_ASIO, BS_OUT_NULL };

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
void group(const wchar_t* t, int x, int y, int w, int h) { mk(L"BUTTON", t, BS_GROUPBOX, x, y, w, h, -1); }

void add(int id, const wchar_t* s) { SendDlgItemMessageW(g_d->hwnd, id, CB_ADDSTRING, 0, (LPARAM)s); }
void sel(int id, int i) { SendDlgItemMessageW(g_d->hwnd, id, CB_SETCURSEL, (WPARAM)i, 0); }
int cur(int id) { return (int)SendDlgItemMessageW(g_d->hwnd, id, CB_GETCURSEL, 0, 0); }
void set_num(int id, double v, int prec = 0) { wchar_t b[32]; swprintf(b, 32, L"%.*f", prec, v); SetDlgItemTextW(g_d->hwnd, id, b); }
double get_num(int id) { wchar_t b[32] = {0}; GetDlgItemTextW(g_d->hwnd, id, b, 32); return _wtof(b); }
void set_chk(int id, int v) { CheckDlgButton(g_d->hwnd, id, v ? BST_CHECKED : BST_UNCHECKED); }
int get_chk(int id) { return IsDlgButtonChecked(g_d->hwnd, id) == BST_CHECKED; }

int out_type_sel() { int i = cur(IDC_OUT); return i >= 0 && i < (int)(sizeof kOutTypes / sizeof kOutTypes[0]) ? kOutTypes[i] : BS_OUT_WASAPI; }

std::wstring* dev_field(BsSettings& s, int type) {
    switch (type) {
    case BS_OUT_ASIO: return &s.devAsio;
    case BS_OUT_WASAPI: return &s.devWasapi;
    case BS_OUT_KS_AUTO: case BS_OUT_KS_PACKET: case BS_OUT_KS_RT: return &s.devKs;
    }
    return nullptr;
}

void fill_devices() {
    int type = out_type_sel();
    HWND c = GetDlgItem(g_d->hwnd, IDC_DEV);
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    g_d->devs.clear();
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    bs_enum_devices(type, g_d->devs);
    SetCursor(old);
    std::wstring* f = dev_field(g_d->work.out, type);
    int pick = -1, base = 0;
    if (type == BS_OUT_WASAPI) { SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)L"（Windows の既定のデバイス）"); base = 1; if (f && f->empty()) pick = 0; }
    for (size_t i = 0; i < g_d->devs.size(); i++) {
        SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)g_d->devs[i].name.c_str());
        if (f && !f->empty() && g_d->devs[i].id == *f) pick = (int)i + base;
    }
    if (pick < 0 && SendMessageW(c, CB_GETCOUNT, 0, 0) > 0) pick = 0;
    SendMessageW(c, CB_SETCURSEL, (WPARAM)pick, 0);
    EnableWindow(GetDlgItem(g_d->hwnd, IDC_VENDOR), type == BS_OUT_ASIO);
}

void to_controls() {
    const PlayerConfig& c = g_d->work;
    for (int i = 0; i < (int)(sizeof kOutTypes / sizeof kOutTypes[0]); i++) if (kOutTypes[i] == c.out.outType) sel(IDC_OUT, i);
    fill_devices();
    set_num(IDC_HZ, c.out.pacerHz, c.out.pacerHz == (int)c.out.pacerHz ? 0 : 1);
    sel(IDC_DRIVE, c.out.driveMode);
    set_num(IDC_SPIN, c.out.spinUs);
    set_num(IDC_PREFILL, c.out.prefillSec, 1);
    set_num(IDC_KSQ, c.out.ksQueue);
    set_num(IDC_RTLEAD, c.out.rtLeadMs);
    set_num(IDC_SILENCE, c.out.startSilenceMs);
    set_num(IDC_ASIOCH, c.out.asioFirstCh);
    sel(IDC_PRIO, c.out.outPriority);
    sel(IDC_CORE, c.out.cpuCore + 1);
    sel(IDC_DCORE, c.decodeCore + 1);
    sel(IDC_TIMER, c.out.timerRes);
    sel(IDC_PROC, c.procPriority);
    sel(IDC_DSD, c.out.dsdMode);
    sel(IDC_DOPMAX, c.out.dopMax);
    set_chk(IDC_MEMLOCK, c.out.memLock);
    set_chk(IDC_MEMPLAY, c.memPlay);
    set_chk(IDC_KSFB, c.out.ksFallback);
    set_chk(IDC_DITHER, c.dither);
}

void from_controls() {
    PlayerConfig& c = g_d->work;
    c.out.outType = out_type_sel();
    std::wstring* f = dev_field(c.out, c.out.outType);
    if (f) {
        int i = cur(IDC_DEV);
        int base = c.out.outType == BS_OUT_WASAPI ? 1 : 0;
        if (i - base >= 0 && i - base < (int)g_d->devs.size()) *f = g_d->devs[(size_t)(i - base)].id;
        else if (c.out.outType == BS_OUT_WASAPI) f->clear();
    }
    c.out.pacerHz = get_num(IDC_HZ);
    c.out.driveMode = cur(IDC_DRIVE);
    c.out.spinUs = (int)get_num(IDC_SPIN);
    c.out.prefillSec = get_num(IDC_PREFILL);
    c.out.ksQueue = (int)get_num(IDC_KSQ);
    c.out.rtLeadMs = (int)get_num(IDC_RTLEAD);
    c.out.startSilenceMs = (int)get_num(IDC_SILENCE);
    c.out.asioFirstCh = (int)get_num(IDC_ASIOCH);
    c.out.outPriority = cur(IDC_PRIO);
    c.out.cpuCore = cur(IDC_CORE) - 1;
    c.decodeCore = cur(IDC_DCORE) - 1;
    c.out.timerRes = cur(IDC_TIMER);
    c.procPriority = cur(IDC_PROC);
    c.out.dsdMode = cur(IDC_DSD);
    c.out.dopMax = cur(IDC_DOPMAX);
    c.out.memLock = get_chk(IDC_MEMLOCK);
    c.memPlay = get_chk(IDC_MEMPLAY);
    c.out.ksFallback = get_chk(IDC_KSFB);
    c.dither = get_chk(IDC_DITHER);
    op_config_clamp(c);
}

// 出力を開き直さないと反映できない項目が変わったか (優先度・コア・WaveRT 先行量は再生したまま反映できる)
bool needs_reopen(const PlayerConfig& a, const PlayerConfig& b) {
    const BsSettings& x = a.out; const BsSettings& y = b.out;
    return x.outType != y.outType || x.devWasapi != y.devWasapi || x.devKs != y.devKs || x.devAsio != y.devAsio ||
           x.pacerHz != y.pacerHz || x.prefillSec != y.prefillSec || x.driveMode != y.driveMode || x.ksQueue != y.ksQueue ||
           x.timerRes != y.timerRes || x.memLock != y.memLock || x.dsdMode != y.dsdMode || x.startSilenceMs != y.startSilenceMs ||
           x.ksFallback != y.ksFallback || x.spinUs != y.spinUs || x.asioFirstCh != y.asioFirstCh || x.dopMax != y.dopMax ||
           a.memPlay != b.memPlay || a.dither != b.dither;
}

void apply_now() {
    from_controls();
    bool reopen = needs_reopen(g_app.cfg, g_d->work);
    g_app.cfg = g_d->work;
    app_save_settings();
    g_player.set_config(g_app.cfg, reopen);
    to_controls();   // 範囲外を丸めた結果を見せる
}

// 出力方式とデバイスはそのままに、受け渡しまわりだけを入れ替える
void load_preset(int i) {
    from_controls();
    PlayerConfig& c = g_d->work;
    PlayerConfig def; app_set_defaults(def);
    BsSettings keep = c.out;
    c = def;
    c.out.outType = keep.outType; c.out.devWasapi = keep.devWasapi; c.out.devKs = keep.devKs; c.out.devAsio = keep.devAsio;
    c.out.asioFirstCh = keep.asioFirstCh; c.out.dsdMode = keep.dsdMode; c.out.dopMax = keep.dopMax;
    switch (i) {
    case 1:   // 標準
        break;
    case 2:   // まとめて渡す
        c.out.pacerHz = 1; c.out.driveMode = BS_DRIVE_EVENT; c.out.prefillSec = 10; c.memPlay = 1; c.out.memLock = 1;
        c.out.outPriority = BS_PRIO_CRITICAL; c.out.ksQueue = 2;
        break;
    case 3:   // 細かく渡す
        c.out.pacerHz = 700; c.out.driveMode = BS_DRIVE_TIMER_SPIN; c.out.spinUs = 100; c.out.prefillSec = 2; c.memPlay = 1;
        c.out.outPriority = BS_PRIO_TIMECRITICAL; c.out.timerRes = BS_TIMER_05MS; c.out.ksQueue = 4; c.procPriority = 1;
        break;
    case 4:   // 省電力・安定
        c.out.pacerHz = 5; c.out.driveMode = BS_DRIVE_EVENT; c.out.prefillSec = 5; c.out.outPriority = BS_PRIO_MMCSS;
        c.out.ksQueue = 4; c.memPlay = 0;
        break;
    }
    to_controls();
}

void build() {
    const int L1 = 16, C1 = 150, L2 = 330, C2 = 470, CW = 140, R = 26;
    int y = 8;
    group(L"出力先", 8, y, 624, 20 + R * 2);
    label(L"出力方式", L1, y + 20, 130); combo(IDC_OUT, C1, y + 18, 200);
    mk(L"BUTTON", L"ASIO パネル...", BS_PUSHBUTTON | WS_TABSTOP, 500, y + 17, 120, 24, IDC_VENDOR);
    label(L"デバイス", L1, y + 20 + R, 130); combo(IDC_DEV, C1, y + 18 + R, 470);
    y += 26 + R * 2;

    group(L"DAC への受け渡し", 8, y, 624, 20 + R * 4);
    label(L"受け渡し周期 (Hz)", L1, y + 20, 130); edit(IDC_HZ, C1, y + 18, 70);
    label(L"駆動方式", L2, y + 20, 130); combo(IDC_DRIVE, C2, y + 18, CW);
    label(L"先読みバッファ (秒)", L1, y + 20 + R, 130); edit(IDC_PREFILL, C1, y + 18 + R, 70);
    label(L"スピン時間 (μs)", L2, y + 20 + R, 130); edit(IDC_SPIN, C2, y + 18 + R, 70);
    label(L"KS キュー数", L1, y + 20 + R * 2, 130); edit(IDC_KSQ, C1, y + 18 + R * 2, 70);
    label(L"WaveRT 先行量 (ms)", L2, y + 20 + R * 2, 130); edit(IDC_RTLEAD, C2, y + 18 + R * 2, 70);
    label(L"開始時の無音 (ms)", L1, y + 20 + R * 3, 130); edit(IDC_SILENCE, C1, y + 18 + R * 3, 70);
    label(L"ASIO 先頭チャンネル", L2, y + 20 + R * 3, 130); edit(IDC_ASIOCH, C2, y + 18 + R * 3, 70);
    y += 26 + R * 4;

    group(L"スレッドと OS", 8, y, 624, 20 + R * 3);
    label(L"出力スレッド優先度", L1, y + 20, 130); combo(IDC_PRIO, C1, y + 18, 170);
    label(L"タイマー分解能", L2, y + 20, 130); combo(IDC_TIMER, C2, y + 18, CW);
    label(L"出力スレッドのコア", L1, y + 20 + R, 130); combo(IDC_CORE, C1, y + 18 + R, 100);
    label(L"デコードのコア", L2, y + 20 + R, 130); combo(IDC_DCORE, C2, y + 18 + R, 100);
    label(L"プロセス優先度", L1, y + 20 + R * 2, 130); combo(IDC_PROC, C1, y + 18 + R * 2, 100);
    check(IDC_MEMLOCK, L"バッファを物理メモリに固定する", L2, y + 20 + R * 2, 280);
    y += 26 + R * 3;

    group(L"DSD", 8, y, 624, 20 + R);
    label(L"DSD の送り方", L1, y + 20, 130); combo(IDC_DSD, C1, y + 18, 170);
    label(L"DoP で送る上限", L2, y + 20, 130); combo(IDC_DOPMAX, C2, y + 18, CW);
    y += 28 + R;

    check(IDC_MEMPLAY, L"ファイル全体をメモリに読み込んでから再生する", L1, y, 300);
    check(IDC_KSFB, L"KS で開けないときは WASAPI 排他に切り替える", L2, y, 300);
    y += 22;
    check(IDC_DITHER, L"音量を下げたときに TPDF ディザをかける", L1, y, 300);
    y += 28;

    label(L"プリセットを読み込む", L1, y, 130); combo(IDC_PRESET, C1, y - 2, 240);
    y += 30;
    mk(L"STATIC", L"音量 100% のとき、PCM も DSD もファイルのデータをそのまま DAC へ渡します。各項目の意味は「ヘルプ → マニュアル」にあります。",
       SS_LEFT, L1, y, 610, 34, IDC_NOTE);
    y += 38;
    mk(L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 330, y, 96, 26, IDOK);
    mk(L"BUTTON", L"キャンセル", BS_PUSHBUTTON | WS_TABSTOP, 432, y, 96, 26, IDCANCEL);
    mk(L"BUTTON", L"適用", BS_PUSHBUTTON | WS_TABSTOP, 534, y, 96, 26, IDC_APPLY);

    for (int t : kOutTypes) add(IDC_OUT, bs_out_type_name(t));
    add(IDC_DRIVE, L"イベント"); add(IDC_DRIVE, L"タイマー"); add(IDC_DRIVE, L"タイマー＋スピン");
    add(IDC_PRIO, L"MMCSS 通常"); add(IDC_PRIO, L"MMCSS Critical"); add(IDC_PRIO, L"TIME_CRITICAL");
    add(IDC_TIMER, L"OS 既定"); add(IDC_TIMER, L"1 ms"); add(IDC_TIMER, L"0.5 ms");
    add(IDC_PROC, L"通常"); add(IDC_PROC, L"高");
    add(IDC_DSD, L"自動 (ネイティブ優先)"); add(IDC_DSD, L"ネイティブのみ"); add(IDC_DSD, L"DoP のみ");
    add(IDC_DOPMAX, L"DSD64"); add(IDC_DOPMAX, L"DSD128"); add(IDC_DOPMAX, L"DSD256"); add(IDC_DOPMAX, L"DSD512");
    SYSTEM_INFO si; GetSystemInfo(&si);
    int ncpu = (int)si.dwNumberOfProcessors; if (ncpu > 64) ncpu = 64;
    for (int id : { (int)IDC_CORE, (int)IDC_DCORE }) {
        add(id, L"自動");
        for (int i = 0; i < ncpu; i++) { wchar_t b[16]; swprintf(b, 16, L"コア %d", i); add(id, b); }
    }
    add(IDC_PRESET, L"（選ぶと下の内容に置き換えます）");
    add(IDC_PRESET, L"標準 (10 Hz・イベント)");
    add(IDC_PRESET, L"まとめて渡す (1 Hz・メモリ再生)");
    add(IDC_PRESET, L"細かく渡す (700 Hz・タイマー＋スピン)");
    add(IDC_PRESET, L"控えめ (5 Hz・負荷を抑える)");
    sel(IDC_PRESET, 0);
    to_controls();

    RECT rc = { 0, 0, g_d->S(640), g_d->S(y + 36) };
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
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case IDOK: apply_now(); g_d->done = true; return 0;
        case IDCANCEL: g_d->done = true; return 0;
        case IDC_APPLY: apply_now(); return 0;
        case IDC_OUT: if (HIWORD(w) == CBN_SELCHANGE) { from_controls(); fill_devices(); } return 0;
        case IDC_PRESET:
            if (HIWORD(w) == CBN_SELCHANGE) { int i = cur(IDC_PRESET); if (i > 0) load_preset(i); sel(IDC_PRESET, 0); }
            return 0;
        case IDC_VENDOR:
            // 選んだドライバのパネルを開くため、先に設定を反映する
            apply_now();
            g_player.vendor_panel();
            return 0;
        }
        break;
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
    d.dpi = app_window_dpi(owner);
    d.font = app_make_font(d.dpi, 9, false);
    d.hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT, L"OtonumaPlayerSettings", L"出力と音質の設定",
                             WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, 100, 100, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    build();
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
    EnableWindow(owner, TRUE);
    DestroyWindow(d.hwnd);
    DeleteObject(d.font);
    SetForegroundWindow(owner);
    g_d = nullptr;
}
