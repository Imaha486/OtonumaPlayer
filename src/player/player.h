// player.h - 再生エンジン (デコード → リングバッファ → 出力バックエンド)
#pragma once
#include "../common/bs_common.h"
#include "../backend/backend.h"
#include "../decode/decoder.h"
#include "../engine/ring.h"
#include "../engine/util.h"
#include <atomic>
#include <functional>
#include <deque>
#include <vector>
#include <memory>

// デバイスプリセット: 出力先 1 つぶんの設定 (方式・デバイス・受け渡しまわりの調整) をひとまとめにしたもの。
// 3 つまで持てて、再生を始めるたびに第1から順に試し、最初に開けたもので鳴らす。
struct DevPreset {
    int enabled = 1;        // 第1 は常に有効
    std::wstring name;      // ユーザーが付ける名前
    BsSettings s;
    std::wstring devName;   // 登録したときのデバイスの表示名 (一覧表示用)
    int procPriority = 0;   // 0=通常 1=高
    int decodeCore = -1;    // デコードスレッドを固定するコア (-1 = 自動)
};

struct PlayerConfig {
    DevPreset dev[3];
    int trial = 0;          // 1 のあいだは trialDev だけで鳴らす (設定画面の「この設定で試す」)
    DevPreset trialDev;
    int memPlay = 0;        // ファイル全体をメモリに読み込んでから再生
    int dither = 1;         // 音量を下げたとき・ビット深度を落とすときに TPDF ディザをかける
    int cueGap = 1;         // CUE のプリギャップ (PREGAP の無音など) を再現する
};
void op_config_clamp(PlayerConfig& c);

enum PlayState { OPS_STOPPED = 0, OPS_OPENING = 1, OPS_PLAYING = 2, OPS_PAUSED = 3 };

struct PlayerStatus {
    int state = OPS_STOPPED;
    std::wstring path;
    SrcInfo src;
    uint32_t trackSerial = 0;     // 曲が変わるたびに増える
    double posSec = 0, durSec = 0;
    bool seekable = true;

    // 出力
    bool streamOpen = false;
    BsFormat fmt;
    int outType = 0, outResolved = -1;
    int preset = -1;              // 今鳴らしているデバイスプリセット (0〜2。開いていなければ -1)
    std::wstring deviceName, backendInfo;
    double hzReq = 0, hzEff = 0;
    uint32_t chunkFrames = 0;
    uint64_t ringFill = 0, ringCap = 0;
    double latencyMs = 0;
    uint32_t underruns = 0;
    bool bitPerfect = false;
    std::wstring bitNote;         // ビットパーフェクトでない理由
    bool inMemory = false;
    bool volumeFixed = false;     // DSD のため音量を変えられない

    // 出力スレッドの起床間隔
    uint32_t wakeCount = 0;
    double wakeExpectedUs = 0, wakeMedianUs = 0, wakeP99Us = 0, wakeMaxUs = 0;

    std::wstring lastError;
    uint32_t errorSerial = 0;
    bool ended = false;           // 最後まで再生し終えた (UI が次の曲を決める)
};

class Player : public BsEngineIO {
public:
    Player();
    ~Player();
    bool init(HWND owner);
    void shutdown();

    // 次に再生するファイルを返す関数 (ギャップレス再生用。デコードスレッドから呼ばれる)
    void set_next_provider(std::function<std::wstring(const std::wstring&)> fn) { nextProvider_ = fn; }

    void set_config(const PlayerConfig& c, bool restartIfPlaying);
    PlayerConfig config();

    // いずれも管理スレッドに依頼してすぐ戻る
    void open(const std::wstring& path, bool startPaused = false);
    void toggle_pause();
    void stop();
    void seek_to(double sec);
    void seek_rel(double deltaSec);
    void set_gain(double gain);       // 1.0 = そのまま (ビットパーフェクト)
    void vendor_panel(int preset);
    // 「次に再生する曲」の決まりが変わったとき (再生終了後の処理の変更など) に呼ぶ。先読みをやり直す。
    void refresh_next();
    // 設定画面での試し鳴らし。d を渡すとその設定だけで鳴らし、nullptr で通常 (第1から順に試す) に戻す。
    void set_trial(const DevPreset* d, bool restart);

    void get_status(PlayerStatus& st);   // UI スレッドから定期的に呼ぶ

    // ---- BsEngineIO ----
    size_t pull(uint8_t* dst, size_t frames) override;
    void wake_mark() override { wakeQ_.push(bs_qpc()); }
    void out_thread_begin() override;
    void out_thread_poll() override;
    void out_thread_end() override;
    int rt_lead_ms() override { return rtLeadMs_.load(std::memory_order_relaxed); }
    void request_reopen() override;
    void request_host_reset() override { request_reopen(); }
    void report_error(const wchar_t* msg) override { set_error(msg ? msg : L""); }
    void device_underrun() override { underruns_.fetch_add(1, std::memory_order_relaxed); }

private:
    struct Segment {            // リングの中の「1 曲ぶん」
        uint64_t startOut;      // この曲の先頭が出力される時点の realOut_
        uint64_t baseFrame;     // その時点の曲内位置 (デバイスフレーム)
        std::wstring path;
        SrcInfo info;
        uint32_t serial;
        bool reduced;           // ビット深度を落としている
    };

    static DWORD WINAPI s_manager(void* p) { return ((Player*)p)->manager_loop(); }
    static DWORD WINAPI s_feeder(void* p) { return ((Player*)p)->feeder_loop(); }
    static DWORD WINAPI s_preload(void* p) { return ((Player*)p)->preload_loop(); }
    DWORD preload_loop();
    void request_preload(const std::wstring& cur);
    std::unique_ptr<Decoder> take_or_load(const std::wstring& path, bool* inMem, std::wstring& err);
    DWORD manager_loop();
    DWORD feeder_loop();
    void run_sync(const std::function<void()>& fn);
    void run_async(const std::function<void()>& fn);
    void pump_wait(HANDLE h, DWORD ms);

    // 管理スレッド上
    bool m_attach(const BsSettings& s, std::wstring& err);
    bool m_open_with(const BsSettings& s, std::wstring& err);
    void m_set_convert(bool on);
    void m_detach();
    bool m_open_backend(std::wstring& err);
    bool m_start_stream(uint64_t posFrame, std::wstring& err);
    void m_stop_stream();
    void m_open_file(const std::wstring& path, bool startPaused);
    void m_pause();
    void m_resume();
    void m_stop();
    void m_seek(double sec);
    void m_restart();
    void m_apply_timer_res(int mode);
    void m_cache_backend();
    uint64_t cur_frame();          // 現在の曲内位置 (デバイスフレーム)
    Segment cur_segment(uint64_t* frameOut);

    // デコードスレッド
    size_t feed_block(size_t frames);
    bool feed_next_track();
    void feed_lock() { feedWant_.fetch_add(1); EnterCriticalSection(&feedLock_); feedWant_.fetch_sub(1); }
    void feed_unlock() { LeaveCriticalSection(&feedLock_); }

    void set_error(const std::wstring& e);
    void clear_error();

    HWND owner_ = nullptr;
    std::function<std::wstring(const std::wstring&)> nextProvider_;

    // 設定
    SRWLOCK cfgLock_ = SRWLOCK_INIT;
    PlayerConfig cfg_;
    BsSettings applied_;

    // バックエンド (管理スレッドだけが触る)
    std::unique_ptr<BsBackend> backend_;
    BsFormat fmt_;
    bool streamOpen_ = false;
    std::atomic<int> attachedCand_{-1};   // 今つかんでいるのが何番目のデバイスプリセットか
    bool convertDsd_ = false;    // DSD を PCM に変換して再生中 (feedLock_ で保護)
    std::atomic<int> cShared_{0};
    bool outStarted_ = false;
    int timerResApplied_ = 0;
    int64_t lastReopenQpc_ = 0;

    // 曲 (feedLock_ で保護)
    CRITICAL_SECTION feedLock_;
    std::atomic<int> feedWant_{0};
    std::unique_ptr<Decoder> dec_;
    std::wstring path_;
    SrcInfo src_;
    bool feedActive_ = false;
    bool decEof_ = false;
    uint32_t unitsPerFrame_ = 1;
    uint64_t segWritten_ = 0;     // 今の曲でリングに書いた量
    bool curReduced_ = false;
    std::vector<int32_t> pcmBuf_;
    std::vector<uint8_t> dsdBuf_, devBuf_;
    uint32_t ditherSeed_ = 0x1234567u;
    int ditherOn_ = 1;

    // 曲の並び (segLock_ で保護)
    SRWLOCK segLock_ = SRWLOCK_INIT;
    std::deque<Segment> segs_;
    uint32_t serial_ = 0;

    // 状態
    std::atomic<int> state_{OPS_STOPPED};
    uint64_t pausedFrame_ = 0;
    std::atomic<bool> ended_{false};
    SRWLOCK seekLock_ = SRWLOCK_INIT;
    bool seekQueued_ = false;
    double seekTarget_ = 0;

    // リング・リアルタイム側
    BsRing ring_;
    uint8_t silenceFrame_[64] = {0};
    uint32_t frameBytes_ = 8, sampleBytes_ = 4;
    int dopMarkerByte_ = -1;
    uint8_t dopMarker_ = 0x05;
    std::atomic<bool> playing_{false};
    std::atomic<bool> flushReq_{false};
    std::atomic<bool> tail_{false};
    std::atomic<int64_t> tailRemain_{0};
    std::atomic<int64_t> silenceRemain_{0};
    std::atomic<uint64_t> realOut_{0};
    std::atomic<bool> feedEof_{false};
    std::atomic<uint64_t> padAfterEof_{0};
    std::atomic<uint32_t> underruns_{0};
    std::atomic<double> gain_{1.0};
    double gainApplied_ = 1.0;
    uint32_t volSeed_ = 0x9E3779B9u;
    bool refillDone_ = false;       // シーク直後、最初のデータが届くまではアンダーランに数えない
    bool segWrittenSeen() const { return refillDone_; }
    std::atomic<int> rtLeadMs_{20};
    std::atomic<int> prio_{BS_PRIO_CRITICAL}, core_{-1};
    std::atomic<uint32_t> tuneGen_{0};
    BsThreadTuning tuning_;
    uint32_t tuneSeen_ = 0;
    SpscQueue<int64_t, 16384> wakeQ_;
    std::deque<double> wakeDev_;      // UI スレッド側で集計
    int64_t wakeLast_ = 0;
    std::atomic<uint32_t> wakeReset_{0};
    uint32_t wakeResetSeen_ = 0;

    // スレッド
    HANDLE hManager_ = nullptr, hFeeder_ = nullptr, hPreload_ = nullptr;
    // 次の曲の先読み (曲の変わり目でファイルを開く時間をなくす)
    HANDLE evPreload_ = nullptr;
    SRWLOCK preLock_ = SRWLOCK_INIT;
    std::wstring preWant_, prePath_;
    std::unique_ptr<Decoder> preDec_;
    bool preInMem_ = false;
    DWORD managerTid_ = 0;
    HANDLE evQuit_ = nullptr, evTask_ = nullptr, evConsumed_ = nullptr, evFeedWake_ = nullptr;
    HANDLE evFlushed_ = nullptr, evTailDone_ = nullptr;
    CRITICAL_SECTION taskLock_;
    struct Task { std::function<void()> fn; HANDLE done; };
    std::deque<Task> tasks_;
    std::atomic<int> decodeCore_{-1};
    int decodeCoreApplied_ = -2;

    // 表示用のキャッシュ (infoLock_ で保護)
    SRWLOCK infoLock_ = SRWLOCK_INIT;
    std::wstring cDevName_, cInfo_, lastError_;
    uint32_t errorSerial_ = 0;
    std::atomic<uint32_t> cLat_{0}, cChunk_{0};
    std::atomic<uint64_t> cHzMilli_{0};
    std::atomic<int> cResolved_{-1};
    bool cInMemory_ = false;
};
