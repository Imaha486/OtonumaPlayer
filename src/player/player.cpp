// player.cpp - 再生エンジン
//
// スレッド構成:
//   管理スレッド   … バックエンド (デバイス) の開閉・再生/一時停止/シークなどの操作を順番に実行する
//   デコードスレッド … ファイルを読んでデバイス形式に変換し、リングバッファに書く
//   出力スレッド   … バックエンドが持つ。pull() でリングから取り出して DAC へ渡す
//
// 音量が 100% のとき、PCM はファイルのデータをそのまま (ビットパーフェクトで) 渡す。
// DSD は常にそのまま渡す (音量は変えられない)。
#include "../common/lang.h"
#include "player.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <objbase.h>
#include <mmsystem.h>

typedef LONG (NTAPI *PFN_NtSetTimerResolution)(ULONG, BOOLEAN, PULONG);

template <class T> static T clampv(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void settings_clamp(BsSettings& s) {
    if (s.outType != BS_OUT_ASIO && s.outType != BS_OUT_WASAPI && s.outType != BS_OUT_KS_AUTO &&
        s.outType != BS_OUT_KS_PACKET && s.outType != BS_OUT_KS_RT && s.outType != BS_OUT_NULL &&
        s.outType != BS_OUT_WASAPI_SHARED) s.outType = BS_OUT_WASAPI;
    if (!(s.pacerHz >= 1.0)) s.pacerHz = 1.0;
    if (s.pacerHz > 1000.0) s.pacerHz = 1000.0;
    if (!(s.prefillSec >= 0.1)) s.prefillSec = 0.1;
    if (s.prefillSec > 30.0) s.prefillSec = 30.0;
    s.driveMode = clampv(s.driveMode, 0, 2);
    s.ksQueue = clampv(s.ksQueue, 2, 16);
    s.rtLeadMs = clampv(s.rtLeadMs, 1, 500);
    s.outPriority = clampv(s.outPriority, 0, 2);
    s.cpuCore = clampv(s.cpuCore, -1, 63);
    s.timerRes = clampv(s.timerRes, 0, 2);
    s.memLock = s.memLock ? 1 : 0;
    s.dsdMode = clampv(s.dsdMode, 0, 2);
    s.dopMax = clampv(s.dopMax, 0, 3);
    s.startSilenceMs = clampv(s.startSilenceMs, 0, 2000);
    s.ksFallback = s.ksFallback ? 1 : 0;
    s.spinUs = clampv(s.spinUs, 0, 2000);
    s.asioFirstCh = clampv(s.asioFirstCh, 0, 254);
}

void op_config_clamp(PlayerConfig& c) {
    for (int i = 0; i < 3; i++) {
        DevPreset& d = c.dev[i];
        settings_clamp(d.s);
        d.enabled = (i == 0 || d.enabled) ? 1 : 0;
        d.procPriority = clampv(d.procPriority, 0, 1);
        d.decodeCore = clampv(d.decodeCore, -1, 63);
        if (d.name.size() > 40) d.name.resize(40);
    }
    c.memPlay = c.memPlay ? 1 : 0;
    c.dither = c.dither ? 1 : 0;
    c.cueGap = c.cueGap ? 1 : 0;
}

static std::wstring* device_field(BsSettings& s, int type) {
    switch (type) {
    case BS_OUT_ASIO: return &s.devAsio;
    case BS_OUT_WASAPI: return &s.devWasapi;
    case BS_OUT_WASAPI_SHARED: return &s.devShared;
    case BS_OUT_KS_AUTO: case BS_OUT_KS_PACKET: case BS_OUT_KS_RT: return &s.devKs;
    }
    return nullptr;
}
static std::wstring settings_device(const BsSettings& s) {
    BsSettings t = s;
    std::wstring* f = device_field(t, s.outType);
    return f ? *f : std::wstring();
}
// i 番目 (0 = 第1) のデバイスプリセットの設定。使わない設定になっていれば false。
// 番号 3 は設定画面の「この設定で試す」用で、試している間はそれだけを使う。
static const DevPreset& cfg_dev(const PlayerConfig& c, int i) { return i == 3 ? c.trialDev : c.dev[clampv(i, 0, 2)]; }
static bool candidate_settings(const PlayerConfig& c, int i, BsSettings& out) {
    if (c.trial ? i != 3 : (i == 3 || (i > 0 && !c.dev[i].enabled))) return false;
    out = cfg_dev(c, i).s;
    return true;
}

static inline uint32_t xorshift(uint32_t& s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
// 三角分布 (TPDF) の乱数。±1 の範囲。
static inline double tpdf(uint32_t& s) {
    double a = (double)(xorshift(s) >> 8) * (1.0 / 16777216.0);
    double b = (double)(xorshift(s) >> 8) * (1.0 / 16777216.0);
    return a - b;
}
// 32bit 上位詰めの値 x を validBits に丸める
static inline int32_t quantize(double x, int validBits, bool dither, uint32_t& seed) {
    const double lsb = (double)(1u << (32 - validBits > 31 ? 31 : 32 - validBits));
    double q = x / lsb;
    if (dither) q += tpdf(seed);
    q = std::floor(q + 0.5) * lsb;
    const double hi = 2147483648.0 - lsb, lo = -2147483648.0;
    if (q > hi) q = hi;
    if (q < lo) q = lo;
    return (int32_t)(int64_t)q;
}

// ======================= 生成・終了 =======================

Player::Player() {
    InitializeCriticalSection(&feedLock_);
    InitializeCriticalSection(&taskLock_);
}

Player::~Player() {
    shutdown();
    DeleteCriticalSection(&feedLock_);
    DeleteCriticalSection(&taskLock_);
}

bool Player::init(HWND owner) {
    owner_ = owner;
    evQuit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    evTask_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    evConsumed_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    evFeedWake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    evFlushed_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    evTailDone_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    hManager_ = CreateThread(nullptr, 0, s_manager, this, 0, &managerTid_);
    evPreload_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    hFeeder_ = CreateThread(nullptr, 0, s_feeder, this, 0, nullptr);
    hPreload_ = CreateThread(nullptr, 0, s_preload, this, 0, nullptr);
    return hManager_ && hFeeder_;
}

void Player::shutdown() {
    if (!hManager_) return;
    run_sync([this] { m_stop(); });
    SetEvent(evQuit_);
    WaitForSingleObject(hManager_, 5000);
    WaitForSingleObject(hFeeder_, 5000);
    CloseHandle(hManager_); hManager_ = nullptr;
    CloseHandle(hFeeder_); hFeeder_ = nullptr;
    if (hPreload_) { WaitForSingleObject(hPreload_, 10000); CloseHandle(hPreload_); hPreload_ = nullptr; }
    preDec_.reset();
    if (evPreload_) { CloseHandle(evPreload_); evPreload_ = nullptr; }
    m_apply_timer_res(BS_TIMER_OS);
    ring_.free_mem();
    for (HANDLE* h : { &evQuit_, &evTask_, &evConsumed_, &evFeedWake_, &evFlushed_, &evTailDone_ }) { CloseHandle(*h); *h = nullptr; }
}

// ======================= 管理スレッド =======================

DWORD Player::manager_loop() {
    bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    for (;;) {
        HANDLE hs[2] = { evQuit_, evTask_ };
        DWORD r = MsgWaitForMultipleObjects(2, hs, FALSE, INFINITE, QS_ALLINPUT);
        // ASIO ドライバの隠しウインドウ用にメッセージを回す
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        for (;;) {
            EnterCriticalSection(&taskLock_);
            if (tasks_.empty()) { LeaveCriticalSection(&taskLock_); break; }
            Task t = tasks_.front(); tasks_.pop_front();
            LeaveCriticalSection(&taskLock_);
            t.fn();
            if (t.done) SetEvent(t.done);
        }
        if (r == WAIT_OBJECT_0) break;
    }
    m_detach();
    if (com) CoUninitialize();
    return 0;
}

void Player::run_sync(const std::function<void()>& fn) {
    if (!hManager_ || GetCurrentThreadId() == managerTid_) { fn(); return; }
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    EnterCriticalSection(&taskLock_);
    tasks_.push_back(Task{ fn, done });
    LeaveCriticalSection(&taskLock_);
    SetEvent(evTask_);
    for (;;) {
        DWORD r = MsgWaitForMultipleObjects(1, &done, FALSE, INFINITE, QS_SENDMESSAGE);
        if (r == WAIT_OBJECT_0) break;
        MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE | PM_QS_SENDMESSAGE)) {}
    }
    CloseHandle(done);
}

void Player::run_async(const std::function<void()>& fn) {
    EnterCriticalSection(&taskLock_);
    tasks_.push_back(Task{ fn, nullptr });
    LeaveCriticalSection(&taskLock_);
    SetEvent(evTask_);
}

// h がシグナルされるか ms 経つまで、メッセージを回しながら待つ (管理スレッド用)
void Player::pump_wait(HANDLE h, DWORD ms) {
    DWORD t0 = GetTickCount();
    for (;;) {
        DWORD el = GetTickCount() - t0;
        if (el >= ms) return;
        DWORD r = MsgWaitForMultipleObjects(h ? 1 : 0, h ? &h : nullptr, FALSE, ms - el, QS_ALLINPUT);
        if (h && r == WAIT_OBJECT_0) return;
        if (r == WAIT_TIMEOUT) return;
        MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
}

void Player::set_error(const std::wstring& e) {
    AcquireSRWLockExclusive(&infoLock_);
    lastError_ = e; errorSerial_++;
    ReleaseSRWLockExclusive(&infoLock_);
}
void Player::clear_error() {
    AcquireSRWLockExclusive(&infoLock_);
    lastError_.clear();
    ReleaseSRWLockExclusive(&infoLock_);
}

void Player::m_cache_backend() {
    BsBackend* b = backend_.get();
    cLat_ = b && streamOpen_ ? b->latency_frames() : 0;
    cChunk_ = b && streamOpen_ ? b->chunk_frames() : 0;
    cHzMilli_ = b && streamOpen_ ? (uint64_t)(b->effective_hz() * 1000.0 + 0.5) : 0;
    cResolved_ = b ? b->resolved_type() : -1;
    AcquireSRWLockExclusive(&infoLock_);
    cDevName_ = b ? b->device_name() : std::wstring();
    cInfo_ = b && streamOpen_ ? b->info() : std::wstring();
    ReleaseSRWLockExclusive(&infoLock_);
}

void Player::m_apply_timer_res(int mode) {
    if (mode == timerResApplied_) return;
    static PFN_NtSetTimerResolution pSet = nullptr;
    if (!pSet) pSet = (PFN_NtSetTimerResolution)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetTimerResolution");
    ULONG cur = 0;
    if (timerResApplied_ == BS_TIMER_1MS) timeEndPeriod(1);
    if (timerResApplied_ == BS_TIMER_05MS && pSet) pSet(5000, FALSE, &cur);
    if (mode == BS_TIMER_1MS) timeBeginPeriod(1);
    if (mode == BS_TIMER_05MS && pSet) pSet(5000, TRUE, &cur);
    timerResApplied_ = mode;
}

// KS で開けなかったときの切り替え先 (WASAPI 排他) を決める。切り替えてよいのは「同じ機器」だけ。
// 既定の出力デバイスへ勝手に流すと、機器がつながっていないときに別の機器 (内蔵スピーカーなど) を排他でつかんでしまい、
// 次のデバイスプリセットへ進めなくなる。
//   ksName: つかめていた KS デバイスの表示名 (つかめなかったときは空)
static bool ks_fallback_target(const BsSettings& s, const std::wstring& ksName, std::wstring& idOut) {
    if (!s.devWasapi.empty()) { idOut = s.devWasapi; return true; }   // 設定で切り替え先が決められている
    if (ksName.empty()) {
        // KS デバイスそのものが見つからない。機器を名指ししているなら「つながっていない」ので切り替えない。
        // 名指ししていない (最初に見つかった KS 出力) ときだけ、既定の出力デバイスを使う。
        if (!s.devKs.empty()) return false;
        idOut.clear();
        return true;
    }
    std::wstring key = ksName;
    size_t rt = key.find(L" [WaveRT]");
    if (rt != std::wstring::npos) key.resize(rt);
    if (!key.empty()) CharLowerBuffW(&key[0], (DWORD)key.size());
    std::vector<BsDeviceInfo> list;
    bs_enum_wasapi(list);
    for (auto& d : list) {
        if (d.id.empty() || key.empty()) continue;
        std::wstring n = d.name;
        if (!n.empty()) CharLowerBuffW(&n[0], (DWORD)n.size());
        if (n.find(key) != std::wstring::npos) { idOut = d.id; return true; }   // 例: 「スピーカー (SMSL USB AUDIO)」に「SMSL USB AUDIO」が含まれる
    }
    if (s.devKs.empty()) { idOut.clear(); return true; }
    return false;
}

bool Player::m_attach(const BsSettings& s, std::wstring& err) {
    m_detach();
    backend_.reset(bs_create_backend(s.outType));
    if (!backend_) { err = TR(L"出力方式を作れません"); return false; }
    if (backend_->attach(settings_device(s), owner_, err)) { m_cache_backend(); return true; }
    bool isKs = s.outType == BS_OUT_KS_AUTO || s.outType == BS_OUT_KS_PACKET || s.outType == BS_OUT_KS_RT;
    std::wstring fbId;
    if (isKs && s.ksFallback && ks_fallback_target(s, std::wstring(), fbId)) {
        std::wstring e2;
        backend_.reset(bs_new_wasapi());
        if (backend_->attach(fbId, owner_, e2)) {
            set_error(TR(L"KS のデバイスを開けないため WASAPI 排他に切り替えました: ") + err);
            err.clear();
            m_cache_backend();
            return true;
        }
    }
    backend_.reset();
    m_cache_backend();
    return false;
}

void Player::m_detach() {
    if (backend_) { backend_->stop(); backend_->close(); backend_->detach(); backend_.reset(); }
    streamOpen_ = false; outStarted_ = false; attachedCand_ = -1;
    m_cache_backend();
}

// DSD を PCM に変換して読むかどうかを切り替える (DSD をそのまま送れない出力先のとき on)
void Player::m_set_convert(bool on) {
    feed_lock();
    if (dec_) {
        if (on && dec_->info().dsd) dec_ = op_dsd_to_pcm(std::move(dec_));
        else if (!on && dec_->info().converted) dec_ = op_dsd_unwrap(std::move(dec_));
        if (dec_) src_ = dec_->info();
    }
    convertDsd_ = on;
    feed_unlock();
}

bool Player::m_open_with(const BsSettings& s, std::wstring& err) {
    applied_ = s;
    if (!backend_ && !m_attach(s, err)) return false;
    BsOpenRequest rq;
    rq.hostRate = src_.rate; rq.dsd = src_.dsd; rq.dsdMode = s.dsdMode; rq.channels = 2; rq.s = &applied_;
    if (backend_->open(rq, this, fmt_, err)) return true;

    int t = backend_->type();
    bool isKs = t == BS_OUT_KS_AUTO || t == BS_OUT_KS_PACKET || t == BS_OUT_KS_RT;
    std::wstring fbId;
    if (isKs && s.ksFallback && ks_fallback_target(s, backend_->device_name(), fbId)) {
        std::wstring e2, ksErr = err;
        backend_->detach();
        backend_.reset(bs_new_wasapi());
        if (backend_->attach(fbId, owner_, e2) && backend_->open(rq, this, fmt_, e2)) {
            set_error(TR(L"KS で開けないため WASAPI 排他に切り替えました: ") + ksErr);
            err.clear();
            return true;
        }
        err = ksErr + L" / WASAPI: " + e2;
        backend_.reset();
    }
    return false;
}

// 出力先を、設定の候補の上から順に試して、最初に開けたものを使う。
// (USB-DAC がつながっていればそれ、なければ Bluetooth ヘッドセット、のような使い分け用)
bool Player::m_open_backend(std::wstring& err) {
    PlayerConfig cfg;
    AcquireSRWLockShared(&cfgLock_); cfg = cfg_; ReleaseSRWLockShared(&cfgLock_);
    const bool wasConvert = convertDsd_;
    std::wstring errs;
    int tried = 0;
    for (int i = 0; i < 4; i++) {
        BsSettings s;
        if (!candidate_settings(cfg, i, s)) continue;
        if (backend_ && attachedCand_ != i) m_detach();   // 下位の候補をつかんだままなら手放して、上から試し直す
        m_set_convert(s.outType == BS_OUT_WASAPI_SHARED);
        std::wstring e;
        if (m_open_with(s, e)) { attachedCand_ = i; cShared_ = backend_->type() == BS_OUT_WASAPI_SHARED ? 1 : 0; return true; }
        m_detach();
        if (tried++) errs += L"\n";
        wchar_t b[24]; swprintf(b, 24, TR(L"第%d "), i + 1);
        if (i == 3) errs += e;
        else errs += std::wstring(b) + (cfg.dev[i].name.empty() ? std::wstring(bs_out_type_name(s.outType)) : cfg.dev[i].name) + L": " + e;
    }
    m_set_convert(wasConvert);
    err = errs;
    return false;
}

// posUnit: 曲内の開始位置 (PCM フレーム / DSD バイト)
bool Player::m_start_stream(uint64_t posUnit, std::wstring& err) {
    if (streamOpen_) m_stop_stream();
    if (!dec_) { err = TR(L"ファイルが開かれていません"); return false; }
    PlayerConfig cfg;
    AcquireSRWLockShared(&cfgLock_); cfg = cfg_; ReleaseSRWLockShared(&cfgLock_);

    // 出力先によって DSD を PCM に変換するかどうかが変わり、位置の単位も変わるので、秒に直してから引き継ぐ
    const double upsIn = src_.units_per_sec();
    const double posSec = upsIn > 0 ? (double)posUnit / upsIn : 0;
    if (!m_open_backend(err)) { m_cache_backend(); return false; }
    posUnit = std::min((uint64_t)(posSec * src_.units_per_sec() + 0.5), src_.total);
    {   // 開けたデバイスプリセットの調整値を反映する
        const DevPreset& dp = cfg_dev(cfg, attachedCand_.load());
        prio_ = applied_.outPriority; core_ = applied_.cpuCore; rtLeadMs_ = applied_.rtLeadMs;
        decodeCore_ = dp.decodeCore;
        tuneGen_.fetch_add(1);
        SetPriorityClass(GetCurrentProcess(), dp.procPriority ? HIGH_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
    }

    frameBytes_ = fmt_.frame_bytes();
    sampleBytes_ = (uint32_t)(fmt_.containerBits / 8);
    uint32_t upf = fmt_.kind == BS_KIND_DOP ? 2 : 1;
    if (frameBytes_ == 0 || frameBytes_ > sizeof silenceFrame_ || fmt_.channels != 2 || fmt_.deviceRate <= 0) {
        err = TR(L"出力の形式が不正です"); backend_->close(); m_cache_backend(); return false;
    }
    dopMarkerByte_ = fmt_.kind == BS_KIND_DOP ? (int)sampleBytes_ - 1 : -1;
    memset(silenceFrame_, 0, sizeof silenceFrame_);
    if (fmt_.kind == BS_KIND_DSD_NATIVE) memset(silenceFrame_, 0x69, frameBytes_);
    if (fmt_.kind == BS_KIND_DOP) {
        for (int c = 0; c < fmt_.channels; c++) {
            uint8_t* p = silenceFrame_ + c * sampleBytes_;
            p[sampleBytes_ - 2] = 0x69; p[sampleBytes_ - 3] = 0x69;   // 下位 16bit (マーカーは pull で付ける)
        }
    }

    uint32_t chunk = backend_->chunk_frames();
    uint64_t pre = (uint64_t)(applied_.prefillSec * fmt_.deviceRate);
    uint64_t cap = std::max<uint64_t>(std::max<uint64_t>(pre, (uint64_t)chunk * 3), 4096) + chunk + 64;
    bool locked = false;
    if (!ring_.alloc(cap, frameBytes_, applied_.memLock != 0, &locked)) {
        err = TR(L"バッファ用のメモリを確保できません"); backend_->close(); m_cache_backend(); return false;
    }

    // 曲の位置合わせ
    feed_lock();
    unitsPerFrame_ = upf;
    uint64_t frame = posUnit / upf;
    if (!dec_->seek(frame * upf)) { dec_->seek(0); frame = 0; }
    decEof_ = false; segWritten_ = 0;
    curReduced_ = !src_.dsd && src_.bits > fmt_.validBits;
    ditherOn_ = cfg.dither;
    feedActive_ = true;
    AcquireSRWLockExclusive(&segLock_);
    Segment sg{ 0, frame, path_, src_, serial_, curReduced_ };
    segs_.clear(); segs_.push_back(sg);
    ReleaseSRWLockExclusive(&segLock_);
    realOut_ = 0; padAfterEof_ = 0; feedEof_ = false; ended_ = false;
    feed_unlock();

    flushReq_ = false; tail_ = false; refillDone_ = false;
    silenceRemain_ = (int64_t)(applied_.startSilenceMs * fmt_.deviceRate / 1000.0);
    dopMarker_ = 0x05;
    gainApplied_ = gain_.load();
    m_apply_timer_res(applied_.timerRes);
    wakeReset_.fetch_add(1);
    streamOpen_ = true;
    SetEvent(evFeedWake_);

    // ある程度たまってから出力を始める (先読み全部は待たない。デコードは再生よりずっと速い)
    uint64_t need = std::min<uint64_t>(cap - chunk - 64, std::max<uint64_t>((uint64_t)chunk * 2, (uint64_t)(fmt_.deviceRate * 0.2)));
    DWORD t0 = GetTickCount();
    while (ring_.fill() < need && !feedEof_.load() && GetTickCount() - t0 < 3000) pump_wait(nullptr, 2);

    playing_ = true;
    std::wstring e;
    if (!backend_->start(e)) {
        playing_ = false;
        feed_lock(); feedActive_ = false; feed_unlock();
        backend_->close();
        streamOpen_ = false;
        m_cache_backend();
        err = TR(L"出力を開始できません: ") + e;
        return false;
    }
    outStarted_ = true;
    m_cache_backend();
    std::wstring curPath;
    feed_lock(); curPath = path_; feed_unlock();
    request_preload(curPath);
    return true;
}

void Player::m_stop_stream() {
    if (!streamOpen_) return;
    feed_lock(); feedActive_ = false; feed_unlock();
    if (backend_) {
        if (fmt_.kind != BS_KIND_PCM && outStarted_) {
            // DSD は無音パターンを少し流してから止める (ポップ防止)
            ResetEvent(evTailDone_);
            tailRemain_ = (int64_t)(fmt_.deviceRate * 0.06);
            flushReq_ = true;
            tail_ = true;
            pump_wait(evTailDone_, 300);
        }
        backend_->stop();
        backend_->close();
    }
    outStarted_ = false; tail_ = false; playing_ = false; flushReq_ = false;
    streamOpen_ = false;
    m_cache_backend();
}

Player::Segment Player::cur_segment(uint64_t* frameOut) {
    uint64_t out = realOut_.load(std::memory_order_acquire);
    uint64_t played = out + padAfterEof_.load(std::memory_order_relaxed);
    uint64_t lat = cLat_.load();
    played = played > lat ? played - lat : 0;
    if (played > out) played = out;
    AcquireSRWLockExclusive(&segLock_);
    while (segs_.size() > 1 && segs_[1].startOut <= played) segs_.pop_front();
    Segment sg;
    if (!segs_.empty()) sg = segs_.front();
    else { sg.startOut = 0; sg.baseFrame = 0; sg.serial = 0; sg.reduced = false; }
    ReleaseSRWLockExclusive(&segLock_);
    if (frameOut) *frameOut = sg.baseFrame + (played > sg.startOut ? played - sg.startOut : 0);
    return sg;
}

static std::unique_ptr<Decoder> load_decoder(const std::wstring& path, const PlayerConfig& cfg, bool* inMem, std::wstring& err) {
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms; ms.ullAvailPhys = 0;
    GlobalMemoryStatusEx(&ms);
    uint64_t limit = std::min<uint64_t>(ms.ullAvailPhys / 2, 8ull << 30);
    return op_open_path(path, cfg.memPlay != 0, cfg.dev[0].s.memLock != 0, limit, cfg.cueGap != 0, inMem, err);
}

// ---- 次の曲の先読み ----
// 曲が始まった時点で、その次の曲を別スレッドで開いておく。曲の変わり目ではそれを受け取るだけなので、
// ファイルを開く時間 (メモリ再生なら丸ごと読み込む時間) が再生の切れ目にならない。
void Player::request_preload(const std::wstring& cur) {
    std::wstring next = nextProvider_ ? nextProvider_(cur) : std::wstring();
    AcquireSRWLockExclusive(&preLock_);
    preWant_ = next;
    ReleaseSRWLockExclusive(&preLock_);
    SetEvent(evPreload_);
}

DWORD Player::preload_loop() {
    for (;;) {
        HANDLE hs[2] = { evQuit_, evPreload_ };
        if (WaitForMultipleObjects(2, hs, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
        std::wstring want;
        std::unique_ptr<Decoder> old;
        AcquireSRWLockExclusive(&preLock_);
        want = preWant_;
        bool have = preDec_ && prePath_ == want;
        if (!have) { old = std::move(preDec_); prePath_.clear(); }
        ReleaseSRWLockExclusive(&preLock_);
        old.reset();
        if (have || want.empty()) continue;
        PlayerConfig cfg;
        AcquireSRWLockShared(&cfgLock_); cfg = cfg_; ReleaseSRWLockShared(&cfgLock_);
        std::wstring err; bool inMem = false;
        auto d = load_decoder(want, cfg, &inMem, err);
        AcquireSRWLockExclusive(&preLock_);
        if (d && preWant_ == want) { preDec_ = std::move(d); prePath_ = want; preInMem_ = inMem; }
        ReleaseSRWLockExclusive(&preLock_);
    }
    return 0;
}

// 先読み済みならそれを受け取り、なければその場で開く
std::unique_ptr<Decoder> Player::take_or_load(const std::wstring& path, bool* inMem, std::wstring& err) {
    std::unique_ptr<Decoder> d;
    AcquireSRWLockExclusive(&preLock_);
    if (preDec_ && prePath_ == path) { d = std::move(preDec_); prePath_.clear(); if (inMem) *inMem = preInMem_; }
    ReleaseSRWLockExclusive(&preLock_);
    if (d) { d->seek(0); return d; }
    PlayerConfig cfg;
    AcquireSRWLockShared(&cfgLock_); cfg = cfg_; ReleaseSRWLockShared(&cfgLock_);
    return load_decoder(path, cfg, inMem, err);
}

void Player::m_open_file(const std::wstring& path, bool startPaused) {
    m_stop_stream();
    state_ = OPS_OPENING;
    clear_error();
    std::wstring err; bool inMem = false;
    auto d = take_or_load(path, &inMem, err);
    d = op_dsd_unwrap(std::move(d));
    feed_lock();
    convertDsd_ = false;
    dec_ = std::move(d);
    path_ = path;
    src_ = dec_ ? dec_->info() : SrcInfo();
    feedActive_ = false; decEof_ = false;
    serial_++;
    AcquireSRWLockExclusive(&segLock_);
    segs_.clear();
    segs_.push_back(Segment{ 0, 0, path_, src_, serial_, false });
    ReleaseSRWLockExclusive(&segLock_);
    realOut_ = 0; padAfterEof_ = 0; ended_ = false;
    feed_unlock();
    AcquireSRWLockExclusive(&infoLock_); cInMemory_ = inMem; ReleaseSRWLockExclusive(&infoLock_);
    underruns_ = 0;
    pausedFrame_ = 0;
    if (!dec_) { set_error(err); state_ = OPS_STOPPED; return; }
    if (startPaused) { state_ = OPS_PAUSED; return; }
    if (m_start_stream(0, err)) state_ = OPS_PLAYING;
    else { set_error(err); state_ = OPS_STOPPED; }
}

// 今鳴っている曲の位置 (単位: PCM フレーム / DSD バイト)。
// デコードが次の曲へ進んでいたら、鳴っているほうの曲を開き直す。
uint64_t Player::cur_frame() {
    if (!streamOpen_) return pausedFrame_;
    uint64_t f = 0;
    Segment sg = cur_segment(&f);
    uint64_t unit = f * unitsPerFrame_;
    if (sg.serial != serial_ && !sg.path.empty()) {
        PlayerConfig cfg;
        AcquireSRWLockShared(&cfgLock_); cfg = cfg_; ReleaseSRWLockShared(&cfgLock_);
        std::wstring err; bool inMem = false;
        auto d = load_decoder(sg.path, cfg, &inMem, err);
        if (d) {
            feed_lock();
            feedActive_ = false;
            if (convertDsd_) d = op_dsd_to_pcm(std::move(d));
            dec_ = std::move(d); path_ = sg.path; src_ = dec_->info(); serial_ = sg.serial;
            feed_unlock();
        }
    }
    if (unit > src_.total) unit = src_.total;
    return unit;
}

void Player::m_pause() {
    if (state_ != OPS_PLAYING) return;
    uint64_t u = cur_frame();
    m_stop_stream();
    pausedFrame_ = u;
    state_ = OPS_PAUSED;
}

void Player::m_resume() {
    if (!dec_) return;
    if (state_ == OPS_PLAYING) return;
    clear_error();
    std::wstring err;
    if (m_start_stream(pausedFrame_, err)) state_ = OPS_PLAYING;
    else set_error(err);
}

void Player::m_stop() {
    if (streamOpen_) { cur_frame(); m_stop_stream(); }
    m_detach();
    AcquireSRWLockExclusive(&preLock_); preWant_.clear(); ReleaseSRWLockExclusive(&preLock_);
    SetEvent(evPreload_);   // 先読みしていた次の曲を手放す
    pausedFrame_ = 0;
    feed_lock();
    AcquireSRWLockExclusive(&segLock_);
    segs_.clear();
    if (dec_) segs_.push_back(Segment{ 0, 0, path_, src_, serial_, false });
    ReleaseSRWLockExclusive(&segLock_);
    realOut_ = 0; padAfterEof_ = 0; ended_ = false;
    feed_unlock();
    state_ = OPS_STOPPED;
}

void Player::m_restart() {
    if (state_ == OPS_PLAYING) {
        uint64_t u = cur_frame();
        m_stop_stream();
        m_detach();
        pausedFrame_ = u;
        std::wstring err;
        if (m_start_stream(u, err)) { state_ = OPS_PLAYING; }
        else { set_error(err); state_ = OPS_PAUSED; }
    } else {
        m_detach();
    }
}

void Player::m_seek(double sec) {
    if (!dec_) return;
    if (sec < 0) sec = 0;
    if (state_ != OPS_PLAYING || !streamOpen_) {
        uint64_t u = (uint64_t)(sec * src_.units_per_sec());
        pausedFrame_ = std::min(u, src_.total);
        return;
    }
    cur_frame();   // 鳴っている曲とデコード中の曲がずれていたら合わせる
    uint64_t unit = std::min((uint64_t)(sec * src_.units_per_sec()), src_.total);
    double latSec = cLat_.load() / fmt_.deviceRate;
    bool light = latSec <= 0.35 && feedActive_;
    if (light) {
        feed_lock();
        ResetEvent(evFlushed_);
        flushReq_ = true;
        DWORD waitMs = (DWORD)(cChunk_.load() * 2000.0 / fmt_.deviceRate) + 300;
        pump_wait(evFlushed_, waitMs);
        if (WaitForSingleObject(evFlushed_, 0) == WAIT_OBJECT_0) {
            uint64_t frame = unit / unitsPerFrame_;
            dec_->seek(frame * unitsPerFrame_);
            decEof_ = false; segWritten_ = 0;
            feedEof_ = false; padAfterEof_ = 0; ended_ = false;
            AcquireSRWLockExclusive(&segLock_);
            segs_.clear();
            segs_.push_back(Segment{ realOut_.load(), frame, path_, src_, serial_, curReduced_ });
            ReleaseSRWLockExclusive(&segLock_);
            feed_unlock();
            SetEvent(evFeedWake_);
            return;
        }
        flushReq_ = false;
        feed_unlock();
    }
    // 出力側にたまっている量が多い (または出力スレッドが応答しない) ときは、開き直して即座に切り替える
    m_stop_stream();
    std::wstring err;
    if (!m_start_stream(unit, err)) { set_error(err); pausedFrame_ = unit; state_ = OPS_PAUSED; }
}

// ======================= 外から呼ぶ操作 =======================

void Player::set_config(const PlayerConfig& c, bool restartIfPlaying) {
    PlayerConfig n = c;
    op_config_clamp(n);
    AcquireSRWLockExclusive(&cfgLock_); n.trial = cfg_.trial; n.trialDev = cfg_.trialDev; cfg_ = n; ReleaseSRWLockExclusive(&cfgLock_);
    // 再生したまま反映できる項目 (優先度・コア・WaveRT 先行量) は、今鳴らしているプリセットの値をすぐ使う
    const DevPreset& dp = cfg_dev(n, attachedCand_.load());
    prio_ = dp.s.outPriority; core_ = dp.s.cpuCore; rtLeadMs_ = dp.s.rtLeadMs;
    decodeCore_ = dp.decodeCore;
    tuneGen_.fetch_add(1);
    SetPriorityClass(GetCurrentProcess(), dp.procPriority ? HIGH_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
    if (restartIfPlaying) run_async([this] { m_restart(); });
}

void Player::set_trial(const DevPreset* d, bool restart) {
    AcquireSRWLockExclusive(&cfgLock_);
    cfg_.trial = d ? 1 : 0;
    if (d) { cfg_.trialDev = *d; PlayerConfig tmp; tmp.dev[0] = *d; op_config_clamp(tmp); cfg_.trialDev = tmp.dev[0]; }
    ReleaseSRWLockExclusive(&cfgLock_);
    if (!restart) return;
    run_async([this] {
        // 再生中なら開き直す。止まっていても曲が開いてあれば、その位置から鳴らしてみる。
        clear_error();
        if (state_ == OPS_PLAYING) m_restart();
        else { m_detach(); if (dec_) m_resume(); }
    });
}

PlayerConfig Player::config() {
    PlayerConfig c;
    AcquireSRWLockShared(&cfgLock_); c = cfg_; ReleaseSRWLockShared(&cfgLock_);
    return c;
}

void Player::open(const std::wstring& path, bool startPaused) {
    run_async([this, path, startPaused] { m_open_file(path, startPaused); });
}

void Player::toggle_pause() {
    run_async([this] { if (state_ == OPS_PLAYING) m_pause(); else m_resume(); });
}

void Player::stop() { run_async([this] { m_stop(); }); }

void Player::seek_to(double sec) {
    AcquireSRWLockExclusive(&seekLock_);
    seekTarget_ = sec;
    bool queued = seekQueued_;
    seekQueued_ = true;
    ReleaseSRWLockExclusive(&seekLock_);
    if (queued) return;   // まだ実行されていない依頼があれば、行き先だけ更新する
    run_async([this] {
        // 実行中に行き先が更新されたら、もう一度その位置へ。終わるまで「シーク中」として行き先を表示位置にする。
        for (;;) {
            AcquireSRWLockShared(&seekLock_);
            double t = seekTarget_;
            ReleaseSRWLockShared(&seekLock_);
            m_seek(t);
            AcquireSRWLockExclusive(&seekLock_);
            bool same = seekTarget_ == t;
            if (same) seekQueued_ = false;
            ReleaseSRWLockExclusive(&seekLock_);
            if (same) break;
        }
    });
}

void Player::seek_rel(double deltaSec) {
    PlayerStatus st;
    get_status(st);
    double t = st.posSec + deltaSec;
    if (st.durSec > 0 && t > st.durSec) t = st.durSec;
    seek_to(t < 0 ? 0 : t);
}

void Player::set_gain(double gain) { gain_.store(gain < 0 ? 0 : (gain > 1 ? 1 : gain)); }

void Player::vendor_panel(int preset) {
    run_async([this, preset] {
        std::wstring err;
        const int want = clampv(preset, 0, 3);
        if (state_ == OPS_PLAYING && attachedCand_ != want) { set_error(TR(L"ほかのデバイスプリセットで再生中です。停止してから開いてください")); return; }
        if (!backend_ || attachedCand_ != want) {
            BsSettings s0;
            AcquireSRWLockShared(&cfgLock_); s0 = cfg_dev(cfg_, want).s; ReleaseSRWLockShared(&cfgLock_);
            if (!m_attach(s0, err)) { set_error(err); return; }
            attachedCand_ = want;
        }
        if (backend_->has_vendor_panel()) backend_->vendor_panel();
    });
}

void Player::refresh_next() {
    run_async([this] {
        std::wstring cur;
        feed_lock();
        cur = path_;
        // すでに曲の最後まで読み終えて「次は無い」と決めていたら、もう一度次の曲を探させる
        // (まだリングに残りがあるうちなら、設定の変更がこの曲の終わりに間に合う)
        const bool retry = feedActive_ && decEof_ && padAfterEof_.load() == 0 && !ended_.load();
        if (retry) { decEof_ = false; feedEof_ = false; }
        feed_unlock();
        if (!cur.empty()) request_preload(cur);
        SetEvent(evFeedWake_);
    });
}

void Player::request_reopen() {
    run_async([this] {
        int64_t now = bs_qpc();
        if (lastReopenQpc_ && bs_qpc_to_us(now - lastReopenQpc_) < 2e6) return;   // 開き直しの連鎖を防ぐ
        lastReopenQpc_ = now;
        m_restart();
    });
}

void Player::get_status(PlayerStatus& st) {
    st.state = state_.load();
    uint64_t frame = 0;
    Segment sg = cur_segment(&frame);
    st.path = sg.path; st.src = sg.info; st.trackSerial = sg.serial;
    bool open = cChunk_.load() != 0 && (st.state == OPS_PLAYING);
    double ups = sg.info.units_per_sec();
    st.durSec = ups > 0 ? (double)sg.info.total / ups : 0;
    uint32_t upf = unitsPerFrame_;
    AcquireSRWLockShared(&seekLock_);
    bool seeking = seekQueued_; double target = seekTarget_;
    ReleaseSRWLockShared(&seekLock_);
    if (seeking) st.posSec = target;
    else if (open) st.posSec = ups > 0 ? (double)frame * upf / ups : 0;
    else st.posSec = ups > 0 ? (double)pausedFrame_ / ups : 0;
    if (st.durSec > 0 && st.posSec > st.durSec) st.posSec = st.durSec;

    st.streamOpen = open;
    st.fmt = fmt_;
    AcquireSRWLockShared(&cfgLock_);
    st.preset = open ? attachedCand_.load() : -1;
    { const BsSettings& as = cfg_dev(cfg_, attachedCand_.load()).s; st.outType = as.outType; st.hzReq = as.pacerHz; }
    ReleaseSRWLockShared(&cfgLock_);
    st.outResolved = cResolved_.load();
    st.chunkFrames = cChunk_.load();
    st.hzEff = cHzMilli_.load() / 1000.0;
    st.ringFill = open ? ring_.fill() : 0;
    st.ringCap = open ? ring_.capacity() : 0;
    st.latencyMs = open && fmt_.deviceRate > 0 ? cLat_.load() * 1000.0 / fmt_.deviceRate : 0;
    st.underruns = underruns_.load();
    AcquireSRWLockShared(&infoLock_);
    st.deviceName = cDevName_; st.backendInfo = cInfo_; st.lastError = lastError_; st.errorSerial = errorSerial_;
    st.inMemory = cInMemory_;
    ReleaseSRWLockShared(&infoLock_);

    st.volumeFixed = sg.info.dsd;
    st.bitNote.clear();
    if (sg.info.dsd) st.bitPerfect = true;
    else {
        double g = gain_.load();
        if (cShared_.load() && st.state == OPS_PLAYING) st.bitNote = sg.info.converted ? TR(L"共有モード・DSD を PCM に変換") : TR(L"共有モード (Windows のミキサー経由)");
        else if (sg.info.converted) st.bitNote = TR(L"DSD を PCM に変換");
        else if (g != 1.0) st.bitNote = TR(L"音量を下げている");
        else if (sg.reduced) st.bitNote = TR(L"ビット深度を落としている");
        else if (sg.info.isFloat) st.bitNote = TR(L"浮動小数を整数に変換");
        else if (sg.info.channels > 2) st.bitNote = TR(L"先頭 2ch のみ出力");
        st.bitPerfect = st.bitNote.empty();
    }

    // 起床間隔の集計
    uint32_t wr = wakeReset_.load();
    if (wr != wakeResetSeen_) { wakeResetSeen_ = wr; wakeDev_.clear(); wakeLast_ = 0; wakeQ_.clear_from_consumer(); }
    double expectUs = st.chunkFrames && fmt_.deviceRate > 0 ? st.chunkFrames * 1e6 / fmt_.deviceRate : 0;
    int64_t t;
    while (wakeQ_.pop(t)) {
        if (wakeLast_ && expectUs > 0) {
            wakeDev_.push_back(std::fabs(bs_qpc_to_us(t - wakeLast_) - expectUs));
            if (wakeDev_.size() > 2000) wakeDev_.pop_front();
        }
        wakeLast_ = t;
    }
    st.wakeExpectedUs = expectUs;
    st.wakeCount = (uint32_t)wakeDev_.size();
    if (!wakeDev_.empty()) {
        std::vector<double> v(wakeDev_.begin(), wakeDev_.end());
        std::sort(v.begin(), v.end());
        st.wakeMedianUs = v[v.size() / 2];
        st.wakeP99Us = v[(size_t)((v.size() - 1) * 0.99)];
        st.wakeMaxUs = v.back();
    }
    st.ended = st.state == OPS_PLAYING && ended_.exchange(false);
}

// ======================= デコードスレッド =======================

DWORD Player::feeder_loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    for (;;) {
        if (WaitForSingleObject(evQuit_, 0) == WAIT_OBJECT_0) break;
        if (feedWant_.load() > 0) { Sleep(1); continue; }   // 管理スレッドに譲る
        bool worked = false;
        EnterCriticalSection(&feedLock_);
        if (feedActive_ && !decEof_ && dec_) {
            int dc = decodeCore_.load();
            if (dc != decodeCoreApplied_) {
                DWORD_PTR pm = 0, sm = 0;
                GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm);
                DWORD_PTR m = dc >= 0 ? ((DWORD_PTR)1 << dc) : pm;
                if (m & pm) SetThreadAffinityMask(GetCurrentThread(), m);
                decodeCoreApplied_ = dc;
            }
            uint64_t cap = ring_.capacity();
            uint64_t block = std::max<uint64_t>(1024, (uint64_t)(fmt_.deviceRate / 20.0));
            if (block > cap / 2) block = cap / 2;
            if (block && ring_.space() >= block) { feed_block((size_t)block); worked = true; }
        }
        LeaveCriticalSection(&feedLock_);
        if (!worked) {
            HANDLE hs[3] = { evQuit_, evFeedWake_, evConsumed_ };
            WaitForMultipleObjects(3, hs, FALSE, 50);
        }
    }
    return 0;
}

// 次の曲が同じレート・同じ種類 (PCM/DSD) なら、出力を開いたまま続けてリングに書く (ギャップレス)
bool Player::feed_next_track() {
    if (!nextProvider_) return false;
    std::wstring next = nextProvider_(path_);
    if (next.empty()) return false;
    std::wstring err; bool inMem = false;
    auto d = take_or_load(next, &inMem, err);
    if (!d) return false;
    d = convertDsd_ ? op_dsd_to_pcm(std::move(d)) : op_dsd_unwrap(std::move(d));
    const SrcInfo& ni = d->info();
    if (ni.dsd != src_.dsd || ni.rate != src_.rate) {
        // レートが違う曲は出力を開き直す必要がある。開いたものは捨てずに取っておき、開き直しのときに使う。
        AcquireSRWLockExclusive(&preLock_);
        preDec_ = std::move(d); prePath_ = next; preWant_ = next; preInMem_ = inMem;
        ReleaseSRWLockExclusive(&preLock_);
        return false;
    }
    uint64_t startOut;
    AcquireSRWLockExclusive(&segLock_);
    startOut = (segs_.empty() ? 0 : segs_.back().startOut) + segWritten_;
    dec_ = std::move(d); path_ = next; src_ = dec_->info();
    serial_++;
    curReduced_ = !src_.dsd && src_.bits > fmt_.validBits;
    segs_.push_back(Segment{ startOut, 0, path_, src_, serial_, curReduced_ });
    ReleaseSRWLockExclusive(&segLock_);
    segWritten_ = 0;
    AcquireSRWLockExclusive(&infoLock_); cInMemory_ = inMem; ReleaseSRWLockExclusive(&infoLock_);
    request_preload(path_);
    return true;
}

size_t Player::feed_block(size_t frames) {
    const uint32_t fb = frameBytes_, sb = sampleBytes_;
    devBuf_.resize(frames * fb);
    uint8_t* d = devBuf_.data();
    size_t got = 0;
    bool eof = false;
    const int nch = src_.channels;
    if (!src_.dsd) {
        pcmBuf_.resize(frames * (size_t)nch);
        got = dec_->read_pcm(pcmBuf_.data(), frames);
        eof = got < frames;
        const int32_t* s = pcmBuf_.data();
        const int valid = fmt_.validBits;
        const bool reduce = curReduced_;
        const bool dith = ditherOn_ != 0;
        for (size_t i = 0; i < got; i++, s += nch, d += fb) {
            int32_t v[2] = { s[0], nch > 1 ? s[1] : s[0] };
            for (int c = 0; c < 2; c++) {
                int32_t x = v[c];
                if (reduce) x = quantize((double)x, valid, dith, ditherSeed_);
                uint8_t* o = d + c * sb;
                if (sb == 4) memcpy(o, &x, 4);
                else if (sb == 3) { o[0] = (uint8_t)(x >> 8); o[1] = (uint8_t)(x >> 16); o[2] = (uint8_t)(x >> 24); }
                else { o[0] = (uint8_t)(x >> 16); o[1] = (uint8_t)(x >> 24); }
            }
        }
    } else {
        const uint32_t upf = unitsPerFrame_;
        size_t units = frames * upf;
        dsdBuf_.resize(units * (size_t)nch);
        size_t gu = dec_->read_dsd(dsdBuf_.data(), units);
        eof = gu < units;
        if (gu % upf) {   // DoP は 2 バイトで 1 フレーム。端数は無音パターンで埋める
            for (int c = 0; c < nch; c++) dsdBuf_[gu * nch + c] = 0x69;
            gu++;
        }
        got = gu / upf;
        const uint8_t* s = dsdBuf_.data();
        const int c1 = nch > 1 ? 1 : 0;
        if (fmt_.kind == BS_KIND_DOP) {
            // 1 フレーム = DSD 16 サンプル。先に来るバイトを上位側 (bit15..8) に入れる。マーカーは pull で付ける。
            for (size_t i = 0; i < got; i++, s += 2 * nch, d += fb) {
                for (int c = 0; c < 2; c++) {
                    int sc = c ? c1 : 0;
                    uint8_t b0 = s[sc], b1 = s[nch + sc];
                    uint8_t* o = d + c * sb;
                    if (sb == 4) { o[0] = 0; o[1] = b1; o[2] = b0; o[3] = 0; }
                    else { o[0] = b1; o[1] = b0; o[2] = 0; }
                }
            }
        } else {
            for (size_t i = 0; i < got; i++, s += nch, d += fb) { d[0] = s[0]; d[sb] = s[c1]; }
        }
    }
    size_t done = 0;
    while (done < got) {
        size_t w = ring_.write(devBuf_.data() + done * fb, got - done);
        done += w;
        if (done < got) { if (WaitForSingleObject(evQuit_, 2) == WAIT_OBJECT_0) break; }
    }
    segWritten_ += done;
    if (eof && !feed_next_track()) { decEof_ = true; feedEof_.store(true, std::memory_order_release); }
    return done;
}

// ======================= 出力スレッド =======================

void Player::out_thread_begin() {
    wakeQ_.clear_from_consumer();
    tuning_.apply(prio_.load(), core_.load());
    tuneSeen_ = tuneGen_.load();
}
void Player::out_thread_poll() {
    uint32_t g = tuneGen_.load(std::memory_order_relaxed);
    if (g != tuneSeen_) { tuneSeen_ = g; tuning_.apply(prio_.load(), core_.load()); }
}
void Player::out_thread_end() { tuning_.revert(); }

size_t Player::pull(uint8_t* dst, size_t frames) {
    const uint32_t fb = frameBytes_;
    size_t pos = 0, real = 0;
    bool flushed = false;
    if (flushReq_.exchange(false, std::memory_order_acq_rel)) { ring_.drop_all(); flushed = true; }
    bool tail = tail_.load(std::memory_order_acquire);

    int64_t sil = silenceRemain_.load(std::memory_order_relaxed);
    if (sil > 0) {
        size_t n = (size_t)std::min<int64_t>(sil, (int64_t)frames);
        for (size_t i = 0; i < n; i++) memcpy(dst + i * fb, silenceFrame_, fb);
        pos = n;
        silenceRemain_.store(sil - (int64_t)n, std::memory_order_relaxed);
    }
    if (!tail && !flushed && pos < frames) {
        real = ring_.read(dst + pos * fb, frames - pos);
        // 音量 (PCM のみ)。100% のときは何もしない = データはそのまま。
        if (real && fmt_.kind == BS_KIND_PCM) {
            double g1 = gain_.load(std::memory_order_relaxed), g0 = gainApplied_;
            if (g1 != 1.0 || g0 != 1.0) {
                const uint32_t sb = sampleBytes_;
                const int valid = fmt_.validBits;
                const bool dith = ditherOn_ != 0;
                uint8_t* p = dst + pos * fb;
                const double step = (g1 - g0) / (double)real;
                double g = g0;
                for (size_t i = 0; i < real; i++, p += fb) {
                    g += step;
                    for (int c = 0; c < 2; c++) {
                        uint8_t* o = p + c * sb;
                        int32_t x;
                        if (sb == 4) memcpy(&x, o, 4);
                        else if (sb == 3) x = (int32_t)(((uint32_t)o[0] << 8) | ((uint32_t)o[1] << 16) | ((uint32_t)o[2] << 24));
                        else x = (int32_t)(((uint32_t)o[0] << 16) | ((uint32_t)o[1] << 24));
                        x = quantize((double)x * g, valid, dith, volSeed_);
                        if (sb == 4) memcpy(o, &x, 4);
                        else if (sb == 3) { o[0] = (uint8_t)(x >> 8); o[1] = (uint8_t)(x >> 16); o[2] = (uint8_t)(x >> 24); }
                        else { o[0] = (uint8_t)(x >> 16); o[1] = (uint8_t)(x >> 24); }
                    }
                }
                gainApplied_ = g1;
            }
        }
        pos += real;
    }
    if (pos < frames) {
        size_t pad = frames - pos;
        for (size_t i = pos; i < frames; i++) memcpy(dst + i * fb, silenceFrame_, fb);
        if (!tail && !flushed && playing_.load(std::memory_order_relaxed)) {
            if (feedEof_.load(std::memory_order_acquire) && ring_.fill() == 0) {
                // 曲の最後まで渡し終えた。出力側に残っている分が鳴り終わったら「終了」
                uint64_t p = padAfterEof_.fetch_add(pad, std::memory_order_relaxed) + pad;
                if (p >= cLat_.load(std::memory_order_relaxed)) ended_.store(true, std::memory_order_release);
            } else if (sil <= 0 && segWrittenSeen()) {
                underruns_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    if (real) refillDone_ = true;
    if (flushed) { refillDone_ = false; SetEvent(evFlushed_); }
    if (tail) {
        int64_t r = tailRemain_.fetch_sub((int64_t)frames) - (int64_t)frames;
        if (r <= 0) SetEvent(evTailDone_);
    }
    // DoP マーカー (0x05 / 0xFA を交互) をデータと無音の区別なく連続で付ける
    if (dopMarkerByte_ >= 0) {
        uint8_t m = dopMarker_;
        for (size_t i = 0; i < frames; i++) {
            uint8_t* f = dst + i * fb;
            f[dopMarkerByte_] = m; f[sampleBytes_ + dopMarkerByte_] = m;
            m = (m == 0x05) ? (uint8_t)0xFA : (uint8_t)0x05;
        }
        dopMarker_ = m;
    }
    realOut_.fetch_add(real, std::memory_order_release);
    SetEvent(evConsumed_);
    return real;
}
