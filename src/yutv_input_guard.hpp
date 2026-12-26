#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
#include <cctype>
#include "yutv_frame.hpp"
#include "yutv_hook.hpp"

namespace yutv {

// Complete GTA VI / VODKA / SDL3 / ViceHook input isolation while the YuTV browser window is open!
// Patches the USER32.dll IAT entries of ViceHook.dll, SDL3.dll, vise_core.dll, larp*.dll, and
// game_*.exe (plus user32.dll FF 25 stubs as fallback) so typing in Google/YouTube or moving the
// mouse inside YuTV NEVER presses keys, shoots, walks, or rotates the camera in GTA VI!
// Meanwhile YuTvWindow (running on its own thread) and WebView2 (separate process) stay 100% responsive.
class GameInputGuard {
public:
    static void CaptureFrozenCursor() {
        POINT pt{};
        if (origGetCursorPos_) origGetCursorPos_(&pt);
        else ::GetCursorPos(&pt);
        frozenX_.store(pt.x, std::memory_order_relaxed);
        frozenY_.store(pt.y, std::memory_order_relaxed);
    }

    static SHORT RealGetAsyncKeyState(int vk) {
        return origGetAsyncKeyState_ ? origGetAsyncKeyState_(vk) : ::GetAsyncKeyState(vk);
    }

    static void Install(HMODULE selfMod, RuntimeState& state, Logger& log) {
        selfMod_ = selfMod;
        state_   = &state;

        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        if (!u32) return;

        // Capture true originals first
        origSetCursorPos_        = reinterpret_cast<SetCursorPosFn>(GetProcAddress(u32, "SetCursorPos"));
        origClipCursor_          = reinterpret_cast<ClipCursorFn>(GetProcAddress(u32, "ClipCursor"));
        origShowCursor_          = reinterpret_cast<ShowCursorFn>(GetProcAddress(u32, "ShowCursor"));
        origGetCursorPos_        = reinterpret_cast<GetCursorPosFn>(GetProcAddress(u32, "GetCursorPos"));
        origGetAsyncKeyState_    = reinterpret_cast<GetAsyncKeyStateFn>(GetProcAddress(u32, "GetAsyncKeyState"));
        origGetKeyState_         = reinterpret_cast<GetKeyStateFn>(GetProcAddress(u32, "GetKeyState"));
        origGetKeyboardState_    = reinterpret_cast<GetKeyboardStateFn>(GetProcAddress(u32, "GetKeyboardState"));
        origGetRawInputData_     = reinterpret_cast<GetRawInputDataFn>(GetProcAddress(u32, "GetRawInputData"));
        origGetRawInputBuffer_   = reinterpret_cast<GetRawInputBufferFn>(GetProcAddress(u32, "GetRawInputBuffer"));
        origGetForegroundWindow_ = reinterpret_cast<GetForegroundWindowFn>(GetProcAddress(u32, "GetForegroundWindow"));

        // 1. Patch user32.dll FF 25 stub slots for cursor + raw input APIs (covers GetProcAddress callers too!)
        int stubOk = 0;
        if (PatchUser32StubSlot(u32, "SetCursorPos",     reinterpret_cast<void*>(&DetourSetCursorPos),     origSetCursorPos_))     ++stubOk;
        if (PatchUser32StubSlot(u32, "ClipCursor",       reinterpret_cast<void*>(&DetourClipCursor),       origClipCursor_))       ++stubOk;
        if (PatchUser32StubSlot(u32, "ShowCursor",       reinterpret_cast<void*>(&DetourShowCursor),       origShowCursor_))       ++stubOk;
        if (PatchUser32StubSlot(u32, "GetKeyboardState", reinterpret_cast<void*>(&DetourGetKeyboardState), origGetKeyboardState_)) ++stubOk;
        if (PatchUser32StubSlot(u32, "GetRawInputData",  reinterpret_cast<void*>(&DetourGetRawInputData),  origGetRawInputData_))  ++stubOk;

        // 2. Patch IAT of ViceHook.dll, SDL3.dll, vise_core.dll, larp*.dll, and main executable
        int iatCount = PatchGameModuleIats(log);
        log.Printf("input guard: active (user32 stubs=%d/5, game IAT slots=%d)", stubOk, iatCount);
    }

    static void Uninstall() {
        for (auto it = patchedSlots_.rbegin(); it != patchedSlots_.rend(); ++it) {
            DWORD oldProt = 0;
            if (VirtualProtect(it->slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                *(it->slot) = it->orig;
                DWORD tmp = 0;
                VirtualProtect(it->slot, sizeof(void*), oldProt, &tmp);
            }
        }
        patchedSlots_.clear();
    }

private:
    using SetCursorPosFn        = BOOL(WINAPI*)(int, int);
    using ClipCursorFn          = BOOL(WINAPI*)(const RECT*);
    using ShowCursorFn          = int(WINAPI*)(BOOL);
    using GetCursorPosFn        = BOOL(WINAPI*)(LPPOINT);
    using GetAsyncKeyStateFn    = SHORT(WINAPI*)(int);
    using GetKeyStateFn         = SHORT(WINAPI*)(int);
    using GetKeyboardStateFn    = BOOL(WINAPI*)(PBYTE);
    using GetRawInputDataFn     = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
    using GetRawInputBufferFn   = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
    using GetForegroundWindowFn = HWND(WINAPI*)();

    struct PatchedSlot {
        void** slot;
        void*  orig;
    };

    static bool ShouldBlockForCaller() {
        if (!state_ || !state_->uiVisible.load(std::memory_order_acquire)) return false;
        uint32_t uiTid = state_->uiThreadId.load(std::memory_order_relaxed);
        if (uiTid != 0 && GetCurrentThreadId() == uiTid) return false;

        // CRITICAL: Only block GTA VI input when the YuTV window (or its WebView2 child) is ACTUALLY
        // the foreground window! The instant the user clicks back into GTA VI (or Alt-Tabs away),
        // GTA VI immediately regains 100% keyboard & mouse control!
        HWND fg = origGetForegroundWindow_ ? origGetForegroundWindow_() : ::GetForegroundWindow();
        HWND uiHwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(state_->uiHwndVal.load(std::memory_order_relaxed)));
        if (!fg || !uiHwnd) return false;
        if (fg == uiHwnd || IsChild(uiHwnd, fg)) return true;

        // Check if foreground window is a WebView2 host/popup owned by our WebView2 browser PID
        uint32_t wvPid = state_->webviewPid.load(std::memory_order_relaxed);
        if (wvPid != 0) {
            DWORD fgPid = 0;
            GetWindowThreadProcessId(fg, &fgPid);
            if (fgPid == wvPid) return true;
        }
        return false;
    }

    static BOOL WINAPI DetourSetCursorPos(int x, int y) {
        if (ShouldBlockForCaller()) return TRUE;
        return origSetCursorPos_ ? origSetCursorPos_(x, y) : TRUE;
    }

    static BOOL WINAPI DetourClipCursor(const RECT* lpRect) {
        if (ShouldBlockForCaller() && lpRect != nullptr) return TRUE;
        return origClipCursor_ ? origClipCursor_(lpRect) : TRUE;
    }

    static int WINAPI DetourShowCursor(BOOL bShow) {
        if (ShouldBlockForCaller() && !bShow) return 1;
        return origShowCursor_ ? origShowCursor_(bShow) : 0;
    }

    static BOOL WINAPI DetourGetCursorPos(LPPOINT pt) {
        if (ShouldBlockForCaller() && pt) {
            pt->x = frozenX_.load(std::memory_order_relaxed);
            pt->y = frozenY_.load(std::memory_order_relaxed);
            return TRUE;
        }
        return origGetCursorPos_ ? origGetCursorPos_(pt) : FALSE;
    }

    static SHORT WINAPI DetourGetAsyncKeyState(int vk) {
        if (ShouldBlockForCaller()) return 0;
        return origGetAsyncKeyState_ ? origGetAsyncKeyState_(vk) : 0;
    }

    static SHORT WINAPI DetourGetKeyState(int vk) {
        if (ShouldBlockForCaller()) return 0;
        return origGetKeyState_ ? origGetKeyState_(vk) : 0;
    }

    static BOOL WINAPI DetourGetKeyboardState(PBYTE lpKeyState) {
        if (ShouldBlockForCaller()) {
            if (lpKeyState) std::memset(lpKeyState, 0, 256);
            return TRUE;
        }
        return origGetKeyboardState_ ? origGetKeyboardState_(lpKeyState) : FALSE;
    }

    static UINT WINAPI DetourGetRawInputData(HRAWINPUT hRaw, UINT uiCmd, LPVOID pData, PUINT pcbSize, UINT cbSizeHeader) {
        UINT res = origGetRawInputData_ ? origGetRawInputData_(hRaw, uiCmd, pData, pcbSize, cbSizeHeader) : static_cast<UINT>(-1);
        if (ShouldBlockForCaller() && pData && res != static_cast<UINT>(-1) && uiCmd == RID_INPUT && res >= sizeof(RAWINPUTHEADER)) {
            auto* ri = reinterpret_cast<RAWINPUT*>(pData);
            if (ri->header.dwType == RIM_TYPEMOUSE) {
                ri->data.mouse.lLastX = 0;
                ri->data.mouse.lLastY = 0;
                ri->data.mouse.usButtonFlags = 0;
                ri->data.mouse.usButtonData = 0;
                ri->data.mouse.ulRawButtons = 0;
            } else if (ri->header.dwType == RIM_TYPEKEYBOARD) {
                ri->data.keyboard.VKey = 0;
                ri->data.keyboard.MakeCode = 0;
                ri->data.keyboard.Message = 0;
            }
        }
        return res;
    }

    static UINT WINAPI DetourGetRawInputBuffer(PRAWINPUT pData, PUINT pcbSize, UINT cbSizeHeader) {
        if (ShouldBlockForCaller()) return 0;
        return origGetRawInputBuffer_ ? origGetRawInputBuffer_(pData, pcbSize, cbSizeHeader) : 0;
    }

    // Specifically for ViceHook.dll: makes ViceHook's WH_KEYBOARD_LL / WH_MOUSE_LL hooks see another
    // process in foreground while YuTV is open (without pausing SDL3 / GTA VI video rendering!).
    static HWND WINAPI DetourGetForegroundWindowViceHook() {
        if (ShouldBlockForCaller()) return GetDesktopWindow();
        return origGetForegroundWindow_ ? origGetForegroundWindow_() : nullptr;
    }

    static bool WriteSlot(void** slot, void* newVal) {
        if (!slot || *slot == newVal) return false;
        DWORD oldProt = 0;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
        void* orig = *slot;
        *slot = newVal;
        DWORD tmp = 0;
        VirtualProtect(slot, sizeof(void*), oldProt, &tmp);
        patchedSlots_.push_back({ slot, orig });
        return true;
    }

    template <typename Fn>
    static bool PatchUser32StubSlot(HMODULE u32, const char* exportName, void* detour, Fn& outOrig) {
        auto* p = reinterpret_cast<uint8_t*>(GetProcAddress(u32, exportName));
        if (!p || p[0] != 0xFF || p[1] != 0x25) return false;
        int32_t disp = 0;
        std::memcpy(&disp, p + 2, 4);
        auto** slot = reinterpret_cast<void**>(p + 6 + disp);
        outOrig = reinterpret_cast<Fn>(*slot);
        return WriteSlot(slot, detour);
    }

    static bool IsTargetModuleName(const char* name, bool& isViceHook) {
        isViceHook = false;
        if (!name || !name[0]) return false;
        char low[MAX_PATH] = {};
        for (size_t i = 0; i < MAX_PATH - 1 && name[i]; ++i) {
            low[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[i])));
        }
        if (std::strcmp(low, "vicehook.dll") == 0) { isViceHook = true; return true; }
        if (std::strcmp(low, "vodka.exe") == 0)    { isViceHook = true; return true; }
        if (std::strcmp(low, "sdl3.dll") == 0) return true;
        if (std::strcmp(low, "vise_core.dll") == 0) return true;
        if (std::strstr(low, "vodka") != nullptr) return true;
        if (std::strstr(low, "larp") != nullptr) return true;
        if (std::strstr(low, "game_scarlett") != nullptr) return true;
        if (std::strstr(low, "gta") != nullptr) return true;
        return false;
    }

    static int PatchOneModuleIatSafe(HMODULE mod, bool isViceHook) {
        int patched = 0;
        __try {
            auto* base = reinterpret_cast<uint8_t*>(mod);
            auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
            auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (!dir.VirtualAddress || !dir.Size) return 0;

            auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
            for (; desc->Name != 0; ++desc) {
                const char* dllName = reinterpret_cast<const char*>(base + desc->Name);
                if (_stricmp(dllName, "user32.dll") != 0) continue;

                auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(
                    base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
                auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);

                for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++iatThunk) {
                    if (IMAGE_SNAP_BY_ORDINAL64(origThunk->u1.Ordinal)) continue;
                    auto* imp = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
                    const char* fn = reinterpret_cast<const char*>(imp->Name);
                    void* detour = nullptr;

                    if      (std::strcmp(fn, "GetAsyncKeyState")  == 0) detour = reinterpret_cast<void*>(&DetourGetAsyncKeyState);
                    else if (std::strcmp(fn, "GetKeyState")       == 0) detour = reinterpret_cast<void*>(&DetourGetKeyState);
                    else if (std::strcmp(fn, "GetKeyboardState")  == 0) detour = reinterpret_cast<void*>(&DetourGetKeyboardState);
                    else if (std::strcmp(fn, "GetRawInputData")   == 0) detour = reinterpret_cast<void*>(&DetourGetRawInputData);
                    else if (std::strcmp(fn, "GetRawInputBuffer") == 0) detour = reinterpret_cast<void*>(&DetourGetRawInputBuffer);
                    else if (std::strcmp(fn, "GetCursorPos")      == 0) detour = reinterpret_cast<void*>(&DetourGetCursorPos);
                    else if (std::strcmp(fn, "SetCursorPos")      == 0) detour = reinterpret_cast<void*>(&DetourSetCursorPos);
                    else if (std::strcmp(fn, "ClipCursor")        == 0) detour = reinterpret_cast<void*>(&DetourClipCursor);
                    else if (std::strcmp(fn, "ShowCursor")        == 0) detour = reinterpret_cast<void*>(&DetourShowCursor);
                    else if (isViceHook && std::strcmp(fn, "GetForegroundWindow") == 0) {
                        detour = reinterpret_cast<void*>(&DetourGetForegroundWindowViceHook);
                    }

                    if (detour) {
                        auto** slot = reinterpret_cast<void**>(&iatThunk->u1.Function);
                        if (WriteSlot(slot, detour)) ++patched;
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return patched;
    }

    static int PatchGameModuleIats(Logger& log) {
        HMODULE mods[1024];
        DWORD needed = 0;
        if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) return 0;
        DWORD count = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
        int total = 0;
        for (DWORD i = 0; i < count; ++i) {
            if (!mods[i] || mods[i] == selfMod_) continue;
            char name[MAX_PATH] = {};
            GetModuleBaseNameA(GetCurrentProcess(), mods[i], name, MAX_PATH);
            bool isViceHook = false;
            if (!IsTargetModuleName(name, isViceHook)) continue;
            int n = PatchOneModuleIatSafe(mods[i], isViceHook);
            if (n > 0) {
                log.Printf("input guard: patched %d USER32 IAT slots in %s", n, name);
                total += n;
            }
        }
        return total;
    }

    static inline HMODULE selfMod_ = nullptr;
    static inline RuntimeState* state_ = nullptr;
    static inline std::atomic<LONG> frozenX_{960};
    static inline std::atomic<LONG> frozenY_{540};
    static inline std::vector<PatchedSlot> patchedSlots_{};

    static inline SetCursorPosFn        origSetCursorPos_ = nullptr;
    static inline ClipCursorFn          origClipCursor_ = nullptr;
    static inline ShowCursorFn          origShowCursor_ = nullptr;
    static inline GetCursorPosFn        origGetCursorPos_ = nullptr;
    static inline GetAsyncKeyStateFn    origGetAsyncKeyState_ = nullptr;
    static inline GetKeyStateFn         origGetKeyState_ = nullptr;
    static inline GetKeyboardStateFn    origGetKeyboardState_ = nullptr;
    static inline GetRawInputDataFn     origGetRawInputData_ = nullptr;
    static inline GetRawInputBufferFn   origGetRawInputBuffer_ = nullptr;
    static inline GetForegroundWindowFn origGetForegroundWindow_ = nullptr;
};

} // namespace yutv
