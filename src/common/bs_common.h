// bs_common.h - 出力まわりの共通定義 (OtonumaASIO の出力部と共通の作り)
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "lang.h"
#include <windows.h>
#include <stdint.h>
#include <string>

#define OP_APP_NAME_W     L"OtonumaPlayer"
#define OP_VERSION_STR_W  L"1.3.0"

// ---- 出力方式 ----
enum BsOutType {
    BS_OUT_ASIO = 0,      // ASIO
    BS_OUT_WASAPI = 1,    // WASAPI 排他
    BS_OUT_KS_AUTO = 2,   // KS (パケット/WaveRT 自動選択)
    BS_OUT_KS_PACKET = 3, // KS パケット方式に固定
    BS_OUT_KS_RT = 4,     // KS WaveRT 方式に固定
    BS_OUT_NET = 5,       // (未使用)
    BS_OUT_NULL = 6,      // 試験用 (音は出さない)
    BS_OUT_WASAPI_SHARED = 7, // WASAPI 共有 (Windows のミキサー経由。Bluetooth など排他で開けない機器用)
    BS_OUT_COUNT
};

enum BsDriveMode { BS_DRIVE_EVENT = 0, BS_DRIVE_TIMER = 1, BS_DRIVE_TIMER_SPIN = 2 };
enum BsPriority  { BS_PRIO_MMCSS = 0, BS_PRIO_CRITICAL = 1, BS_PRIO_TIMECRITICAL = 2 };
enum BsTimerRes  { BS_TIMER_OS = 0, BS_TIMER_1MS = 1, BS_TIMER_05MS = 2 };
enum BsDsdMode   { BS_DSD_AUTO = 0, BS_DSD_NATIVE = 1, BS_DSD_DOP = 2 };

// 出力の設定 (バックエンドが参照する部分)
struct BsSettings {
    int    outType        = BS_OUT_WASAPI;
    std::wstring devWasapi;               // エンドポイント ID (空 = 既定のデバイス)
    std::wstring devShared;               // WASAPI 共有のエンドポイント ID (空 = 既定のデバイス)
    std::wstring devKs;                   // デバイスインターフェースのパス
    std::wstring devAsio;                 // ASIO ドライバ名
    double pacerHz        = 10.0;         // 受け渡し周期
    double prefillSec     = 2.0;          // 先読み量
    int    driveMode      = BS_DRIVE_EVENT;
    int    ksQueue        = 4;
    int    rtLeadMs       = 20;
    int    outPriority    = BS_PRIO_CRITICAL;
    int    cpuCore        = -1;           // -1 = 自動
    int    timerRes       = BS_TIMER_OS;
    int    memLock        = 1;
    int    dsdMode        = BS_DSD_AUTO;
    int    startSilenceMs = 300;
    int    ksFallback     = 1;            // KS が開けないとき WASAPI 排他へ自動切替
    int    spinUs         = 50;           // タイマー＋スピンの最後のスピン時間
    int    asioFirstCh    = 0;            // ASIO で使う先頭出力チャンネル
    int    dopMax         = 2;            // DoP で送る DSD の上限 0=DSD64 1=DSD128 2=DSD256 3=DSD512
};

// DoP で送れる DSD レートの上限 (Hz)
inline double bs_dop_max_rate(int dopMax) {
    return 2822400.0 * (double)(1 << (dopMax < 0 ? 0 : (dopMax > 3 ? 3 : dopMax)));
}

inline const wchar_t* bs_out_type_name(int t) {
    switch (t) {
    case BS_OUT_ASIO: return L"ASIO";
    case BS_OUT_WASAPI: return TR(L"WASAPI 排他");
    case BS_OUT_WASAPI_SHARED: return TR(L"WASAPI 共有（ミキサー経由）");
    case BS_OUT_KS_AUTO: return TR(L"KS（自動選択）");
    case BS_OUT_KS_PACKET: return TR(L"KS パケット");
    case BS_OUT_KS_RT: return L"KS WaveRT";
    case BS_OUT_NULL: return TR(L"出力なし（試験用）");
    }
    return L"?";
}
