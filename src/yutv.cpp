#include "yutv_hook.hpp"
#include "yutv_frame.hpp"
#include "yutv_http.hpp"
#include "yutv_audio.hpp"
#include "yutv_capture.hpp"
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

using BinkSndLockFn   = int32_t(*)(void* bs, uint8_t** addr, uint32_t* len);
using BinkSndUnlockFn = int32_t(*)(void* bs, uint32_t filled);

struct SndTrackWrap {
    void*           bink = nullptr;
    BinkSndLockFn   origLock = nullptr;
    BinkSndUnlockFn origUnlock = nullptr;
    uint8_t*        lastAddr = nullptr;
    uint32_t        lastLen = 0;
    uint32_t        freq = 0;
    uint32_t        chans = 0;
};

struct BinkInstanceInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t numTracks = 0;
    uint32_t framesPainted = 0;
    bool     isEligibleTv = false;
    bool     sndWrapped = false;
};

HMODULE g_self = nullptr;
std::wstring g_dir;
yutv::Logger g_log;
yutv::BinkModule g_bink;
yutv::HookManager g_hooks;
yutv::RuntimeState g_state;
yutv::YuvFrameStore g_frameStore;
yutv::AudioRingBuffer g_audioRing;

std::unique_ptr<yutv::LocalMediaServer> g_mediaServer;
std::unique_ptr<yutv::WindowVideoCapturer> g_capturer;
std::unique_ptr<yutv::ProcessAudioCapture> g_audioCap;
std::unique_ptr<yutv::YuTvWindow> g_ui;

std::atomic<bool> g_stopping{false};
HANDLE g_thread = nullptr;

std::mutex g_mtx;
std::unordered_map<void*, BinkInstanceInfo> g_binks;
std::unordered_map<void*, SndTrackWrap> g_sndWraps;
void*    g_activeAudioBink = nullptr;
uint64_t g_activeAudioLastTick = 0;

using BinkOpenWithOptionsFn = void*(*)(const void* name, const void* options, uint32_t flags);
using BinkCloseFn           = void(*)(void* bink);
using BinkRegisterBuffersFn = void(*)(void* bink, BINKFRAMEBUFFERS* set);
using BinkDoFrameFn         = int32_t(*)(void* bink);
using BinkDoFrameAsyncWaitFn= int32_t(*)(void* bink, int32_t us);

BinkOpenWithOptionsFn  g_origOpen = nullptr;
BinkCloseFn            g_origCloseBody = nullptr;
BinkDoFrameFn          g_origDoFrame = nullptr;
BinkDoFrameAsyncWaitFn g_origDoFrameAsyncWait = nullptr;

// Clean user32.dll IAT pointer hooks (FF 25 <disp32> -> 8-byte slot) so GTA VI / VODKA
// cannot yank or clip the mouse cursor back to the center while the YuTV browser window is open!
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using ClipCursorFn   = BOOL(WINAPI*)(const RECT*);
using ShowCursorFn   = int(WINAPI*)(BOOL);

void** g_slotSetCursorPos = nullptr;
void** g_slotClipCursor   = nullptr;
void** g_slotShowCursor   = nullptr;
SetCursorPosFn g_origSetCursorPos = nullptr;
ClipCursorFn   g_origClipCursor   = nullptr;
ShowCursorFn   g_origShowCursor   = nullptr;

BOOL WINAPI DetourSetCursorPos(int x, int y) {
    if (g_state.uiVisible.load(std::memory_order_acquire)) return TRUE;
    return g_origSetCursorPos ? g_origSetCursorPos(x, y) : TRUE;
}

BOOL WINAPI DetourClipCursor(const RECT* lpRect) {
    if (g_state.uiVisible.load(std::memory_order_acquire) && lpRect != nullptr) return TRUE;
    return g_origClipCursor ? g_origClipCursor(lpRect) : TRUE;
}

int WINAPI DetourShowCursor(BOOL bShow) {
    if (g_state.uiVisible.load(std::memory_order_acquire) && !bShow) return 1;
    return g_origShowCursor ? g_origShowCursor(bShow) : 0;
}

template <typename Fn>
bool PatchUser32StubSlot(HMODULE u32, const char* exportName, void* detour, void**& outSlot, Fn& outOrig) {
    auto* p = reinterpret_cast<uint8_t*>(GetProcAddress(u32, exportName));
    if (!p || p[0] != 0xFF || p[1] != 0x25) return false;
    int32_t disp = 0;
    std::memcpy(&disp, p + 2, 4);
    auto** slot = reinterpret_cast<void**>(p + 6 + disp);
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
    outOrig = reinterpret_cast<Fn>(*slot);
    *slot = detour;
    DWORD tmp = 0;
    VirtualProtect(slot, sizeof(void*), oldProt, &tmp);
    outSlot = slot;
    return true;
}

void InstallCursorGuardHooks() {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (!u32) return;
    int ok = 0;
    if (PatchUser32StubSlot(u32, "SetCursorPos", reinterpret_cast<void*>(&DetourSetCursorPos), g_slotSetCursorPos, g_origSetCursorPos)) ++ok;
    if (PatchUser32StubSlot(u32, "ClipCursor",   reinterpret_cast<void*>(&DetourClipCursor),   g_slotClipCursor,   g_origClipCursor))   ++ok;
    if (PatchUser32StubSlot(u32, "ShowCursor",   reinterpret_cast<void*>(&DetourShowCursor),   g_slotShowCursor,   g_origShowCursor))   ++ok;
    g_log.Printf("cursor guard hooks active (%d/3)", ok);
}

void UninstallCursorGuardHooks() {
    auto restore = [](void**& slot, void* orig) {
        if (!slot || !orig) return;
        DWORD oldProt = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
            *slot = orig;
            DWORD tmp = 0;
            VirtualProtect(slot, sizeof(void*), oldProt, &tmp);
        }
        slot = nullptr;
    };
    restore(g_slotSetCursorPos, reinterpret_cast<void*>(g_origSetCursorPos));
    restore(g_slotClipCursor,   reinterpret_cast<void*>(g_origClipCursor));
    restore(g_slotShowCursor,   reinterpret_cast<void*>(g_origShowCursor));
}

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

// Smart TV filter:
//  - Excludes Rockstar 4K intro logo (3840x2160)
//  - Excludes square icons (512x512) and wide street billboards (2048x468, 512x256)
//  - When `onlyAudioTvs == true` (default): ONLY targets real 16:9 in-game TVs that have an
//    audio track (tracks >= 1), so billboards & silent background screens stay vanilla!
bool IsEligibleTvVideo(uint32_t w, uint32_t h, uint32_t numTracks) {
    if (w < 640 || h < 360) return false;
    if (w >= 3000) return false; // skip 4K Rockstar startup intro!
    double aspect = static_cast<double>(w) / static_cast<double>(h);
    if (aspect < 1.55 || aspect > 1.95) return false;
    if (g_state.onlyAudioTvs.load(std::memory_order_relaxed) && numTracks == 0) {
        return false;
    }
    return true;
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
    void* bink = nullptr;
    bool eligible = false;
    bool isNewestActive = false;
    uint64_t now = GetTickCount64();

    {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto it = g_sndWraps.find(bs);
        if (it != g_sndWraps.end()) {
            orig = it->second.origUnlock;
            buf = it->second.lastAddr;
            chans = it->second.chans;
            bink = it->second.bink;
            auto bi = g_binks.find(bink);
            if (bi != g_binks.end()) {
                eligible = IsEligibleTvVideo(bi->second.width, bi->second.height, bi->second.numTracks);
            }
            if (eligible) {
                // Only take/switch audio ownership inside Unlock (never in BinkOpen!), so preloaded
                // or probed clips CANNOT steal audio from the currently playing TV!
                if (!g_activeAudioBink || g_activeAudioBink == bink || (now - g_activeAudioLastTick) > 140) {
                    if (g_activeAudioBink != bink && g_state.debugLog.load()) {
                        g_log.Printf("audio: active TV bink -> %p (prev=%p, dt=%llu ms)",
                            bink, g_activeAudioBink,
                            static_cast<unsigned long long>(now - g_activeAudioLastTick));
                    }
                    g_activeAudioBink = bink;
                    g_activeAudioLastTick = now;
                    isNewestActive = true;
                }
            }
        }
    }

    if (eligible && buf && filled > 0 && g_state.streamToTv.load(std::memory_order_relaxed)) {
        g_state.lastTvAudioMs.store(now, std::memory_order_relaxed);
        if (isNewestActive && g_state.spatialAudio.load(std::memory_order_relaxed) && (chans == 1 || chans == 2)) {
            uint32_t frameBytes = chans * sizeof(int16_t);
            uint32_t numFrames = filled / frameBytes;
            g_audioRing.PullFrames(reinterpret_cast<int16_t*>(buf), numFrames, chans,
                                   g_state.volume.load(std::memory_order_relaxed));
        } else {
            // Always silence outgoing/secondary GTA TV clips or ads so vanilla TV audio NEVER bleeds through!
            std::memset(buf, 0, filled);
        }
    }

    return orig ? orig(bs, filled) : 0;
}

bool TrySwapTrackCallbacks(uint8_t* bs, SndTrackWrap& outWrap) {
    __try {
        uint32_t freq  = *reinterpret_cast<uint32_t*>(bs + 0x34);
        uint32_t chans = *reinterpret_cast<uint32_t*>(bs + 0x38);
        auto** pLock   = reinterpret_cast<BinkSndLockFn*>(bs + 0x178);
        auto** pUnlock = reinterpret_cast<BinkSndUnlockFn*>(bs + 0x180);
        if (!*pLock || !*pUnlock || *pLock == &WrappedSndLock) return false;
        outWrap.origLock = *pLock;
        outWrap.origUnlock = *pUnlock;
        outWrap.freq = freq;
        outWrap.chans = chans;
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

    bool eligible = IsEligibleTvVideo(hdr.width, hdr.height, hdr.numTracks);
    bool needWrap = false;
    bool fillAll = false;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        auto& st = g_binks[bink];
        st.width = hdr.width;
        st.height = hdr.height;
        st.numTracks = hdr.numTracks;
        st.isEligibleTv = eligible;
        if (!st.sndWrapped && hdr.numTracks > 0) {
            st.sndWrapped = true;
            needWrap = true;
        }
        if (eligible) {
            // Paint ALL double-buffer slots for the first 4 frames of every newly loaded TV clip/ad
            // so GTA VI's seamless playlist preload NEVER flashes a vanilla TV frame!
            if (st.framesPainted < 4) fillAll = true;
            ++st.framesPainted;
        }
    }
    if (needWrap) WrapSoundTracks(bink, hdr);
    if (!eligible) return;

    g_state.lastTvVideoMs.store(GetTickCount64(), std::memory_order_relaxed);
    if (g_frameStore.HasFrame()) {
        BlitFrameSafe(hdr, fillAll);
    }
}

void* DetourOpen(const void* name, const void* options, uint32_t flags) {
    void* bink = g_origOpen(name, options, flags);
    if (bink) {
        BinkHeaderSnap hdr = ReadBinkHeader(bink);
        if (hdr.valid) {
            bool elig = IsEligibleTvVideo(hdr.width, hdr.height, hdr.numTracks);
            {
                std::lock_guard<std::mutex> lock(g_mtx);
                auto& st = g_binks[bink];
                st.width = hdr.width;
                st.height = hdr.height;
                st.numTracks = hdr.numTracks;
                st.framesPainted = 0;
                st.isEligibleTv = elig;
                st.sndWrapped = true;
                // NOTE: Do NOT assign g_activeAudioBink here! GTA VI preloads/probes upcoming
                // TV clips while the current clip is still playing; ownership is managed strictly
                // in WrappedSndUnlock so audio NEVER drops out!
            }
            WrapSoundTracks(bink, hdr);
            if (g_state.debugLog.load() && hdr.width >= 640) {
                g_log.Printf("BinkOpen bink=%p %ux%u tracks=%u flags=0x%08X hdr=%u alpha=%u f38=0x%X elig=%d",
                    bink, hdr.width, hdr.height, hdr.numTracks, hdr.openFlags,
                    (hdr.openFlags >> 2) & 1u, (hdr.openFlags >> 20) & 1u, hdr.field38, elig ? 1 : 0);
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

    // Immediately pre-fill all buffers of a newly registered TV clip so frame 0 is NEVER vanilla GTA TV!
    BinkHeaderSnap hdr = ReadBinkHeader(bink);
    if (hdr.valid && IsEligibleTvVideo(hdr.width, hdr.height, hdr.numTracks)) {
        if (g_state.debugLog.load()) {
            g_log.Printf("RegisterBuffers bink=%p %ux%u flags=0x%08X hdr=%u alpha=%u A=%p H=%p",
                bink, hdr.width, hdr.height, hdr.openFlags,
                (hdr.openFlags >> 2) & 1u, (hdr.openFlags >> 20) & 1u,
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
        if (g_activeAudioBink == bink) {
            g_activeAudioBink = nullptr;
            g_activeAudioLastTick = 0;
        }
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
        g_state.onlyAudioTvs.store(toml.GetBool("only_audio_tvs", true));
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
    g_log.Printf("YuTV v%s starting (stream=%d, 3dAudio=%d, vol=%.0f%%, adblock=%d, onlyAudioTvs=%d)",
        yutv::kYuTvVersion, g_state.streamToTv.load(), g_state.spatialAudio.load(),
        g_state.volume.load() * 100.0f, g_state.adblockEnabled.load(), g_state.onlyAudioTvs.load());

    bool found = false;
    for (int i = 0; i < 600 && !g_stopping.load(); ++i) {
        if (yutv::FindBink2Module(g_bink)) { found = true; break; }
        Sleep(250);
    }
    if (!found) {
        g_log.Printf("ERROR: Bink2Scarlett.dll not found");
        return 0;
    }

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

    InstallCursorGuardHooks();

    g_mediaServer = std::make_unique<yutv::LocalMediaServer>();
    g_mediaServer->Start();

    g_capturer = std::make_unique<yutv::WindowVideoCapturer>(g_state, g_frameStore, g_log);
    g_capturer->Start();

    g_audioCap = std::make_unique<yutv::ProcessAudioCapture>(g_state, g_audioRing, g_log);
    g_audioCap->Start();

    g_ui = std::make_unique<yutv::YuTvWindow>(g_self, g_dir, g_state, *g_capturer, *g_mediaServer, g_log);
    g_ui->Start();

    // Wire native GTA VI bottom-right TV HUD prompts ([Tab] -5s, [Q] +5s, [F] Play/Pause, [V] YuTV Menu)
    yutv::NativeTvPrompts::Init(g_state, g_log, {
        [](int delta) { if (g_ui) g_ui->SeekVideo(delta); },
        []()          { if (g_ui) g_ui->TogglePlayPause(); },
        []()          { if (g_ui) g_ui->ToggleVisibility(); }
    });

    bool prevWinKey = false;
    bool prevTvKey = false;
    bool prevSeekBack = false;
    bool prevSeekFwd = false;
    bool prevPlayPause = false;
    while (!g_stopping.load()) {
        if (g_state.toggleWindowVk != 0) {
            bool down = (GetAsyncKeyState(g_state.toggleWindowVk) & 0x8000) != 0;
            if (down && !prevWinKey && g_ui) g_ui->ToggleVisibility();
            prevWinKey = down;
        }
        if (g_state.toggleTvVk != 0) {
            bool down = (GetAsyncKeyState(g_state.toggleTvVk) & 0x8000) != 0;
            if (down && !prevTvKey) {
                g_state.streamToTv.store(!g_state.streamToTv.load());
                if (g_ui) g_ui->NotifyStatusChanged();
            }
            prevTvKey = down;
        }
        // In-game couch media controls (only active while YuTV browser window is hidden & TV is on!)
        bool inGameTvActive = !g_state.uiVisible.load(std::memory_order_relaxed) &&
                              g_state.streamToTv.load(std::memory_order_relaxed) &&
                              (GetTickCount64() - g_state.lastTvVideoMs.load(std::memory_order_relaxed) < 3000);
        if (inGameTvActive && g_ui) {
            if (g_state.seekBackVk != 0) {
                bool down = (GetAsyncKeyState(g_state.seekBackVk) & 0x8000) != 0;
                if (down && !prevSeekBack) g_ui->SeekVideo(-5);
                prevSeekBack = down;
            }
            if (g_state.seekFwdVk != 0) {
                bool down = (GetAsyncKeyState(g_state.seekFwdVk) & 0x8000) != 0;
                if (down && !prevSeekFwd) g_ui->SeekVideo(5);
                prevSeekFwd = down;
            }
            if (g_state.playPauseVk != 0) {
                bool down = (GetAsyncKeyState(g_state.playPauseVk) & 0x8000) != 0;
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
        UninstallCursorGuardHooks();
        g_hooks.UninstallAll();
        g_log.Close();
    }
    return TRUE;
}
