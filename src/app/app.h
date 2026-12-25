// app.h - 画面まわりの共有定義
#pragma once
#include "../player/player.h"
#include <string>

struct AppState {
    PlayerConfig cfg;
    int volume = 100;        // 0〜100 (100 = そのまま)
    bool mute = false;
    int endMode = 0;         // 再生終了後の処理: 0=次の曲へ・最後で停止 1=次の曲へ・最後から先頭へループ 2=今の曲をループ 3=停止
    bool topMost = false;
    bool detail = true;      // 詳細情報を表示
    int lang = 0;            // 0 = 日本語, 1 = English
    int winX = CW_USEDEFAULT, winY = CW_USEDEFAULT, winW = 0, winH = 0;
};

extern AppState g_app;
extern Player g_player;

std::wstring app_exe_dir();
std::wstring app_ini_path();
void app_load_settings();
void app_save_settings();
void app_set_defaults(PlayerConfig& c);

// 設定ダイアログ。OK/適用で g_app.cfg を更新して保存し、再生エンジンへ反映する。
void app_show_settings(HWND owner);

// DPI に合わせた UI フォント
HFONT app_make_font(UINT dpi, int pt, bool bold, const wchar_t* face = nullptr);
UINT app_window_dpi(HWND h);
