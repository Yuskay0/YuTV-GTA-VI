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
#include "yutv_input_guard.hpp"

namespace yutv {

// Native GTA VI (Build 1.0.2.1 · VODKA / Larp / VISE) bottom-right HUD Prompt controller!
// Hooks PromptMgr::ProcessPrompts (RVA 0x006F9820), scans the LIVE master prompt list at
// mgr + 0x118 (count +0x120) and active bottom-right group title at mgr + 0xD70 (activeGroupId
// at mgr + 0x200, hasActive at mgr + 0xF20).
// When the player looks at / watches an active YuTV television, registers 3 native GTA VI
// PromptObj instances directly into PromptMgr:
//   - Seek -5s     [Tab]  (INPUT_FRONTEND_LB)
//   - Seek +5s     [Q]    (INPUT_FRONTEND_RB)
//   - Play / Pause [F]    (INPUT_FRONTEND_Y)
// Opening / hiding the YuTV window stays exclusively on F11 (so [V] remains GTA VI camera switch).
class NativeTvPrompts {
public:
    static constexpr int kPromptCount = 3;

    struct Callbacks {
        std::function<void(int)> onSeek;
        std::function<void()>    onPlayPause;
    };

    static constexpr uint32_t kExpectedImageSize = 0x0B06D000u;
    static constexpr uint32_t kExpectedTimestamp = 0x6AF783D4u;

    // Verified RVAs in game_scarlett_master.exe (Build 1.0.2.1)
    static constexpr uintptr_t kRvaProcessPrompts   = 0x006F9820; // void(PromptMgr* mgr)
    static constexpr uintptr_t kRvaRegisterPrompt   = 0x0050A080; // void(PromptMgr* mgr, PromptObj* obj)
    static constexpr uintptr_t kRvaAllocMem         = 0x04F97130; // void*(size_t bytes)
    static constexpr uintptr_t kRvaInitPromptParams = 0x05A74910; // void(void* initBuf)
    static constexpr uintptr_t kRvaPromptCtor       = 0x0050ADA0; // void(PromptObj* obj, void* initBuf)
    static constexpr uintptr_t kRvaInitBufCleanup50 = 0x050CB0E0; // void(void* p50, void* tmp)
    static constexpr uintptr_t kRvaSetAttrBit       = 0x00508870; // void(PromptObj* obj, uint32_t bit, uint8_t val)
    static constexpr uintptr_t kRvaControlTable     = 0x0AB77B90; // global ControlActionHashTable
    static constexpr uintptr_t kRvaLookupControl    = 0x00B1B050; // void(void* tbl, ControlEntry* out, uint32_t hash)
    static constexpr uintptr_t kRvaPromptSetControl = 0x00508D50; // int32_t(PromptObj* obj, uint16_t idx, uint8_t type)
    static constexpr uintptr_t kRvaSetStandardMode  = 0x00509FF0; // void(PromptObj* obj, int32_t releaseMode)
    static constexpr uintptr_t kRvaSetAtString      = 0x056C6710; // uint8_t(void* atStringPtr, const char* utf8)
    static constexpr uintptr_t kRvaSetSubTitle      = 0x022DD2C0; // void(PromptObj* obj, const char* utf8)
    static constexpr uintptr_t kRvaRefreshText      = 0x0050AC40; // void(PromptObj* obj, uint32_t zero)

    // Verified JOAAT hashes in GTA VI 1.0.2.1
    static constexpr uint32_t kInputFrontendLB     = 0xE885EF16u; // [Tab]
    static constexpr uint32_t kInputFrontendRB     = 0x17BEC168u; // [Q]
    static constexpr uint32_t kInputFrontendY      = 0x7C0162C0u; // [F]
    static constexpr uint32_t kInputFrontendSelect = 0x171910DCu; // [V]
    static constexpr uint32_t kInputScriptLB       = 0xE624C062u;
    static constexpr uint32_t kInputScriptRB       = 0x91E9231Cu;
    static constexpr uint32_t kInputScriptRUp      = 0x771D6E13u;
    static constexpr uint32_t kInputScriptSelect   = 0xC8722109u;

    struct ControlEntry {
        uint16_t idx;
        uint8_t  type;
        uint8_t  pad;
    };

    using ProcessPromptsFn   = void(*)(uint8_t* mgr);
    using RegisterPromptFn   = void(*)(uint8_t* mgr, uint8_t* obj);
    using AllocMemFn         = uint8_t*(*)(size_t bytes);
    using InitParamsFn       = void(*)(void* initBuf);
    using PromptCtorFn       = void(*)(uint8_t* obj, void* initBuf);
    using Cleanup50Fn        = void(*)(void* p50, void* tmp);
    using SetAttrBitFn       = void(*)(uint8_t* obj, uint32_t bit, uint8_t val);
    using LookupControlFn    = void(*)(void* table, ControlEntry* out, uint32_t hash);
    using PromptSetControlFn = int32_t(*)(uint8_t* obj, uint16_t idx, uint8_t type);
    using SetStandardModeFn  = void(*)(uint8_t* obj, int32_t releaseMode);
    using SetAtStringFn      = uint8_t(*)(void* atStr, const char* utf8);
    using SetSubTitleFn      = void(*)(uint8_t* obj, const char* utf8);
    using RefreshTextFn      = void(*)(uint8_t* obj, uint32_t zero);

    static bool Init(RuntimeState& state, Logger& log, Callbacks cb) {
        state_ = &state;
        log_   = &log;
        cb_    = std::move(cb);

        if (!state.nativePrompts.load()) {
            log.Printf("prompts: disabled by config");
            return false;
        }

        uintptr_t base = 0;
        uint32_t size = 0;
        if (!FindGameImage(base, size)) {
            log.Printf("prompts: GTA VI 1.0.2.1 main module not found (using keyboard hotkeys only)");
            return false;
        }

        gameBase_          = base;
        fnRegisterPrompt_  = reinterpret_cast<RegisterPromptFn>(base + kRvaRegisterPrompt);
        fnAllocMem_        = reinterpret_cast<AllocMemFn>(base + kRvaAllocMem);
        fnInitParams_      = reinterpret_cast<InitParamsFn>(base + kRvaInitPromptParams);
        fnPromptCtor_      = reinterpret_cast<PromptCtorFn>(base + kRvaPromptCtor);
        fnCleanup50_       = reinterpret_cast<Cleanup50Fn>(base + kRvaInitBufCleanup50);
        fnSetAttrBit_      = reinterpret_cast<SetAttrBitFn>(base + kRvaSetAttrBit);
        controlTable_      = reinterpret_cast<void*>(base + kRvaControlTable);
        fnLookupControl_   = reinterpret_cast<LookupControlFn>(base + kRvaLookupControl);
        fnPromptSetControl_= reinterpret_cast<PromptSetControlFn>(base + kRvaPromptSetControl);
        fnSetStandardMode_ = reinterpret_cast<SetStandardModeFn>(base + kRvaSetStandardMode);
        fnSetAtString_     = reinterpret_cast<SetAtStringFn>(base + kRvaSetAtString);
        fnSetSubTitle_     = reinterpret_cast<SetSubTitleFn>(base + kRvaSetSubTitle);
        fnRefreshText_     = reinterpret_cast<RefreshTextFn>(base + kRvaRefreshText);

        if (!hooks_.Init(base, size)) {
            log.Printf("prompts: near-memory slab alloc failed");
            return false;
        }

        static const uint8_t kSigProcess[10] = { 0x56,0x57,0x53,0x48,0x83,0xEC,0x50,0x48,0x8D,0xB9 };
        if (!hooks_.Install(base + kRvaProcessPrompts, kSigProcess, sizeof(kSigProcess), 7,
                            &DetourProcessPrompts, &origProcessPrompts_, &log, "PromptMgr::ProcessPrompts")) {
            return false;
        }

        active_.store(true);
        log.Printf("prompts: native GTA VI PromptMgr hook active (gameBase=0x%llX)",
                   static_cast<unsigned long long>(base));
        return true;
    }

    static void Shutdown() {
        active_.store(false);
        hooks_.UninstallAll();
        for (int i = 0; i < kPromptCount; ++i) ourObjs_[i] = nullptr;
    }

private:
    static bool CheckPeHeaderSafe(HMODULE mod, uint32_t& outSize, uint32_t& outTimestamp) {
        __try {
            auto* base = reinterpret_cast<const uint8_t*>(mod);
            auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
            if (dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000) return false;
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
            if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
            outSize = nt->OptionalHeader.SizeOfImage;
            outTimestamp = nt->FileHeader.TimeDateStamp;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static bool VerifySigSafe(uintptr_t addr, const uint8_t* sig, size_t len) {
        __try {
            return std::memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static bool FindGameImage(uintptr_t& outBase, uint32_t& outSize) {
        HMODULE mods[1024];
        DWORD needed = 0;
        if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) return false;
        DWORD count = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
        static const uint8_t kSigProcess[10] = { 0x56,0x57,0x53,0x48,0x83,0xEC,0x50,0x48,0x8D,0xB9 };

        for (DWORD i = 0; i < count; ++i) {
            uint32_t sz = 0, ts = 0;
            if (!CheckPeHeaderSafe(mods[i], sz, ts)) continue;
            if (sz != kExpectedImageSize && sz < 0x05000000u) continue;
            auto base = reinterpret_cast<uintptr_t>(mods[i]);
            if (VerifySigSafe(base + kRvaProcessPrompts, kSigProcess, sizeof(kSigProcess))) {
                outBase = base;
                outSize = sz;
                return true;
            }
        }
        return false;
    }

    static bool ReadAtStringAtSafe(const uint8_t* obj, size_t offset, char* outBuf, size_t outCap) {
        if (!obj || !outBuf || outCap < 2) return false;
        outBuf[0] = '\0';
        __try {
            const uint8_t* s = obj + offset;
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

    static void Utf8ToLower(const char* src, char* dst, size_t cap) {
        if (!dst || cap == 0) return;
        dst[0] = '\0';
        if (!src) return;
        size_t o = 0;
        for (size_t i = 0; src[i] && o + 2 < cap; ) {
            uint8_t c = static_cast<uint8_t>(src[i]);
            if (c >= 'A' && c <= 'Z') {
                dst[o++] = static_cast<char>(c + 32);
                ++i;
            } else if (c == 0xD0 && src[i + 1]) {
                uint8_t c2 = static_cast<uint8_t>(src[i + 1]);
                if (c2 >= 0x90 && c2 <= 0x9F) {
                    // А..П -> а..п (D0 B0..BF)
                    dst[o++] = static_cast<char>(0xD0);
                    dst[o++] = static_cast<char>(c2 + 0x20);
                } else if (c2 >= 0xA0 && c2 <= 0xAF) {
                    // Р..Я -> р..я (D1 80..8F)
                    dst[o++] = static_cast<char>(0xD1);
                    dst[o++] = static_cast<char>(c2 - 0x20);
                } else if (c2 == 0x81) {
                    // Ё -> ё (D1 91)
                    dst[o++] = static_cast<char>(0xD1);
                    dst[o++] = static_cast<char>(0x91);
                } else {
                    dst[o++] = static_cast<char>(c);
                    dst[o++] = static_cast<char>(c2);
                }
                i += 2;
            } else {
                dst[o++] = static_cast<char>(c);
                ++i;
            }
        }
        dst[o] = '\0';
    }

    static bool IsTvPromptText(const char* utf8) {
        if (!utf8 || !utf8[0]) return false;
        char low[160] = {};
        Utf8ToLower(utf8, low, sizeof(low));
        // Russian (lowercase UTF-8): "телевиз", "канал", "громк"
        if (std::strstr(low, "\xD1\x82\xD0\xB5\xD0\xBB\xD0\xB5\xD0\xB2\xD0\xB8\xD0\xB7") ||
            std::strstr(low, "\xD0\xBA\xD0\xB0\xD0\xBD\xD0\xB0\xD0\xBB") ||
            std::strstr(low, "\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBC\xD0\xBA")) {
            return true;
        }
        // English & major European localizations
        if (std::strstr(low, "television") ||
            std::strstr(low, "tv (") ||
            std::strstr(low, "channel") ||
            std::strstr(low, "volume")  ||
            std::strstr(low, "canal")   ||
            std::strstr(low, "kanal")   ||
            std::strstr(low, "fernseh") ||
            std::strstr(low, "lautst")  ||
            std::strstr(low, "volumen") ||
            std::strstr(low, "cha\xC3\xAEne") ||
            std::strstr(low, "chaine") ||
            std::strstr(low, "t\xC3\xA9l\xC3\xA9")) {
            return true;
        }
        return false;
    }

    static bool IsOurObj(const uint8_t* obj) {
        if (!obj) return false;
        for (int i = 0; i < kPromptCount; ++i) {
            if (ourObjs_[i] == obj) return true;
        }
        return false;
    }

    static const char* PromptLabel(int idx, bool ru) {
        if (ru) {
            switch (idx) {
                case 0: return "\xD0\x9F\xD0\xB5\xD1\x80\xD0\xB5\xD0\xBC\xD0\xBE\xD1\x82\xD0\xBA\xD0\xB0 -5\xD1\x81";
                case 1: return "\xD0\x9F\xD0\xB5\xD1\x80\xD0\xB5\xD0\xBC\xD0\xBE\xD1\x82\xD0\xBA\xD0\xB0 +5\xD1\x81";
                case 2: return "\xD0\x9F\xD0\xB0\xD1\x83\xD0\xB7\xD0\xB0 / \xD0\x9F\xD0\xBB\xD0\xB5\xD0\xB9";
            }
        } else {
            switch (idx) {
                case 0: return "Seek -5s";
                case 1: return "Seek +5s";
                case 2: return "Play / Pause";
            }
        }
        return "";
    }

    struct TvScanResult {
        bool     found = false;
        uint32_t totalCount = 0;
        uint32_t activeGroupId = 0;
        uint32_t typeMask = 0;
        uint32_t priority = 0;
        uint32_t groupTag = 0;
        uint32_t groupIdOffset = 0;
        uint64_t flags0 = 0;
        char     sampleText[96] = {};
        char     groupTitle[96] = {};
    };

    // Scan PromptMgr's LIVE master prompt array at mgr + 0x118 (count +0x120) and active group title at mgr + 0xD70
    static TvScanResult ScanPromptMgrSafe(uint8_t* mgr, bool dumpVisible) {
        TvScanResult out{};
        __try {
            uint32_t activeGrp = *reinterpret_cast<uint32_t*>(mgr + 0x200);
            uint8_t  hasActive = *reinterpret_cast<uint8_t*>(mgr + 0xF20);
            out.activeGroupId  = hasActive ? activeGrp : 0;

            char activeTitle[96] = {};
            if (hasActive && activeGrp != 0) {
                ReadAtStringAtSafe(mgr, 0xD70, activeTitle, sizeof(activeTitle));
                strncpy_s(out.groupTitle, sizeof(out.groupTitle), activeTitle, _TRUNCATE);
            }

            uint8_t** list = *reinterpret_cast<uint8_t***>(mgr + 0x118);
            uint16_t count = *reinterpret_cast<uint16_t*>(mgr + 0x120);
            out.totalCount = count;

            if (dumpVisible && log_) {
                log_->Printf("prompts[mgr]: liveCount=%u hasActive=%u activeGrp=0x%X activeTitle='%s'",
                    static_cast<unsigned>(count), static_cast<unsigned>(hasActive),
                    activeGrp, activeTitle);
            }

            // Only attach into an ACTIVE TV prompt group (hasActive==1, activeGrp!=0, e.g. 0x14253E66)
            // so we appear cleanly inside the bottom-right TV panel ("Смотреть/Каналы/Громкость/Выйти")
            // and never clutter the screen while merely walking past a TV ("[RMB] Телевизор").
            if (!hasActive || activeGrp == 0) return out;

            bool titleIsTv = IsTvPromptText(activeTitle);
            out.groupIdOffset = 0xC48; // Verified from HUD::_UI_PROMPT_SET_GROUP (0x22D60E0)
            out.typeMask      = 0x20020u;
            out.priority      = 2000u;

            if (!list || count == 0 || count > 2048) {
                out.found = titleIsTv;
                return out;
            }

            bool foundSample = false;
            for (uint16_t i = 0; i < count; ++i) {
                uint8_t* obj = list[i];
                if (!obj || IsOurObj(obj)) continue;
                uint64_t flags = *reinterpret_cast<uint64_t*>(obj + 0xC0);
                if ((flags & 3u) != 3u) continue;
                uint32_t objGrp = *reinterpret_cast<uint32_t*>(obj + 0xC48);
                if (objGrp != activeGrp) continue;

                char txt[96] = {};
                ReadAtStringAtSafe(obj, 0xB50, txt, sizeof(txt));
                uint32_t tm = *reinterpret_cast<uint32_t*>(obj + 0xC60);
                uint32_t pr = *reinterpret_cast<uint32_t*>(obj + 0xB8);
                uint32_t gt = *reinterpret_cast<uint32_t*>(obj + 0xD0);

                if (dumpVisible && log_) {
                    log_->Printf("prompts[live %u/%u]: txt='%s' flags=0x%llX tm=0x%X pr=%u gt=0x%X grp=0x%X",
                        static_cast<unsigned>(i), static_cast<unsigned>(count),
                        txt, static_cast<unsigned long long>(flags), tm, pr, gt, objGrp);
                }

                if (titleIsTv || IsTvPromptText(txt)) {
                    out.found = true;
                    // Prefer a standard single-press vanilla TV prompt (without 0x800 multi-axis / 0x20000 hold bits)
                    bool isStandard = ((flags & 0x20800ULL) == 0);
                    if (!foundSample || isStandard) {
                        out.typeMask = tm;
                        out.priority = pr;
                        out.groupTag = gt;
                        out.flags0   = flags;
                        strncpy_s(out.sampleText, sizeof(out.sampleText), txt, _TRUNCATE);
                        foundSample  = true;
                    }
                }
            }
            if (titleIsTv) out.found = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return out;
    }

    static uint8_t* CreateNativePromptSafe(uint8_t* mgr, uint32_t primaryHash, uint32_t fallbackHash,
                                           const char* labelUtf8, const TvScanResult& meta) {
        uint8_t* obj = nullptr;
        __try {
            obj = fnAllocMem_(0xD00);
            if (!obj) return nullptr;

            alignas(16) uint8_t initBuf[0xC0] = {};
            fnInitParams_(initBuf);
            fnPromptCtor_(obj, initBuf);

            void* p50 = *reinterpret_cast<void**>(initBuf + 0x50);
            if (p50) {
                uint64_t tmp = 0;
                fnCleanup50_(p50, &tmp);
            }
            void* p00 = *reinterpret_cast<void**>(initBuf + 0x00);
            if (p00) {
                auto* ref = reinterpret_cast<volatile LONG*>(reinterpret_cast<uint8_t*>(p00) + 8);
                if (InterlockedDecrement(ref) == 0) {
                    using DtorFn = void(*)(void*, uint32_t);
                    auto** vtbl = *reinterpret_cast<void***>(p00);
                    reinterpret_cast<DtorFn>(vtbl[3])(p00, 1);
                }
            }

            fnSetAttrBit_(obj, 0, 1); // enabled
            fnSetAttrBit_(obj, 1, 1); // visible

            ControlEntry ce{};
            fnLookupControl_(controlTable_, &ce, primaryHash);
            int32_t slot = fnPromptSetControl_(obj, ce.idx, ce.type);
            if (slot >= 4 || ce.idx == 0xFFFF) {
                fnLookupControl_(controlTable_, &ce, fallbackHash);
                slot = fnPromptSetControl_(obj, ce.idx, ce.type);
            }

            fnSetStandardMode_(obj, 0);

            // Mirror vanilla TV prompt metadata & attrFlags so PromptMgr::ValidatePrompt (0x6FA320)
            // accepts and groups our prompt identically to "Скрыть интерфейс" / "Выключить" / "Назад"!
            *reinterpret_cast<uint32_t*>(obj + 0xC60) = meta.typeMask ? meta.typeMask : 0x20020u;
            *reinterpret_cast<uint32_t*>(obj + 0xB8)  = meta.priority ? meta.priority : 2000u;
            *reinterpret_cast<uint32_t*>(obj + 0xD0)  = meta.groupTag;
            if (meta.activeGroupId != 0) {
                *reinterpret_cast<uint32_t*>(obj + 0xC48) = meta.activeGroupId;
            }
            if (meta.flags0 != 0) {
                uint64_t curFlags = *reinterpret_cast<uint64_t*>(obj + 0xC0);
                uint64_t adopt = meta.flags0 & ~0x0000000000020800ULL;
                *reinterpret_cast<uint64_t*>(obj + 0xC0) = (curFlags | adopt | 0x3ULL);
            }

            if (fnSetAtString_(obj + 0xB50, labelUtf8)) obj[0x124] |= 2;
            fnRefreshText_(obj, 0);

            if (log_ && state_ && state_->debugLog.load()) {
                log_->Printf("prompts[create]: '%s' obj=%p ctrl=(idx=%u,type=%u,slot=%d) grp=0x%X tm=0x%X flags=0x%llX",
                    labelUtf8, obj, static_cast<unsigned>(ce.idx), static_cast<unsigned>(ce.type), slot,
                    *reinterpret_cast<uint32_t*>(obj + 0xC48),
                    *reinterpret_cast<uint32_t*>(obj + 0xC60),
                    static_cast<unsigned long long>(*reinterpret_cast<uint64_t*>(obj + 0xC0)));
            }

            fnRegisterPrompt_(mgr, obj);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return nullptr;
        }
        return obj;
    }

    static void SetOurPromptStateSafe(uint8_t* obj, bool show, const char* newLabelOrNull,
                                      uint32_t activeGrp) {
        if (!obj) return;
        __try {
            fnSetAttrBit_(obj, 0, show ? 1 : 0);
            fnSetAttrBit_(obj, 1, show ? 1 : 0);
            if (show && activeGrp != 0) {
                *reinterpret_cast<uint32_t*>(obj + 0xC48) = activeGrp;
            }
            if (newLabelOrNull) {
                if (fnSetAtString_(obj + 0xB50, newLabelOrNull)) obj[0x124] |= 2;
                fnRefreshText_(obj, 0);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void DumpOurPromptsSafe() {
        if (!log_ || !created_) return;
        __try {
            for (int i = 0; i < kPromptCount; ++i) {
                uint8_t* obj = ourObjs_[i];
                if (!obj) continue;
                uint32_t rej = *reinterpret_cast<uint32_t*>(obj + 0xBD8);
                uint32_t grp = *reinterpret_cast<uint32_t*>(obj + 0xC48);
                uint32_t tm  = *reinterpret_cast<uint32_t*>(obj + 0xC60);
                uint8_t  reg = obj[0xC7C];
                uint64_t flg = *reinterpret_cast<uint64_t*>(obj + 0xC0);
                log_->Printf("prompts[ours #%d]: rej=0x%X grp=0x%X tm=0x%X reg=0x%X flags=0x%llX",
                    i, rej, grp, tm, static_cast<unsigned>(reg), static_cast<unsigned long long>(flg));
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void DetourProcessPrompts(uint8_t* mgr) {
        bool dumpOursAfter = false;
        if (active_.load(std::memory_order_relaxed) && state_ && mgr && !inHook_) {
            inHook_ = true;
            uint64_t now = GetTickCount64();
            bool tvRunning = state_->streamToTv.load(std::memory_order_relaxed) &&
                             !state_->uiVisible.load(std::memory_order_relaxed) &&
                             (now - state_->lastTvVideoMs.load(std::memory_order_relaxed) < 2500);

            if (now - lastScanMs_ >= 60) {
                lastScanMs_ = now;
                if (tvRunning) {
                    bool doDump = state_->debugLog.load() && (now - lastDumpMs_ > 5000);
                    TvScanResult scan = ScanPromptMgrSafe(mgr, doDump);
                    if (doDump) {
                        lastDumpMs_ = now;
                        dumpOursAfter = true;
                        if (log_) {
                            log_->Printf("prompts: tvRunning liveCount=%u foundTv=%d grpId=0x%X txt='%s' grp='%s'",
                                scan.totalCount, scan.found ? 1 : 0, scan.activeGroupId,
                                scan.sampleText, scan.groupTitle);
                        }
                    }

                    if (scan.found) {
                        bool ru = state_->langRu.load(std::memory_order_relaxed);
                        bool langChanged = (lastLangRu_ != (ru ? 1 : 0));

                        if (!created_) {
                            static const uint32_t kPrim[kPromptCount] = { kInputFrontendLB, kInputFrontendRB, kInputFrontendY };
                            static const uint32_t kFall[kPromptCount] = { kInputScriptLB,   kInputScriptRB,   kInputScriptRUp };
                            int ok = 0;
                            for (int i = 0; i < kPromptCount; ++i) {
                                ourObjs_[i] = CreateNativePromptSafe(mgr, kPrim[i], kFall[i], PromptLabel(i, ru), scan);
                                if (ourObjs_[i]) ++ok;
                            }
                            created_ = (ok > 0);
                            oursVisible_ = true;
                            lastLangRu_ = ru ? 1 : 0;
                            if (log_) log_->Printf("prompts: registered %d/%d native YuTV prompts into PromptMgr!", ok, kPromptCount);
                        } else {
                            for (int i = 0; i < kPromptCount; ++i) {
                                SetOurPromptStateSafe(
                                    ourObjs_[i], true,
                                    langChanged ? PromptLabel(i, ru) : nullptr,
                                    scan.activeGroupId);
                            }
                            oursVisible_ = true;
                            lastLangRu_ = ru ? 1 : 0;
                        }
                    } else if (oursVisible_) {
                        for (int i = 0; i < kPromptCount; ++i) SetOurPromptStateSafe(ourObjs_[i], false, nullptr, 0);
                        oursVisible_ = false;
                    }
                } else if (oursVisible_) {
                    for (int i = 0; i < kPromptCount; ++i) SetOurPromptStateSafe(ourObjs_[i], false, nullptr, 0);
                    oursVisible_ = false;
                }
            }

            // Poll [Tab], [Q], [F] cleanly ONLY while our native TV prompts are visible on screen!
            if (oursVisible_ && tvRunning) {
                bool d0 = (GameInputGuard::RealGetAsyncKeyState(VK_TAB) & 0x8000) != 0;
                bool d1 = (GameInputGuard::RealGetAsyncKeyState('Q')    & 0x8000) != 0;
                bool d2 = (GameInputGuard::RealGetAsyncKeyState('F')    & 0x8000) != 0;
                if (d0 && !prevKeys_[0] && cb_.onSeek)      cb_.onSeek(-5);
                if (d1 && !prevKeys_[1] && cb_.onSeek)      cb_.onSeek(5);
                if (d2 && !prevKeys_[2] && cb_.onPlayPause) cb_.onPlayPause();
                prevKeys_[0] = d0; prevKeys_[1] = d1; prevKeys_[2] = d2;
            } else {
                prevKeys_[0] = prevKeys_[1] = prevKeys_[2] = false;
            }
            inHook_ = false;
        }

        if (origProcessPrompts_) origProcessPrompts_(mgr);
        if (dumpOursAfter && oursVisible_) DumpOurPromptsSafe();
    }

    static inline RuntimeState* state_ = nullptr;
    static inline Logger* log_ = nullptr;
    static inline Callbacks cb_{};
    static inline HookManager hooks_{};
    static inline std::atomic<bool> active_{false};
    static inline uintptr_t gameBase_ = 0;

    static inline ProcessPromptsFn   origProcessPrompts_ = nullptr;
    static inline RegisterPromptFn   fnRegisterPrompt_ = nullptr;
    static inline AllocMemFn         fnAllocMem_ = nullptr;
    static inline InitParamsFn       fnInitParams_ = nullptr;
    static inline PromptCtorFn       fnPromptCtor_ = nullptr;
    static inline Cleanup50Fn        fnCleanup50_ = nullptr;
    static inline SetAttrBitFn       fnSetAttrBit_ = nullptr;
    static inline void*              controlTable_ = nullptr;
    static inline LookupControlFn    fnLookupControl_ = nullptr;
    static inline PromptSetControlFn fnPromptSetControl_ = nullptr;
    static inline SetStandardModeFn  fnSetStandardMode_ = nullptr;
    static inline SetAtStringFn      fnSetAtString_ = nullptr;
    static inline SetSubTitleFn      fnSetSubTitle_ = nullptr;
    static inline RefreshTextFn      fnRefreshText_ = nullptr;

    static inline thread_local bool inHook_ = false;
    static inline uint64_t lastScanMs_ = 0;
    static inline uint64_t lastDumpMs_ = 0;
    static inline bool     created_ = false;
    static inline bool     oursVisible_ = false;
    static inline int      lastLangRu_ = -1;
    static inline uint8_t* ourObjs_[kPromptCount] = { nullptr, nullptr, nullptr };
    static inline bool     prevKeys_[kPromptCount] = { false, false, false };
};

} // namespace yutv
