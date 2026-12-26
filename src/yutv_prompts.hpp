#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <functional>
#include "yutv_frame.hpp"
#include "yutv_hook.hpp"

namespace yutv {

// Native GTA VI (Build 1.0.2.1 · VODKA / Larp / VISE) bottom-right HUD Prompt controller!
// Hooks HUD::_UI_PROMPT_IS_JUST_PRESSED (0x0450C9F0) and HUD::_UI_PROMPT_SET_VISIBLE (0x0450C140)
// strictly on GTA VI's main script thread (already holding the engine's prompt mutex 0x0AAD44E0).
// When the player looks at / watches an active YuTV television, registers 4 native GTA VI prompts
// directly into the TV HUD prompt panel:
//   - Seek -5s     [Tab]  (INPUT_FRONTEND_LB)
//   - Seek +5s     [Q]    (INPUT_FRONTEND_RB)
//   - Play / Pause [F]    (INPUT_FRONTEND_Y)
//   - YuTV Menu    [V]    (INPUT_FRONTEND_SELECT)
// Automatically syncs visibility 1:1 with the game's own TV prompts and verifies exact prologue
// bytes before patching so future game builds safely fall back to keyboard hotkeys without crashing.
class NativeTvPrompts {
public:
    struct Callbacks {
        std::function<void(int)> onSeek;
        std::function<void()>    onPlayPause;
        std::function<void()>    onToggleWindow;
    };

    static constexpr uintptr_t kRvaRegisterBegin     = 0x0451D0A0;
    static constexpr uintptr_t kRvaResolve           = 0x029E8D30;
    static constexpr uintptr_t kRvaSetControlAction  = 0x0450C860;
    static constexpr uintptr_t kRvaSetStandardMode   = 0x0450C2B0;
    static constexpr uintptr_t kRvaSetVisible        = 0x0450C140;
    static constexpr uintptr_t kRvaSetEnabled        = 0x0450C770;
    static constexpr uintptr_t kRvaEndRegistration   = 0x0450CB50;
    static constexpr uintptr_t kRvaDelete            = 0x0450CB80;
    static constexpr uintptr_t kRvaIsJustPressed     = 0x0450C9F0;
    static constexpr uintptr_t kRvaIsValid           = 0x0450C920;
    static constexpr uintptr_t kRvaSetAtString       = 0x056C6710;
    static constexpr uintptr_t kRvaRefreshText       = 0x0050AC40;

    // Verified JOAAT hashes present in GTA VI 1.0.2.1 control table
    static constexpr uint32_t kInputFrontendLB     = 0xE885EF16u; // [Tab]
    static constexpr uint32_t kInputFrontendRB     = 0x17BEC168u; // [Q]
    static constexpr uint32_t kInputFrontendY      = 0x7C0162C0u; // [F]
    static constexpr uint32_t kInputFrontendSelect = 0x171910DCu; // [V]
    static constexpr uint32_t kInputScriptLB       = 0xE624C062u;
    static constexpr uint32_t kInputScriptRB       = 0x91E9231Cu;
    static constexpr uint32_t kInputScriptRUp      = 0x771D6E13u;
    static constexpr uint32_t kInputScriptSelect   = 0xC8722109u;

    using RegisterBeginFn    = int32_t(*)();
    using ResolveFn          = uint8_t*(*)(int32_t);
    using SetControlActionFn = int32_t(*)(int32_t, uint32_t);
    using SetStandardModeFn  = void(*)(int32_t, int32_t);
    using SetVisibleFn       = void(*)(int32_t, uint8_t);
    using SetEnabledFn       = void(*)(int32_t, uint8_t);
    using EndRegistrationFn  = void(*)(int32_t);
    using DeleteFn           = void(*)(int32_t);
    using IsJustPressedFn    = uint8_t(*)(int32_t);
    using IsValidFn          = uint8_t(*)(int32_t);
    using SetAtStringFn      = uint8_t(*)(void*, const char*);
    using RefreshTextFn      = void(*)(void*, uint32_t);

    static bool Init(RuntimeState& state, Logger& log, Callbacks cb) {
        state_ = &state;
        log_   = &log;
        cb_    = std::move(cb);

        if (!state.nativePrompts.load()) {
            log.Printf("prompts: disabled by config");
            return false;
        }

        uintptr_t base = 0;
        size_t size = 0;
        if (!FindGameImage(base, size)) {
            log.Printf("prompts: GTA VI 1.0.2.1 main module signature not found (using keyboard hotkeys only)");
            return false;
        }

        gameBase_ = base;
        fnRegisterBegin_    = reinterpret_cast<RegisterBeginFn>(base + kRvaRegisterBegin);
        fnResolve_          = reinterpret_cast<ResolveFn>(base + kRvaResolve);
        fnSetControlAction_ = reinterpret_cast<SetControlActionFn>(base + kRvaSetControlAction);
        fnSetStandardMode_  = reinterpret_cast<SetStandardModeFn>(base + kRvaSetStandardMode);
        fnSetEnabled_       = reinterpret_cast<SetEnabledFn>(base + kRvaSetEnabled);
        fnEndRegistration_  = reinterpret_cast<EndRegistrationFn>(base + kRvaEndRegistration);
        fnDelete_           = reinterpret_cast<DeleteFn>(base + kRvaDelete);
        fnIsValid_          = reinterpret_cast<IsValidFn>(base + kRvaIsValid);
        fnSetAtString_      = reinterpret_cast<SetAtStringFn>(base + kRvaSetAtString);
        fnRefreshText_      = reinterpret_cast<RefreshTextFn>(base + kRvaRefreshText);

        if (!hooks_.Init(base, static_cast<uint32_t>(size))) {
            log.Printf("prompts: failed to allocate near hook slab");
            return false;
        }

        static const uint8_t kSigPressed[11] = { 0x56,0x57,0x48,0x83,0xEC,0x28,0xE8,0x35,0xC3,0x4D,0xFE };
        static const uint8_t kSigVisible[12] = { 0x53,0x48,0x83,0xEC,0x20,0x89,0xD3,0xE8,0xE4,0xCB,0x4D,0xFE };

        int ok = 0;
        if (hooks_.Install(base + kRvaIsJustPressed, kSigPressed, sizeof(kSigPressed), 6,
                           &DetourIsJustPressed, &origIsJustPressed_, &log, "PromptIsJustPressed")) ++ok;
        if (hooks_.Install(base + kRvaSetVisible, kSigVisible, sizeof(kSigVisible), 7,
                           &DetourSetVisible, &origSetVisible_, &log, "PromptSetVisible")) ++ok;

        active_.store(ok == 2);
        log.Printf("prompts: native GTA VI TV prompts active (%d/2, gameBase=0x%llX)",
                   ok, static_cast<unsigned long long>(base));
        return ok == 2;
    }

    static void Shutdown() {
        active_.store(false);
        hooks_.UninstallAll();
        for (int i = 0; i < 4; ++i) ourHandles_[i] = 0;
    }

private:
    static bool VerifySigSafe(uintptr_t addr, const uint8_t* sig, size_t len) {
        __try {
            return std::memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static bool FindGameImage(uintptr_t& outBase, size_t& outSize) {
        HMODULE mods[1024];
        DWORD needed = 0;
        if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) return false;
        DWORD count = needed / sizeof(HMODULE);
        static const uint8_t kSigPressed[11] = { 0x56,0x57,0x48,0x83,0xEC,0x28,0xE8,0x35,0xC3,0x4D,0xFE };

        for (DWORD i = 0; i < count; ++i) {
            MODULEINFO mi{};
            if (!GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof(mi))) continue;
            if (mi.SizeOfImage < 0x05000000) continue;
            auto base = reinterpret_cast<uintptr_t>(mi.lpBaseOfDll);
            if (VerifySigSafe(base + kRvaIsJustPressed, kSigPressed, sizeof(kSigPressed))) {
                outBase = base;
                outSize = mi.SizeOfImage;
                return true;
            }
        }
        return false;
    }

    static bool ReadAtStringSafe(const uint8_t* obj, char* outBuf, size_t outCap) {
        if (!obj || !outBuf || outCap < 2) return false;
        outBuf[0] = '\0';
        __try {
            const uint8_t* s = obj + 0xB50;
            const char* src = nullptr;
            size_t len = 0;
            int8_t flag = static_cast<int8_t>(s[0x0F]);
            if (flag < 0) {
                src = reinterpret_cast<const char*>(s);
                len = static_cast<size_t>(flag & 0x7F);
                if (len > 15) len = 15;
            } else {
                src = *reinterpret_cast<const char* const*>(s);
                len = *reinterpret_cast<const uint16_t*>(s + 0x08);
            }
            if (!src || len == 0) return false;
            if (len >= outCap) len = outCap - 1;
            std::memcpy(outBuf, src, len);
            outBuf[len] = '\0';
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            outBuf[0] = '\0';
            return false;
        }
    }

    static void ReadPromptMetaSafe(const uint8_t* obj, uint32_t& typeMask, uint32_t& priority, uint32_t& groupTag) {
        __try {
            typeMask = *reinterpret_cast<const uint32_t*>(obj + 0xC60);
            priority = *reinterpret_cast<const uint32_t*>(obj + 0xB8);
            groupTag = *reinterpret_cast<const uint32_t*>(obj + 0xD0);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void ApplyRawTextSafe(uint8_t* obj, const char* utf8) {
        if (!obj || !utf8 || !fnSetAtString_ || !fnRefreshText_) return;
        __try {
            if (fnSetAtString_(obj + 0xB50, utf8)) {
                obj[0x124] |= 2;
            }
            fnRefreshText_(obj, 0);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void ApplyMetaSafe(uint8_t* obj, uint32_t typeMask, uint32_t priority, uint32_t groupTag) {
        if (!obj) return;
        __try {
            if (typeMask != 0) *reinterpret_cast<uint32_t*>(obj + 0xC60) = typeMask;
            *reinterpret_cast<uint32_t*>(obj + 0xB8) = priority;
            if (groupTag != 0) *reinterpret_cast<uint32_t*>(obj + 0xD0) = groupTag;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static bool ContainsInsensitiveAscii(const char* hay, const char* needle) {
        if (!hay || !needle) return false;
        size_t nlen = std::strlen(needle);
        if (nlen == 0) return false;
        for (const char* p = hay; *p; ++p) {
            size_t i = 0;
            while (i < nlen && p[i]) {
                unsigned char a = static_cast<unsigned char>(p[i]);
                unsigned char b = static_cast<unsigned char>(needle[i]);
                if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a + 32);
                if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b + 32);
                if (a != b) break;
                ++i;
            }
            if (i == nlen) return true;
        }
        return false;
    }

    // Detects GTA VI's TV control prompts across Russian, English, Spanish, German, French, etc.
    static bool IsTvControlPromptText(const char* utf8) {
        if (!utf8 || !utf8[0]) return false;
        // Russian UTF-8 keywords (both upper and lower)
        if (std::strstr(utf8, "\xD0\x9A\xD0\x90\xD0\x9D\xD0\x90\xD0\x9B") || // КАНАЛ
            std::strstr(utf8, "\xD0\xBA\xD0\xB0\xD0\xBD\xD0\xB0\xD0\xBB") || // канал
            std::strstr(utf8, "\xD0\x93\xD0\xA0\xD0\x9E\xD0\x9C\xD0\x9A") || // ГРОМК
            std::strstr(utf8, "\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBC\xD0\xBA") || // громк
            std::strstr(utf8, "\xD0\xA2\xD0\x95\xD0\x9B\xD0\x95\xD0\x92\xD0\x98\xD0\x97") || // ТЕЛЕВИЗ
            std::strstr(utf8, "\xD1\x82\xD0\xB5\xD0\xBB\xD0\xB5\xD0\xB2\xD0\xB8\xD0\xB7")) { // телевиз
            return true;
        }
        // Latin languages (EN/ES/DE/FR/IT/PT)
        if (ContainsInsensitiveAscii(utf8, "channel") ||
            ContainsInsensitiveAscii(utf8, "volume")  ||
            ContainsInsensitiveAscii(utf8, "canal")   ||
            ContainsInsensitiveAscii(utf8, "kanal")   ||
            ContainsInsensitiveAscii(utf8, "lautst")  ||
            ContainsInsensitiveAscii(utf8, "volumen") ||
            ContainsInsensitiveAscii(utf8, "cha\xC3\xAEne") ||
            ContainsInsensitiveAscii(utf8, "chaine")) {
            return true;
        }
        return false;
    }

    static bool IsOurHandle(int32_t h) {
        if (h == 0) return false;
        for (int i = 0; i < 4; ++i) {
            if (ourHandles_[i] == h) return true;
        }
        return false;
    }

    static const char* PromptLabel(int idx, bool ru) {
        if (ru) {
            switch (idx) {
                case 0: return "\xD0\x9F\xD0\x95\xD0\xA0\xD0\x95\xD0\x9C\xD0\x9E\xD0\xA2\xD0\x9A\xD0\x90 -5\xD0\xA1"; // ПЕРЕМОТКА -5С
                case 1: return "\xD0\x9F\xD0\x95\xD0\xA0\xD0\x95\xD0\x9C\xD0\x9E\xD0\xA2\xD0\x9A\xD0\x90 +5\xD0\xA1"; // ПЕРЕМОТКА +5С
                case 2: return "\xD0\x9F\xD0\x90\xD0\xA3\xD0\x97\xD0\x90 / \xD0\x9F\xD0\x9B\xD0\x95\xD0\x99"; // ПАУЗА / ПЛЕЙ
                case 3: return "\xD0\x9C\xD0\x95\xD0\x9D\xD0\xAE YUTV"; // МЕНЮ YUTV
            }
        } else {
            switch (idx) {
                case 0: return "SEEK -5S";
                case 1: return "SEEK +5S";
                case 2: return "PLAY / PAUSE";
                case 3: return "YUTV MENU";
            }
        }
        return "";
    }

    static void SetAllOursVisible(bool vis) {
        for (int i = 0; i < 4; ++i) {
            int32_t h = ourHandles_[i];
            if (h != 0 && fnIsValid_ && fnIsValid_(h)) {
                if (origSetVisible_) origSetVisible_(h, vis ? 1 : 0);
                if (fnSetEnabled_)   fnSetEnabled_(h, vis ? 1 : 0);
            }
        }
        oursVisible_ = vis;
    }

    static void EnsureOurPrompts(bool ru) {
        static const uint32_t kPrimary[4]  = { kInputFrontendLB, kInputFrontendRB, kInputFrontendY, kInputFrontendSelect };
        static const uint32_t kFallback[4] = { kInputScriptLB,   kInputScriptRB,   kInputScriptRUp, kInputScriptSelect };

        bool langChanged = (lastLangRu_ != (ru ? 1 : 0));
        for (int i = 0; i < 4; ++i) {
            int32_t h = ourHandles_[i];
            bool alive = (h != 0 && fnIsValid_ && fnIsValid_(h) != 0);
            if (!alive) {
                h = fnRegisterBegin_ ? fnRegisterBegin_() : 0;
                if (h == 0) continue;
                int32_t slot = fnSetControlAction_ ? fnSetControlAction_(h, kPrimary[i]) : 4;
                if (slot >= 4 && fnSetControlAction_) {
                    slot = fnSetControlAction_(h, kFallback[i]);
                }
                if (fnSetStandardMode_) fnSetStandardMode_(h, 0);
                if (uint8_t* obj = fnResolve_ ? fnResolve_(h) : nullptr) {
                    ApplyMetaSafe(obj, tvTypeMask_, tvPriority_, tvGroupTag_);
                    ApplyRawTextSafe(obj, PromptLabel(i, ru));
                }
                if (fnEndRegistration_) fnEndRegistration_(h);
                if (origSetVisible_) origSetVisible_(h, 1);
                if (fnSetEnabled_)   fnSetEnabled_(h, 1);
                ourHandles_[i] = h;
                if (log_ && state_ && state_->debugLog.load()) {
                    log_->Printf("prompts: created YuTV prompt[%d] handle=0x%X slot=%d grp=0x%X type=0x%X",
                        i, static_cast<unsigned>(h), slot, tvGroupTag_, tvTypeMask_);
                }
            } else if (langChanged) {
                if (uint8_t* obj = fnResolve_ ? fnResolve_(h) : nullptr) {
                    ApplyRawTextSafe(obj, PromptLabel(i, ru));
                }
            }
        }
        lastLangRu_ = ru ? 1 : 0;
    }

    static void TickPrompts(uint64_t now, bool tvRunning) {
        if (now - lastTickMs_ < 16) return;
        lastTickMs_ = now;
        bool shouldShow = tvRunning &&
                          (now - tvLastPollMs_ < 600) &&
                          state_->streamToTv.load(std::memory_order_relaxed) &&
                          !state_->uiVisible.load(std::memory_order_relaxed);
        if (shouldShow) {
            EnsureOurPrompts(state_->langRu.load(std::memory_order_relaxed));
            if (!oursVisible_) SetAllOursVisible(true);

            if (ourHandles_[0] && origIsJustPressed_(ourHandles_[0])) {
                if (cb_.onSeek) cb_.onSeek(-5);
            }
            if (ourHandles_[1] && origIsJustPressed_(ourHandles_[1])) {
                if (cb_.onSeek) cb_.onSeek(5);
            }
            if (ourHandles_[2] && origIsJustPressed_(ourHandles_[2])) {
                if (cb_.onPlayPause) cb_.onPlayPause();
            }
            if (ourHandles_[3] && origIsJustPressed_(ourHandles_[3])) {
                if (cb_.onToggleWindow) cb_.onToggleWindow();
            }
        } else if (oursVisible_) {
            SetAllOursVisible(false);
        }
    }

    static void DetourSetVisible(int32_t handle, uint8_t vis) {
        if (origSetVisible_) origSetVisible_(handle, vis);
        if (!active_.load(std::memory_order_relaxed) || !state_ || inHook_) return;
        if (IsOurHandle(handle)) return;

        inHook_ = true;
        uint64_t now = GetTickCount64();
        bool tvRunning = (now - state_->lastTvVideoMs.load(std::memory_order_relaxed) < 2500);

        if (handle == tvAnchorHandle_ && tvAnchorHandle_ != 0) {
            if (vis != 0 && tvRunning) {
                tvLastPollMs_ = now;
                TickPrompts(now, tvRunning);
            } else if (oursVisible_) {
                SetAllOursVisible(false);
            }
        } else if (vis != 0 && tvRunning && fnResolve_) {
            if (uint8_t* obj = fnResolve_(handle)) {
                char txt[96];
                if (ReadAtStringSafe(obj, txt, sizeof(txt)) && IsTvControlPromptText(txt)) {
                    tvAnchorHandle_ = handle;
                    ReadPromptMetaSafe(obj, tvTypeMask_, tvPriority_, tvGroupTag_);
                    tvLastPollMs_ = now;
                    TickPrompts(now, tvRunning);
                }
            }
        }
        inHook_ = false;
    }

    static uint8_t DetourIsJustPressed(int32_t handle) {
        uint8_t res = origIsJustPressed_ ? origIsJustPressed_(handle) : 0;
        if (!active_.load(std::memory_order_relaxed) || !state_ || inHook_) return res;
        if (IsOurHandle(handle)) return res;

        inHook_ = true;
        uint64_t now = GetTickCount64();
        bool tvRunning = (now - state_->lastTvVideoMs.load(std::memory_order_relaxed) < 2500);

        if (tvRunning && fnResolve_) {
            if (handle == tvAnchorHandle_ && tvAnchorHandle_ != 0) {
                tvLastPollMs_ = now;
            } else if (uint8_t* obj = fnResolve_(handle)) {
                char txt[96];
                if (ReadAtStringSafe(obj, txt, sizeof(txt)) && IsTvControlPromptText(txt)) {
                    if (tvAnchorHandle_ != handle && log_ && state_->debugLog.load()) {
                        log_->Printf("prompts: detected TV anchor handle=0x%X text='%s'",
                            static_cast<unsigned>(handle), txt);
                    }
                    tvAnchorHandle_ = handle;
                    ReadPromptMetaSafe(obj, tvTypeMask_, tvPriority_, tvGroupTag_);
                    tvLastPollMs_ = now;
                }
            }
        }

        TickPrompts(now, tvRunning);

        inHook_ = false;
        return res;
    }

    static inline RuntimeState* state_ = nullptr;
    static inline Logger* log_ = nullptr;
    static inline Callbacks cb_{};
    static inline HookManager hooks_{};
    static inline std::atomic<bool> active_{false};
    static inline uintptr_t gameBase_ = 0;

    static inline RegisterBeginFn    fnRegisterBegin_ = nullptr;
    static inline ResolveFn          fnResolve_ = nullptr;
    static inline SetControlActionFn fnSetControlAction_ = nullptr;
    static inline SetStandardModeFn  fnSetStandardMode_ = nullptr;
    static inline SetEnabledFn       fnSetEnabled_ = nullptr;
    static inline EndRegistrationFn  fnEndRegistration_ = nullptr;
    static inline DeleteFn           fnDelete_ = nullptr;
    static inline IsValidFn          fnIsValid_ = nullptr;
    static inline SetAtStringFn      fnSetAtString_ = nullptr;
    static inline RefreshTextFn      fnRefreshText_ = nullptr;

    static inline IsJustPressedFn origIsJustPressed_ = nullptr;
    static inline SetVisibleFn    origSetVisible_ = nullptr;

    static inline thread_local bool inHook_ = false;
    static inline int32_t  tvAnchorHandle_ = 0;
    static inline uint32_t tvTypeMask_ = 0;
    static inline uint32_t tvPriority_ = 0;
    static inline uint32_t tvGroupTag_ = 0;
    static inline uint64_t tvLastPollMs_ = 0;
    static inline uint64_t lastTickMs_ = 0;
    static inline int32_t  ourHandles_[4] = { 0, 0, 0, 0 };
    static inline bool     oursVisible_ = false;
    static inline int      lastLangRu_ = -1;
};

} // namespace yutv
