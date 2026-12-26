#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>
#include <mutex>
#include <algorithm>
#include <share.h>

#pragma comment(lib, "psapi.lib")

namespace yutv {

class Logger {
public:
    void Open(const std::wstring& path, bool enabled = true) {
        std::lock_guard<std::mutex> lock(mtx_);
        enabled_ = enabled;
        if (file_) { fclose(file_); file_ = nullptr; }
        if (enabled_) file_ = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
    }

    void Close() {
        std::lock_guard<std::mutex> lock(mtx_);
        if (file_) { fclose(file_); file_ = nullptr; }
    }

    void Printf(const char* fmt, ...) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!enabled_ || !file_) return;
        DWORD tick = GetTickCount();
        fprintf(file_, "[%u] ", static_cast<unsigned>(tick));
        va_list ap;
        va_start(ap, fmt);
        vfprintf(file_, fmt, ap);
        va_end(ap);
        fputc('\n', file_);
        fflush(file_);
    }

private:
    std::mutex mtx_;
    FILE* file_ = nullptr;
    bool enabled_ = false;
};

inline std::wstring GetModuleDirectory(HMODULE mod) {
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L".";
    std::wstring s(buf, len);
    size_t pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : s.substr(0, pos);
}

struct BinkModule {
    HMODULE mod = nullptr;
    uintptr_t base = 0;
    uint32_t size = 0;
    char name[MAX_PATH] = {};
};

inline bool ReadImageSize(HMODULE mod, uint32_t& outSize) {
    __try {
        auto* base = reinterpret_cast<const uint8_t*>(mod);
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        if (dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000) return false;
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        outSize = nt->OptionalHeader.SizeOfImage;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool FindBink2Module(BinkModule& out) {
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) return false;
    DWORD count = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
    for (DWORD i = 0; i < count; ++i) {
        if (!mods[i]) continue;
        FARPROC p = GetProcAddress(mods[i], "BinkOpenWithOptions");
        if (p) {
            out.mod = mods[i];
            out.base = reinterpret_cast<uintptr_t>(mods[i]);
            ReadImageSize(mods[i], out.size);
            GetModuleBaseNameA(GetCurrentProcess(), mods[i], out.name, MAX_PATH);
            return true;
        }
    }
    return false;
}

class HookManager {
public:
    bool Init(uintptr_t imageBase, uint32_t imageSize) {
        if (slab_) return true;
        const uintptr_t step = 0x10000;
        const uintptr_t maxDist = 0x60000000;
        uintptr_t startUp = (imageBase + imageSize + step - 1) & ~(step - 1);
        for (uintptr_t addr = startUp; addr < startUp + maxDist; addr += step) {
            void* p = VirtualAlloc(reinterpret_cast<void*>(addr), 0x2000,
                                   MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (p) { slab_ = reinterpret_cast<uint8_t*>(p); slabSize_ = 0x2000; slabUsed_ = 0; return true; }
        }
        uintptr_t startDown = (imageBase > step) ? ((imageBase - step) & ~(step - 1)) : 0;
        uintptr_t minAddr = (imageBase > maxDist) ? (imageBase - maxDist) : 0x10000;
        for (uintptr_t addr = startDown; addr >= minAddr; addr -= step) {
            void* p = VirtualAlloc(reinterpret_cast<void*>(addr), 0x2000,
                                   MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (p) { slab_ = reinterpret_cast<uint8_t*>(p); slabSize_ = 0x2000; slabUsed_ = 0; return true; }
            if (addr < step) break;
        }
        return false;
    }

    template <typename Fn>
    bool Install(uintptr_t targetAddr, const uint8_t* expected, size_t verifyLen, size_t copyLen,
                 void* detourAddr, Fn* outOriginal, Logger* log, const char* label) {
        if (!slab_ || copyLen < 5 || copyLen > 32) return false;
        auto* target = reinterpret_cast<uint8_t*>(targetAddr);
        if (verifyLen > 0 && std::memcmp(target, expected, verifyLen) != 0) {
            if (log) {
                log->Printf("hook[%s]: prologue mismatch at 0x%llX (got %02X %02X %02X %02X %02X)",
                    label, static_cast<unsigned long long>(targetAddr),
                    target[0], target[1], target[2], target[3], target[4]);
            }
            return false;
        }

        slabUsed_ = (slabUsed_ + 15) & ~size_t(15);
        if (slabUsed_ + 16 + copyLen + 32 > slabSize_) return false;

        uint8_t* relay = slab_ + slabUsed_;
        slabUsed_ += 16;
        WriteAbsJump(relay, reinterpret_cast<uintptr_t>(detourAddr));

        intptr_t delta = reinterpret_cast<intptr_t>(relay) - static_cast<intptr_t>(targetAddr + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) return false;

        uint8_t* tramp = slab_ + slabUsed_;
        slabUsed_ += ((copyLen + 14) + 15) & ~size_t(15);
        std::memcpy(tramp, target, copyLen);
        WriteAbsJump(tramp + copyLen, targetAddr + copyLen);
        if (outOriginal) *outOriginal = reinterpret_cast<Fn>(tramp);

        HookRecord rec{};
        rec.target = target;
        rec.copyLen = copyLen;
        std::memcpy(rec.origBytes, target, copyLen);

        DWORD oldProt = 0;
        if (!VirtualProtect(target, copyLen, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
        target[0] = 0xE9;
        int32_t rel32 = static_cast<int32_t>(delta);
        std::memcpy(target + 1, &rel32, 4);
        for (size_t i = 5; i < copyLen; ++i) target[i] = 0x90;
        DWORD tmp = 0;
        VirtualProtect(target, copyLen, oldProt, &tmp);
        FlushInstructionCache(GetCurrentProcess(), target, copyLen);
        FlushInstructionCache(GetCurrentProcess(), slab_, slabUsed_);

        hooks_.push_back(rec);
        if (log) {
            log->Printf("hook[%s]: OK at 0x%llX (copy=%zu)", label,
                static_cast<unsigned long long>(targetAddr), copyLen);
        }
        return true;
    }

    void UninstallAll() {
        for (auto it = hooks_.rbegin(); it != hooks_.rend(); ++it) {
            DWORD oldProt = 0;
            if (VirtualProtect(it->target, it->copyLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
                std::memcpy(it->target, it->origBytes, it->copyLen);
                DWORD tmp = 0;
                VirtualProtect(it->target, it->copyLen, oldProt, &tmp);
                FlushInstructionCache(GetCurrentProcess(), it->target, it->copyLen);
            }
        }
        hooks_.clear();
    }

private:
    struct HookRecord {
        uint8_t* target;
        size_t copyLen;
        uint8_t origBytes[32];
    };

    static void WriteAbsJump(uint8_t* dst, uintptr_t target) {
        dst[0] = 0xFF; dst[1] = 0x25;
        dst[2] = 0x00; dst[3] = 0x00; dst[4] = 0x00; dst[5] = 0x00;
        std::memcpy(dst + 6, &target, 8);
    }

    uint8_t* slab_ = nullptr;
    size_t slabSize_ = 0;
    size_t slabUsed_ = 0;
    std::vector<HookRecord> hooks_;
};

} // namespace yutv
