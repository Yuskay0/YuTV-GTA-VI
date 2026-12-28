#include "yutv_hook.hpp"
#include "yutv_frame.hpp"
#include "yutv_http.hpp"
#include "yutv_audio.hpp"
#include "yutv_capture.hpp"
#include "yutv_input_guard.hpp"
#include "yutv_ui.hpp"
#include "yutv_prompts.hpp"

#include <atomic>
#include <unordered_map>
#include <memory>

namespace {

// Verified exact RAD Bink 2 64-bit structures from Bink2Scarlett.dll (GTA VI 1.0.2.1)
struct BINKPLANE {
    void*    Buffer;      // +0x00
    int32_t  Allocate;    // +0x08
    uint32_t BufferPitch; // +0x0C
};
static_assert(sizeof(BINKPLANE) == 16, "BINKPLANE must be 16 bytes");

struct BINKFRAMEPLANESET {
    BINKPLANE YPlane;  // +0x00
    BINKPLANE cRPlane; // +0x10
    BINKPLANE cBPlane; // +0x20
    BINKPLANE APlane;  // +0x30
    BINKPLANE HPlane;  // +0x40
};
static_assert(sizeof(BINKFRAMEPLANESET) == 0x50, "BINKFRAMEPLANESET must be 0x50 bytes");

struct BINKFRAMEBUFFERS {
    int32_t           TotalFrames;      // +0x00
    uint32_t          YABufferWidth;    // +0x04
    uint32_t          YABufferHeight;   // +0x08
    uint32_t          cRcBBufferWidth;  // +0x0C
    uint32_t          cRcBBufferHeight; // +0x10
    uint32_t          FrameNum;         // +0x14
    BINKFRAMEPLANESET Frames[3];        // +0x18
};
static_assert(sizeof(BINKFRAMEBUFFERS) == 0x108, "BINKFRAMEBUFFERS must be 0x108 bytes");

enum class VideoKind : uint8_t {
    None = 0,
    RealTv = 1,     // 16:9 in-game TV with audio -> video + 3D spatial audio + native HUD prompts
    Billboard = 2   // Animated digital LED billboard / silent screen -> VIDEO ONLY (silent, no HUD prompts)
};

using BinkSndReadyFn  = int32_t(*)(void* bs);
using BinkSndLockFn   = int32_t(*)(void* bs, uint8_t** addr, uint32_t* len);
using BinkSndUnlockFn = int32_t(*)(void* bs, uint32_t filled);

struct SndTrackWrap {
    void*             bink = nullptr;
    BinkSndReadyFn    origReady = nullptr;
    BinkSndLockFn     origLock = nullptr;
    BinkSndUnlockFn   origUnlock = nullptr;
    uint8_t*          lastAddr = nullptr;
    uint32_t          lastLen = 0;
    uint32_t          freq = 0;
    uint32_t          chans = 0;
    yutv::AudioCursor audioCursor{};
    uint32_t          audioEpoch = 0;
};

struct BinkInstanceInfo {
    uint32_t  width = 0;
    uint32_t  height = 0;
    uint32_t  numTracks = 0;
    uint32_t  openFlags = 0;
    uint32_t  framesPainted = 0;
    VideoKind kind = VideoKind::None;
    bool      sndWrapped = false;
};

// Verified RVAs in game_scarlett_master.exe (Build 1.0.2.1) for RAGE Movie Audio low-latency hooks
static constexpr uintptr_t kRvaMovieAudioUpdate      = 0x009EFD90; // void CMovieAudio::Update(void* this)
static constexpr uintptr_t kRvaExtStreamGetFreeBytes = 0x043DB0D0; // uint32_t audExternalStream::GetFreeBytes(void* this)
static constexpr uintptr_t kRvaPcmSourceIsReady      = 0x001FEF70; // bool audExternalStreamPcmSource::IsReadyToPlay(void* this)
// audExternalStream ring buffers are per-channel 48kHz 16-bit MONO (96,000 bytes/sec, 192,000 bytes capacity):
//  - Vanilla RAGE waits for 750ms silence preroll + 1000ms (96,000 mono bytes) in IsReadyToPlay + 2000ms cap!
//  - Low-latency YuTV: 0ms silence preroll, start playback at 4,800 mono bytes (50ms), cap at 14,400 mono bytes (150ms).
static constexpr uint32_t  kMinPcmStartBytes         = 4800u;      // 50 ms per mono channel (< 1 Bink chunk of 6,000 bytes)
static constexpr uint32_t  kMaxExtStreamBufBytes     = 14400u;     // 150 ms per mono channel (2.4 Bink chunks, zero underrun!)
static constexpr uint32_t  kMaxBinkRing1BufBytes     = 6000u;      // ~31 ms stereo trigger for Bink intermediate ring

static constexpr size_t    kTrackedRingSlots         = 32;
std::atomic<uintptr_t>     g_yuTvRingBufs[kTrackedRingSlots]{};
std::atomic<uint32_t>      g_yuTvRingNext{0};

HMODULE g_self = nullptr;
std::wstring g_dir;
yutv::Logger g_log;
yutv::BinkModule g_bink;
yutv::HookManager g_hooks;
yutv::HookManager g_gameAudioHooks;
yutv::RuntimeState g_state;
yutv::YuvFrameStore g_frameStore;
yutv::AudioRingBuffer g_audioRing;

std::unique_ptr<yutv::LocalMediaServer> g_mediaServer;
std::unique_ptr<yutv::WindowVideoCapturer> g_capturer;
std::unique_ptr<yutv::ProcessAudioCapture> g_audioCap;
std::unique_ptr<yutv::YuTvWindow> g_ui;

std::atomic<bool> g_stopping{false};
std::atomic<bool> g_lowLatencyAudioActive{false};
HANDLE g_thread = nullptr;

std::mutex g_mtx;
std::unordered_map<void*, BinkInstanceInfo> g_binks;
std::unordered_map<void*, SndTrackWrap> g_sndWraps;

using BinkOpenWithOptionsFn = void*(*)(const void* name, const void* options, uint32_t flags);
using BinkCloseFn           = void(*)(void* bink);
using BinkRegisterBuffersFn = void(*)(void* bink, BINKFRAMEBUFFERS* set);
using BinkDoFrameFn         = int32_t(*)(void* bink);
using BinkDoFrameAsyncWaitFn= int32_t(*)(void* bink, int32_t us);
using MovieAudioUpdateFn    = void(*)(uint8_t* movieAudio);
using ExtStreamGetFreeFn    = uint32_t(*)(uint8_t* extStream);
using PcmSourceIsReadyFn    = uint8_t(*)(uint8_t* pcmSource);

BinkOpenWithOptionsFn  g_origOpen = nullptr;
BinkCloseFn            g_origCloseBody = nullptr;
BinkDoFrameFn          g_origDoFrame = nullptr;
BinkDoFrameAsyncWaitFn g_origDoFrameAsyncWait = nullptr;
MovieAudioUpdateFn     g_origMovieAudioUpdate = nullptr;
ExtStreamGetFreeFn     g_origExtStreamGetFreeBytes = nullptr;
PcmSourceIsReadyFn     g_origPcmSourceIsReady = nullptr;

thread_local bool g_inYuTvMovieAudio = false;

struct BinkHeaderSnap {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t frames = 0;
    uint32_t openFlags = 0;
    uint32_t field38 = 0;
    uint32_t numTracks = 0;
    BINKFRAMEBUFFERS* fb = nullptr;
    uint8_t* soundTracks = nullptr;
    bool valid = false;
};

BinkHeaderSnap ReadBinkHeader(void* bink) {
    BinkHeaderSnap s{};
    if (!bink) return s;
    __try {
        auto* raw = reinterpret_cast<uint8_t*>(bink);
        s.width       = *reinterpret_cast<uint32_t*>(raw + 0x00);
        s.height      = *reinterpret_cast<uint32_t*>(raw + 0x04);
        s.frames      = *reinterpret_cast<uint32_t*>(raw + 0x08);
        s.openFlags   = *reinterpret_cast<uint32_t*>(raw + 0x20);
        s.field38     = *reinterpret_cast<uint32_t*>(raw + 0x38);
        s.fb          = *reinterpret_cast<BINKFRAMEBUFFERS**>(raw + 0xB0);
        s.numTracks   = *reinterpret_cast<uint32_t*>(raw + 0x12C);
        s.soundTracks = *reinterpret_cast<uint8_t**>(raw + 0x1B8);
        s.valid       = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s.valid = false;
    }
    return s;
}

// Classify a Bink2 video instance:
//  - Always excludes 4K Rockstar intro/cutscenes (w >= 3000) and alpha-channel UI/HUD overlays
//  - RealTv: 16:9 TVs (640x360..2999) with audio track(s) -> full video + 3D spatial audio + HUD prompts
//  - Billboard (when streamToBillboards == true): animated digital LED billboards & silent screens
//    (e.g. 2048x468, 1024x512, 512x256, 512x1024, silent 1920x1080) -> VIDEO ONLY (silent, no HUD prompts)
VideoKind ClassifyBinkVideo(uint32_t w, uint32_t h, uint32_t numTracks, uint32_t openFlags) {
    if (w < 256 || h < 128) return VideoKind::None;
    if (w >= 3000 || h >= 3000) return VideoKind::None; // Skip 4K Rockstar startup intro & cutscenes
    if ((openFlags & 0x00100000u) != 0) return VideoKind::None; // Skip alpha-channel UI/HUD videos

    double aspect = static_cast<double>(w) / static_cast<double>(h);
    if (w >= 640 && h >= 360 && aspect >= 1.55 && aspect <= 1.95 && numTracks >= 1) {
        return VideoKind::RealTv;
    }

    if (g_state.streamToBillboards.load(std::memory_order_relaxed)) {
        // Skip small square UI/loading icons (e.g. 512x512) and tiny ambient loops
        if (w == h && w <= 512) return VideoKind::None;
        if (static_cast<uint64_t>(w) * static_cast<uint64_t>(h) < 65536ull) return VideoKind::None;
        return VideoKind::Billboard;
    }
    return VideoKind::None;
}

// Leaf SEH helpers (no C++ objects with destructors inside __try)
void* ReadMovieAudioBinkSafe(uint8_t* movieAudio) {
    if (!movieAudio) return nullptr;
    __try {
        uint8_t* movie = *reinterpret_cast<uint8_t**>(movieAudio + 0x08);
        if (!movie) return nullptr;
        return *reinterpret_cast<void**>(movie + 0x50);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void ZeroMovieAudioPrerollSafe(uint8_t* movieAudio, uint32_t& outOldBytes) {
    outOldBytes = 0;
    if (!movieAudio) return;
    __try {
        uint32_t* pPreroll = reinterpret_cast<uint32_t*>(movieAudio + 0x3A0);
        outOldBytes = *pPreroll;
        if (outOldBytes > 0) *pPreroll = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outOldBytes = 0;
    }
}

void TrackYuTvRingBuffer(void* rb) {
    uintptr_t ptr = reinterpret_cast<uintptr_t>(rb);
    if (!ptr) return;
    for (size_t i = 0; i < kTrackedRingSlots; ++i) {
        if (g_yuTvRingBufs[i].load(std::memory_order_relaxed) == ptr) return;
    }
    uint32_t slot = g_yuTvRingNext.fetch_add(1, std::memory_order_relaxed) % kTrackedRingSlots;
    g_yuTvRingBufs[slot].store(ptr, std::memory_order_release);
}

bool IsTrackedYuTvRingBuffer(void* rb) {
    uintptr_t ptr = reinterpret_cast<uintptr_t>(rb);
    if (!ptr) return false;
    for (size_t i = 0; i < kTrackedRingSlots; ++i) {
        if (g_yuTvRingBufs[i].load(std::memory_order_acquire) == ptr) return true;
    }
    return false;
}

bool ReadExtStreamMaxBufferedSafe(uint8_t* extStream, uint32_t& outMaxBuf, void* outRbs[4]) {
    outMaxBuf = 0;
    for (int i = 0; i < 4; ++i) outRbs[i] = nullptr;
    if (!extStream) return false;
    bool foundAny = false;
    __try {
        static constexpr size_t kSlotOffsets[4] = { 0x128, 0x168, 0x1A8, 0x1E8 };
        for (int i = 0; i < 4; ++i) {
            uint8_t* rb = *reinterpret_cast<uint8_t**>(extStream + kSlotOffsets[i]);
            if (!rb) continue;
            outRbs[i] = rb;
            uint32_t readerCount = *reinterpret_cast<uint32_t*>(rb + 0x34);
            uint8_t* readers = *reinterpret_cast<uint8_t**>(rb + 0x38);
            if (readerCount > 0 && readers) {
                uint32_t buffered = *reinterpret_cast<uint32_t*>(readers + 0x08);
                if (!foundAny || buffered > outMaxBuf) outMaxBuf = buffered;
                foundAny = true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return foundAny;
}

bool ReadPcmSourceBufferedSafe(uint8_t* pcmSource, void*& outRb, uint32_t& outBuffered) {
    outRb = nullptr;
    outBuffered = 0;
    if (!pcmSource) return false;
    __try {
        void* rb = *reinterpret_cast<void**>(pcmSource + 0x50);
        uint8_t* reader = *reinterpret_cast<uint8_t**>(pcmSource + 0x58);
        if (!rb || !reader) return false;
        outRb = rb;
        outBuffered = *reinterpret_cast<uint32_t*>(reader + 0x08);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadBinkRingBufferedSafe(uint8_t* bs, uint32_t& outBuf) {
    outBuf = 0;
    if (!bs) return false;
    __try {
        uint8_t* rb = *reinterpret_cast<uint8_t**>(bs + 0x6C);
        if (!rb) return false;
        uint32_t readerCount = *reinterpret_cast<uint32_t*>(rb + 0x34);
        uint8_t* readers = *reinterpret_cast<uint8_t**>(rb + 0x38);
        if (readerCount == 0 || !readers) return false;
        outBuf = *reinterpret_cast<uint32_t*>(readers + 0x08);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void DetourMovieAudioUpdate(uint8_t* movieAudio) {
    bool lowLat = false;
    if (g_state.streamToTv.load(std::memory_order_relaxed) &&
        g_state.spatialAudio.load(std::memory_order_relaxed)) {
        void* bink = ReadMovieAudioBinkSafe(movieAudio);
        if (bink) {
            std::lock_guard<std::mutex> lock(g_mtx);
            auto it = g_binks.find(bink);
            if (it != g_binks.end() && it->second.kind == VideoKind::RealTv) {
                lowLat = true;
            }
        }
        if (lowLat) {
            uint32_t oldPreroll = 0;
            ZeroMovieAudioPrerollSafe(movieAudio, oldPreroll);
            if (oldPreroll > 0 && g_state.debugLog.load()) {
                g_log.Printf("audio: cleared RAGE 750ms movie silence preroll (%u bytes) for bink=%p",
                    oldPreroll, bink);
            }
        }
    }

    bool prev = g_inYuTvMovieAudio;
    g_inYuTvMovieAudio = lowLat;
    g_origMovieAudioUpdate(movieAudio);
    g_inYuTvMovieAudio = prev;
}

uint32_t DetourExtStreamGetFreeBytes(uint8_t* extStream) {
    uint32_t origFree = g_origExtStreamGetFreeBytes(extStream);
    if (!g_inYuTvMovieAudio) return origFree;

    uint32_t maxBuf = 0;
    void* rbs[4] = {};
    bool ok = ReadExtStreamMaxBufferedSafe(extStream, maxBuf, rbs);
    for (int i = 0; i < 4; ++i) {
        if (rbs[i]) TrackYuTvRingBuffer(rbs[i]);
    }
    if (!ok || origFree == 0) return origFree;
    if (maxBuf >= kMaxExtStreamBufBytes) return 0;

    uint32_t allowed = (kMaxExtStreamBufBytes - maxBuf) & ~3u;
    return std::min(origFree, allowed);
}

// Called on RAGE's real-time DSP audio thread (wait-free, zero mutex!):
// Vanilla audExternalStreamPcmSource waits for capacity/2 (96,000 mono bytes = 1.0 sec) before
// starting playback. For active YuTV RealTv ring buffers, start playback at 4,800 bytes (50 ms)!
uint8_t DetourPcmSourceIsReady(uint8_t* pcmSource) {
    if (g_state.streamToTv.load(std::memory_order_relaxed) &&
        g_state.spatialAudio.load(std::memory_order_relaxed)) {
        void* rb = nullptr;
        uint32_t buffered = 0;
        if (ReadPcmSourceBufferedSafe(pcmSource, rb, buffered) && IsTrackedYuTvRingBuffer(rb)) {
            uint8_t ready = (buffered >= kMinPcmStartBytes) ? 1u : 0u;
            if (ready && g_state.debugLog.load(std::memory_order_relaxed)) {
                static std::atomic<int> s_loggedReady{0};
                if (s_loggedReady.load(std::memory_order_relaxed) < 8) {
                    int n = s_loggedReady.fetch_add(1);
                    if (n < 8) {
                        g_log.Printf("audio: PcmSource low-latency start #%d (rb=%p buffered=%u >= %u)",
                            n, rb, buffered, kMinPcmStartBytes);
                    }
                }
            }
            return ready;
        }
    }
    return g_origPcmSourceIsReady(pcmSource);
}

int32_t WrappedSndReady(void* bs) {
    BinkSndReadyFn orig = nullptr;
    bool isRealTv = false;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto it = g_sndWraps.find(bs);
        if (it != g_sndWraps.end()) {
            orig = it->second.origReady;
            auto bi = g_binks.find(it->second.bink);
            if (bi != g_binks.end()) {
                isRealTv = (ClassifyBinkVideo(bi->second.width, bi->second.height,
                                              bi->second.numTracks, bi->second.openFlags) == VideoKind::RealTv);
            }
        }
    }
    if (!orig) return 0;

    if (isRealTv &&
        g_lowLatencyAudioActive.load(std::memory_order_relaxed) &&
        g_state.streamToTv.load(std::memory_order_relaxed) &&
        g_state.spatialAudio.load(std::memory_order_relaxed)) {
        uint32_t rb1Buf = 0;
        if (ReadBinkRingBufferedSafe(reinterpret_cast<uint8_t*>(bs), rb1Buf) &&
            rb1Buf >= kMaxBinkRing1BufBytes) {
            return 0;
        }
    }
    return orig(bs);
}

int32_t WrappedSndLock(void* bs, uint8_t** addr, uint32_t* len) {
    BinkSndLockFn orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto it = g_sndWraps.find(bs);
        if (it != g_sndWraps.end()) orig = it->second.origLock;
    }
    if (!orig) return 0;
    int32_t res = orig(bs, addr, len);
    if (res && addr && len) {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto it = g_sndWraps.find(bs);
        if (it != g_sndWraps.end()) {
            it->second.lastAddr = *addr;
            it->second.lastLen = *len;
        }
    }
    return res;
}

int32_t WrappedSndUnlock(void* bs, uint32_t filled) {
    BinkSndUnlockFn orig = nullptr;
    uint8_t* buf = nullptr;
    uint32_t chans = 2;
    uint32_t freq = 48000;
    bool isRealTv = false;
    yutv::AudioCursor cursor{};
    uint32_t epoch = 0;
    uint64_t now = GetTickCount64();

    {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto it = g_sndWraps.find(bs);
        if (it != g_sndWraps.end()) {
            orig = it->second.origUnlock;
            buf = it->second.lastAddr;
            chans = it->second.chans;
            freq = it->second.freq ? it->second.freq : 48000;
            cursor = it->second.audioCursor;
            epoch = it->second.audioEpoch;
            auto bi = g_binks.find(it->second.bink);
            if (bi != g_binks.end()) {
                // Audio ONLY for real in-game TVs — animated billboards stay strictly video-only!
                isRealTv = (ClassifyBinkVideo(bi->second.width, bi->second.height,
                                              bi->second.numTracks, bi->second.openFlags) == VideoKind::RealTv);
            }
        }
    }

    if (isRealTv && buf && filled > 0 && g_state.streamToTv.load(std::memory_order_relaxed)) {
        g_state.lastTvAudioMs.store(now, std::memory_order_relaxed);
        if (g_state.spatialAudio.load(std::memory_order_relaxed) && (chans == 1 || chans == 2)) {
            uint32_t frameBytes = chans * sizeof(int16_t);
            uint32_t numFrames = filled / frameBytes;
            static std::atomic<int> s_loggedAudioFmt{0};
            if (g_state.debugLog.load() && s_loggedAudioFmt.load() < 8) {
                int n = s_loggedAudioFmt.fetch_add(1);
                if (n < 8) {
                    g_log.Printf("audio[BinkUnlock #%d]: bs=%p freq=%u chans=%u filled=%u (%u frames)",
                        n, bs, freq, chans, filled, numFrames);
                }
            }
            g_audioRing.PullFrames(cursor, epoch, reinterpret_cast<int16_t*>(buf), numFrames, chans, freq,
                                   g_state.volume.load(std::memory_order_relaxed));
            std::lock_guard<std::mutex> lock(g_mtx);
            auto it = g_sndWraps.find(bs);
            if (it != g_sndWraps.end()) {
                it->second.audioCursor = cursor;
                it->second.audioEpoch = epoch;
            }
        } else {
            std::memset(buf, 0, filled);
        }
    }

    return orig ? orig(bs, filled) : 0;
}

bool TrySwapTrackCallbacks(uint8_t* bs, SndTrackWrap& outWrap) {
    __try {
        uint32_t freq  = *reinterpret_cast<uint32_t*>(bs + 0x34);
        uint32_t chans = *reinterpret_cast<uint32_t*>(bs + 0x38);
        auto** pReady  = reinterpret_cast<BinkSndReadyFn*>(bs + 0x170);
        auto** pLock   = reinterpret_cast<BinkSndLockFn*>(bs + 0x178);
        auto** pUnlock = reinterpret_cast<BinkSndUnlockFn*>(bs + 0x180);
        if (!*pLock || !*pUnlock || *pLock == &WrappedSndLock) return false;
        outWrap.origReady  = *pReady;
        outWrap.origLock   = *pLock;
        outWrap.origUnlock = *pUnlock;
        outWrap.freq = freq;
        outWrap.chans = chans;
        if (*pReady && *pReady != &WrappedSndReady) {
            *pReady = &WrappedSndReady;
        }
        *pLock = &WrappedSndLock;
        *pUnlock = &WrappedSndUnlock;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void WrapSoundTracks(void* bink, const BinkHeaderSnap& hdr) {
    if (!hdr.valid || !hdr.soundTracks || hdr.numTracks == 0 || hdr.numTracks > 16) return;
    for (uint32_t t = 0; t < hdr.numTracks; ++t) {
        uint8_t* bs = hdr.soundTracks + static_cast<size_t>(t) * 0x1C0;
        SndTrackWrap w{};
        w.bink = bink;
        if (TrySwapTrackCallbacks(bs, w)) {
            std::lock_guard<std::mutex> lock(g_mtx);
            g_sndWraps[bs] = w;
        }
    }
}

// Fill either the current decoded frame slot OR all double-buffered slots (prevents ANY single
// frame of vanilla GTA VI TV commercials/segments from ever flashing during playlist transitions!)
void BlitFrameSafe(const BinkHeaderSnap& hdr, bool fillAllSlots) {
    __try {
        auto* fb = hdr.fb;
        if (!fb || fb->TotalFrames <= 0 || fb->TotalFrames > 3) return;
        uint32_t yW = std::min(hdr.width ? hdr.width : fb->YABufferWidth, fb->YABufferWidth);
        uint32_t yH = std::min(hdr.height ? hdr.height : fb->YABufferHeight, fb->YABufferHeight);
        uint32_t cW = std::min(fb->cRcBBufferWidth, (yW + 1) / 2);
        uint32_t cH = std::min(fb->cRcBBufferHeight, (yH + 1) / 2);

        auto fillSlot = [&](const BINKFRAMEPLANESET& f) {
            if (!f.YPlane.Buffer || !f.cRPlane.Buffer || !f.cBPlane.Buffer) return;
            g_frameStore.BlitToBinkPlanes(
                reinterpret_cast<uint8_t*>(f.YPlane.Buffer), f.YPlane.BufferPitch, yW, yH,
                reinterpret_cast<uint8_t*>(f.cRPlane.Buffer), f.cRPlane.BufferPitch,
                reinterpret_cast<uint8_t*>(f.cBPlane.Buffer), f.cBPlane.BufferPitch, cW, cH);
            // Normalize APlane (full opacity) & HPlane (neutral SDR) so HDR/alpha channels
            // cannot ghost vanilla highlights or shift exposure across TV channels!
            if (f.APlane.Buffer && f.APlane.BufferPitch >= yW) {
                auto* a = reinterpret_cast<uint8_t*>(f.APlane.Buffer);
                for (uint32_t y = 0; y < yH; ++y) {
                    std::memset(a + static_cast<size_t>(y) * f.APlane.BufferPitch, 0xFF, yW);
                }
            }
            if (f.HPlane.Buffer && f.HPlane.BufferPitch >= yW) {
                auto* hp = reinterpret_cast<uint8_t*>(f.HPlane.Buffer);
                for (uint32_t y = 0; y < yH; ++y) {
                    std::memset(hp + static_cast<size_t>(y) * f.HPlane.BufferPitch, 0x00, yW);
                }
            }
        };

        if (fillAllSlots) {
            for (int i = 0; i < fb->TotalFrames; ++i) fillSlot(fb->Frames[i]);
        } else {
            uint32_t idx = fb->FrameNum;
            if (idx >= static_cast<uint32_t>(fb->TotalFrames)) idx = 0;
            fillSlot(fb->Frames[idx]);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void OnFrameDecoded(void* bink) {
    if (!bink || !g_state.streamToTv.load(std::memory_order_relaxed)) return;

    BinkHeaderSnap hdr = ReadBinkHeader(bink);
    if (!hdr.valid) return;

    VideoKind kind = ClassifyBinkVideo(hdr.width, hdr.height, hdr.numTracks, hdr.openFlags);
    bool needWrap = false;
    bool fillAll = false;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto& st = g_binks[bink];
        st.width = hdr.width;
        st.height = hdr.height;
        st.numTracks = hdr.numTracks;
        st.openFlags = hdr.openFlags;
        st.kind = kind;
        if (!st.sndWrapped && hdr.numTracks > 0) {
            st.sndWrapped = true;
            needWrap = true;
        }
        if (kind != VideoKind::None) {
            // Paint ALL double-buffer slots for the first 4 frames of every newly loaded clip
            // so GTA VI's seamless playlist preload NEVER flashes a vanilla frame!
            if (st.framesPainted < 4) fillAll = true;
            ++st.framesPainted;
        } else if (g_state.debugLog.load() && st.framesPainted == 0) {
            st.framesPainted = 1;
            g_log.Printf("BinkPlay[SKIPPED] bink=%p %ux%u tracks=%u flags=0x%08X alpha=%u",
                bink, hdr.width, hdr.height, hdr.numTracks, hdr.openFlags, (hdr.openFlags >> 20) & 1u);
        }
    }
    if (needWrap) WrapSoundTracks(bink, hdr);
    if (kind == VideoKind::None) return;

    uint64_t now = GetTickCount64();
    if (kind == VideoKind::RealTv) {
        g_state.lastTvVideoMs.store(now, std::memory_order_relaxed);
    } else {
        // Billboards only trigger video capture — NEVER native GTA VI TV HUD prompts or TV hotkeys!
        g_state.lastBillboardVideoMs.store(now, std::memory_order_relaxed);
    }

    if (g_frameStore.HasFrame()) {
        BlitFrameSafe(hdr, fillAll);
    }
}

void* DetourOpen(const void* name, const void* options, uint32_t flags) {
    void* bink = g_origOpen(name, options, flags);
    if (bink) {
        BinkHeaderSnap hdr = ReadBinkHeader(bink);
        if (hdr.valid) {
            VideoKind kind = ClassifyBinkVideo(hdr.width, hdr.height, hdr.numTracks, hdr.openFlags);
            {
                std::lock_guard<std::mutex> lock(g_mtx);
                auto& st = g_binks[bink];
                st.width = hdr.width;
                st.height = hdr.height;
                st.numTracks = hdr.numTracks;
                st.openFlags = hdr.openFlags;
                st.framesPainted = 0;
                st.kind = kind;
                st.sndWrapped = true;
            }
            WrapSoundTracks(bink, hdr);
            if (g_state.debugLog.load()) {
                g_log.Printf("BinkOpen bink=%p %ux%u tracks=%u flags=0x%08X hdr=%u alpha=%u f38=0x%X kind=%u",
                    bink, hdr.width, hdr.height, hdr.numTracks, hdr.openFlags,
                    (hdr.openFlags >> 2) & 1u, (hdr.openFlags >> 20) & 1u, hdr.field38,
                    static_cast<unsigned>(kind));
            }
        }
    }
    return bink;
}

void DetourRegisterBuffers(void* bink, BINKFRAMEBUFFERS* set) {
    if (!bink || !set) return;
    // Exact original BinkRegisterFrameBuffers body (0x1800048EA..0x1800048F8)
    auto* raw = reinterpret_cast<uint8_t*>(bink);
    *reinterpret_cast<uint32_t*>(raw + 0x20) &= 0xFFFFFEFFu;
    *reinterpret_cast<BINKFRAMEBUFFERS**>(raw + 0xB0) = set;

    // Immediately pre-fill all buffers of a newly registered TV/billboard clip so frame 0 is NEVER vanilla!
    BinkHeaderSnap hdr = ReadBinkHeader(bink);
    VideoKind kind = hdr.valid ? ClassifyBinkVideo(hdr.width, hdr.height, hdr.numTracks, hdr.openFlags) : VideoKind::None;
    if (kind != VideoKind::None) {
        if (g_state.debugLog.load()) {
            g_log.Printf("RegisterBuffers bink=%p %ux%u kind=%u flags=0x%08X A=%p H=%p",
                bink, hdr.width, hdr.height, static_cast<unsigned>(kind), hdr.openFlags,
                set->TotalFrames > 0 ? set->Frames[0].APlane.Buffer : nullptr,
                set->TotalFrames > 0 ? set->Frames[0].HPlane.Buffer : nullptr);
        }
        if (g_state.streamToTv.load(std::memory_order_relaxed) && g_frameStore.HasFrame()) {
            BlitFrameSafe(hdr, true);
        }
    }
}

void DetourCloseBody(void* bink) {
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        g_binks.erase(bink);
        for (auto it = g_sndWraps.begin(); it != g_sndWraps.end(); ) {
            if (it->second.bink == bink) it = g_sndWraps.erase(it);
            else ++it;
        }
    }
    g_origCloseBody(bink);
}

int32_t DetourDoFrame(void* bink) {
    int32_t res = g_origDoFrame(bink);
    OnFrameDecoded(bink);
    return res;
}

int32_t DetourDoFrameAsyncWait(void* bink, int32_t us) {
    int32_t res = g_origDoFrameAsyncWait(bink, us);
    if (res != 0) OnFrameDecoded(bink);
    return res;
}

HWND FindMainGameWindow() {
    struct Ctx { DWORD pid; HWND best; } ctx{ GetCurrentProcessId(), nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != c->pid || !IsWindowVisible(h)) return TRUE;
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (wcscmp(cls, L"YuTVBrowserWindowClass") == 0) return TRUE;
        RECT rc{};
        GetClientRect(h, &rc);
        if ((rc.right - rc.left) >= 640 && (rc.bottom - rc.top) >= 360) {
            c->best = h;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

void InstallLowLatencyGameAudioHooks() {
    uintptr_t gameBase = 0;
    uint32_t gameSize = 0;
    if (!yutv::NativeTvPrompts::FindGameImage(gameBase, gameSize)) {
        g_log.Printf("audio: GTA VI 1.0.2.1 image not found for low-latency audio hooks");
        return;
    }
    if (!g_gameAudioHooks.Init(gameBase, gameSize)) {
        g_log.Printf("audio: low-latency hook slab alloc failed");
        return;
    }

    static const uint8_t kSigMovieUpdate[13] = {
        0x41,0x57,0x41,0x56,0x56,0x57,0x55,0x53,0xB8,0x38,0xEE,0x02,0x00
    };
    static const uint8_t kSigExtGetFree[12] = {
        0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53
    };
    static const uint8_t kSigPcmIsReady[13] = {
        0x56,0x48,0x83,0xEC,0x20,0x48,0x89,0xCE,0xE8,0x93,0xCF,0xEB,0x04
    };

    int ok = 0;
    if (g_gameAudioHooks.Install(gameBase + kRvaMovieAudioUpdate, kSigMovieUpdate, sizeof(kSigMovieUpdate), 8,
                                 &DetourMovieAudioUpdate, &g_origMovieAudioUpdate, &g_log, "CMovieAudio::Update")) ++ok;
    if (g_gameAudioHooks.Install(gameBase + kRvaExtStreamGetFreeBytes, kSigExtGetFree, sizeof(kSigExtGetFree), 8,
                                 &DetourExtStreamGetFreeBytes, &g_origExtStreamGetFreeBytes, &g_log, "audExternalStream::GetFreeBytes")) ++ok;
    if (g_gameAudioHooks.Install(gameBase + kRvaPcmSourceIsReady, kSigPcmIsReady, sizeof(kSigPcmIsReady), 8,
                                 &DetourPcmSourceIsReady, &g_origPcmSourceIsReady, &g_log, "audExternalStreamPcmSource::IsReady")) ++ok;

    if (ok == 3) {
        g_lowLatencyAudioActive.store(true, std::memory_order_release);
        g_log.Printf("audio: low-latency 3D TV audio hooks active (3/3, start=%u cap=%u mono bytes)",
            kMinPcmStartBytes, kMaxExtStreamBufBytes);
    } else {
        g_gameAudioHooks.UninstallAll();
        g_log.Printf("audio: low-latency hooks incomplete (%d/3), reverted to standard buffering", ok);
    }
}

void LoadConfig() {
    g_state.langRu.store(yutv::DetectSystemRussian());
    yutv::SimpleToml toml;
    if (toml.Load(g_dir + L"\\yutv.toml")) {
        std::string lang = toml.GetString("language", "auto");
        for (char& c : lang) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lang == "ru" || lang == "russian") g_state.langRu.store(true);
        else if (lang == "en" || lang == "english") g_state.langRu.store(false);

        g_state.streamToTv.store(toml.GetBool("enabled_by_default", true));
        g_state.spatialAudio.store(toml.GetBool("spatial_3d_audio", true));

        bool billboards = false;
        if (toml.HasKey("stream_to_billboards")) {
            billboards = toml.GetBool("stream_to_billboards", false);
        } else if (toml.HasKey("only_audio_tvs")) {
            // Backward compatibility with v1.0.0 configs
            billboards = !toml.GetBool("only_audio_tvs", true);
        }
        g_state.streamToBillboards.store(billboards);

        g_state.adblockEnabled.store(toml.GetBool("adblock", true));
        g_state.checkUpdates.store(toml.GetBool("check_updates", true));
        g_state.nativePrompts.store(toml.GetBool("native_gta_prompts", true));
        g_state.openOnStart.store(toml.GetBool("open_window_on_start", false));
        g_state.volume.store(std::clamp(toml.GetFloat("volume", 2.5f), 0.0f, 4.0f));
        g_state.debugLog.store(toml.GetBool("debug_log", false));
        g_state.startUrl = toml.GetString("start_url", "home");
        g_state.toggleWindowVk = yutv::ParseVirtualKey(toml.GetString("toggle_window_key", "F11"), VK_F11);
        g_state.toggleTvVk     = yutv::ParseVirtualKey(toml.GetString("toggle_tv_key", "F9"), VK_F9);
        g_state.seekBackVk     = yutv::ParseVirtualKey(toml.GetString("seek_back_key", "Comma"), VK_OEM_COMMA);
        g_state.seekFwdVk      = yutv::ParseVirtualKey(toml.GetString("seek_forward_key", "Period"), VK_OEM_PERIOD);
        g_state.playPauseVk    = yutv::ParseVirtualKey(toml.GetString("play_pause_key", "P"), 'P');
    }
}

DWORD WINAPI InitThread(LPVOID) {
    LoadConfig();
    g_log.Open(g_dir + L"\\yutv.log", g_state.debugLog.load());
    g_log.Printf("YuTV v%s starting (stream=%d, 3dAudio=%d, vol=%.0f%%, adblock=%d, billboards=%d, openOnStart=%d)",
        yutv::kYuTvVersion, g_state.streamToTv.load(), g_state.spatialAudio.load(),
        g_state.volume.load() * 100.0f, g_state.adblockEnabled.load(),
        g_state.streamToBillboards.load(), g_state.openOnStart.load());

    // Wait patiently without short timeout until Bink2Scarlett.dll loads
    while (!g_stopping.load()) {
        if (yutv::FindBink2Module(g_bink)) break;
        Sleep(250);
    }
    if (g_stopping.load()) return 0;

    g_log.Printf("found Bink2 module %s at 0x%llX", g_bink.name, static_cast<unsigned long long>(g_bink.base));
    if (!g_hooks.Init(g_bink.base, g_bink.size)) {
        g_log.Printf("ERROR: HookManager slab alloc failed");
        return 0;
    }

    static const uint8_t kProlOpen[10]   = { 0x48,0x89,0x5C,0x24,0x20,0x55,0x56,0x57,0x41,0x54 };
    static const uint8_t kProlClose9[5]  = { 0x57,0x48,0x83,0xEC,0x20 };
    static const uint8_t kProlRegBuf[10] = { 0x48,0x85,0xC9,0x74,0x13,0x48,0x85,0xD2,0x74,0x0E };
    static const uint8_t kProlDoFrame[6] = { 0x40,0x53,0x48,0x83,0xEC,0x20 };
    static const uint8_t kProlAsyncW[9]  = { 0x40,0x55,0x57,0x41,0x56,0x48,0x83,0xEC,0x30 };

    int ok = 0;
    if (g_hooks.Install(g_bink.base + 0x67C0, kProlOpen,    sizeof(kProlOpen),    10, &DetourOpen,            &g_origOpen,            &g_log, "BinkOpenWithOptions")) ++ok;
    if (g_hooks.Install(g_bink.base + 0x2409, kProlClose9,  sizeof(kProlClose9),   5, &DetourCloseBody,       &g_origCloseBody,       &g_log, "BinkClose")) ++ok;
    if (g_hooks.Install(g_bink.base + 0x48E0, kProlRegBuf,  sizeof(kProlRegBuf),  10, &DetourRegisterBuffers, static_cast<BinkRegisterBuffersFn*>(nullptr), &g_log, "BinkRegisterFrameBuffers")) ++ok;
    if (g_hooks.Install(g_bink.base + 0x2ED0, kProlDoFrame, sizeof(kProlDoFrame),  6, &DetourDoFrame,         &g_origDoFrame,         &g_log, "BinkDoFrame")) ++ok;
    if (g_hooks.Install(g_bink.base + 0xA890, kProlAsyncW,  sizeof(kProlAsyncW),   9, &DetourDoFrameAsyncWait,&g_origDoFrameAsyncWait,&g_log, "BinkDoFrameAsyncWait")) ++ok;
    g_log.Printf("Bink2 hooks active (%d/5)", ok);

    InstallLowLatencyGameAudioHooks();
    yutv::GameInputGuard::Install(g_self, g_state, g_log);

    g_mediaServer = std::make_unique<yutv::LocalMediaServer>();
    g_mediaServer->Start();

    g_capturer = std::make_unique<yutv::WindowVideoCapturer>(g_state, g_frameStore, g_log);
    g_capturer->Start();

    g_audioCap = std::make_unique<yutv::ProcessAudioCapture>(g_state, g_audioRing, g_log);
    g_audioCap->Start();

    g_ui = std::make_unique<yutv::YuTvWindow>(g_self, g_dir, g_state, *g_capturer, *g_mediaServer, g_log);

    // Wire native GTA VI bottom-right TV HUD prompts ([Tab] -5s, [Q] +5s, [F] Play/Pause)
    yutv::NativeTvPrompts::Init(g_state, g_log, {
        [](int delta) { if (g_ui) g_ui->SeekVideo(delta); },
        []()          { if (g_ui) g_ui->TogglePlayPause(); }
    });

    // Wait until GTA VI creates and shows its real main game window before creating YuTvWindow!
    // This completely prevents YuTV / WebView2 from popping up or hijacking focus during game startup.
    while (!g_stopping.load()) {
        if (FindMainGameWindow() != nullptr) break;
        Sleep(200);
    }
    for (int i = 0; i < 12 && !g_stopping.load(); ++i) Sleep(100);
    if (g_stopping.load()) return 0;

    g_log.Printf("game window ready -> starting YuTvWindow (openOnStart=%d)", g_state.openOnStart.load() ? 1 : 0);
    g_ui->Start();

    bool prevWinKey = false;
    bool prevTvKey = false;
    bool prevSeekBack = false;
    bool prevSeekFwd = false;
    bool prevPlayPause = false;
    while (!g_stopping.load()) {
        if (g_state.toggleWindowVk != 0) {
            bool down = (yutv::GameInputGuard::RealGetAsyncKeyState(g_state.toggleWindowVk) & 0x8000) != 0;
            if (down && !prevWinKey && g_ui) g_ui->ToggleVisibility();
            prevWinKey = down;
        }
        if (g_state.toggleTvVk != 0) {
            bool down = (yutv::GameInputGuard::RealGetAsyncKeyState(g_state.toggleTvVk) & 0x8000) != 0;
            if (down && !prevTvKey) {
                g_state.streamToTv.store(!g_state.streamToTv.load());
                if (g_ui) g_ui->NotifyStatusChanged();
            }
            prevTvKey = down;
        }
        bool inGameTvActive = !g_state.uiVisible.load(std::memory_order_relaxed) &&
                              g_state.streamToTv.load(std::memory_order_relaxed) &&
                              (GetTickCount64() - g_state.lastTvVideoMs.load(std::memory_order_relaxed) < 3000);
        if (inGameTvActive && g_ui) {
            if (g_state.seekBackVk != 0) {
                bool down = (yutv::GameInputGuard::RealGetAsyncKeyState(g_state.seekBackVk) & 0x8000) != 0;
                if (down && !prevSeekBack) g_ui->SeekVideo(-5);
                prevSeekBack = down;
            }
            if (g_state.seekFwdVk != 0) {
                bool down = (yutv::GameInputGuard::RealGetAsyncKeyState(g_state.seekFwdVk) & 0x8000) != 0;
                if (down && !prevSeekFwd) g_ui->SeekVideo(5);
                prevSeekFwd = down;
            }
            if (g_state.playPauseVk != 0) {
                bool down = (yutv::GameInputGuard::RealGetAsyncKeyState(g_state.playPauseVk) & 0x8000) != 0;
                if (down && !prevPlayPause) g_ui->TogglePlayPause();
                prevPlayPause = down;
            }
        } else {
            prevSeekBack = false;
            prevSeekFwd = false;
            prevPlayPause = false;
        }
        Sleep(30);
    }
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hModule;
        g_dir = yutv::GetModuleDirectory(hModule);
        DisableThreadLibraryCalls(hModule);
        g_thread = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_stopping.store(true);
        if (g_thread) {
            WaitForSingleObject(g_thread, 1500);
            CloseHandle(g_thread);
            g_thread = nullptr;
        }
        if (g_ui) { g_ui->Stop(); g_ui.reset(); }
        if (g_capturer) { g_capturer->Stop(); g_capturer.reset(); }
        if (g_audioCap) { g_audioCap->Stop(); g_audioCap.reset(); }
        if (g_mediaServer) { g_mediaServer->Stop(); g_mediaServer.reset(); }
        yutv::NativeTvPrompts::Shutdown();
        yutv::GameInputGuard::Uninstall();
        g_gameAudioHooks.UninstallAll();
        g_hooks.UninstallAll();
        g_log.Close();
    }
    return TRUE;
}
