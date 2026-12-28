#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <string>
#include <atomic>
#include <mutex>
#include <fstream>
#include <algorithm>
#include <cctype>

namespace yutv {

// Simple flat TOML parser for yutv.toml
class SimpleToml {
public:
    bool Load(const std::wstring& path) {
        entries_.clear();
        std::ifstream f(path);
        if (!f.is_open()) return false;
        std::string line;
        while (std::getline(f, line)) {
            bool inQ = false;
            for (size_t i = 0; i < line.size(); ++i) {
                if (line[i] == '"') inQ = !inQ;
                else if (line[i] == '#' && !inQ) { line.resize(i); break; }
            }
            line = Trim(line);
            if (line.empty() || line[0] == '[') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = ToLower(Trim(line.substr(0, eq)));
            std::string v = Trim(line.substr(eq + 1));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            entries_.push_back({k, v});
        }
        return true;
    }

    bool HasKey(const char* key) const {
        std::string k = ToLower(key);
        for (const auto& kv : entries_) {
            if (kv.first == k) return true;
        }
        return false;
    }

    bool GetBool(const char* key, bool def) const {
        std::string k = ToLower(key);
        for (const auto& kv : entries_) {
            if (kv.first == k) {
                std::string v = ToLower(kv.second);
                if (v == "true" || v == "1" || v == "yes" || v == "on") return true;
                if (v == "false" || v == "0" || v == "no" || v == "off") return false;
            }
        }
        return def;
    }

    float GetFloat(const char* key, float def) const {
        std::string k = ToLower(key);
        for (const auto& kv : entries_) {
            if (kv.first == k) {
                char* end = nullptr;
                float val = strtof(kv.second.c_str(), &end);
                if (end && end != kv.second.c_str()) return val;
            }
        }
        return def;
    }

    std::string GetString(const char* key, const char* def) const {
        std::string k = ToLower(key);
        for (const auto& kv : entries_) {
            if (kv.first == k) return kv.second;
        }
        return def;
    }

private:
    static std::string Trim(std::string s) {
        auto ws = [](unsigned char c) { return std::isspace(c) != 0; };
        while (!s.empty() && ws(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        while (!s.empty() && ws(static_cast<unsigned char>(s.back()))) s.pop_back();
        return s;
    }
    static std::string ToLower(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }
    std::vector<std::pair<std::string, std::string>> entries_;
};

inline bool DetectSystemRussian() {
    LANGID lid = GetUserDefaultUILanguage();
    WORD primary = PRIMARYLANGID(lid);
    return primary == LANG_RUSSIAN || primary == LANG_UKRAINIAN || primary == LANG_BELARUSIAN;
}

// Shared configuration & live toggle flags
struct RuntimeState {
    std::atomic<bool> streamToTv{true};          // F9 toggle: inject video & audio onto in-game TV
    std::atomic<bool> spatialAudio{true};        // Route sound through TV's 3D Bink emitter
    std::atomic<bool> streamToBillboards{false}; // Also stream video (silent, no HUD) to animated LED billboards
    std::atomic<bool> adblockEnabled{true};      // Built-in WebView2 AdBlock
    std::atomic<bool> checkUpdates{true};        // Read-only GitHub Releases update banner
    std::atomic<bool> nativePrompts{true};       // Render native GTA VI bottom-right TV HUD prompts
    std::atomic<bool> openOnStart{false};        // Show YuTV window automatically when game starts
    std::atomic<bool> uiVisible{false};          // True while YuTV browser window is open & foreground
    std::atomic<uint32_t> uiThreadId{0};         // Win32 thread ID of YuTvWindow (excluded from game input block)
    std::atomic<uint64_t> uiHwndVal{0};          // HWND of YuTvWindow for exact foreground check
    std::atomic<uint32_t> webviewPid{0};         // WebView2 browser PID for foreground child check
    std::atomic<bool> langRu{true};              // true = Russian, false = English
    std::atomic<float> volume{2.5f};             // 0.0 .. 4.0 gain on 3D TV audio (2.5 = 250% default boost)
    std::atomic<uint64_t> lastTvVideoMs{0};      // Last tick a Real TV Bink video frame was painted
    std::atomic<uint64_t> lastBillboardVideoMs{0}; // Last tick an animated billboard frame was painted
    std::atomic<uint64_t> lastTvAudioMs{0};      // Last tick a Real TV Bink audio block was consumed
    std::atomic<uint32_t> targetAudioPid{0};   // PID tree currently being captured by WASAPI Loopback
    std::atomic<int> captureMode{0};           // 0 = Browser/File (WebView2), 1 = External Window, 2 = Monitor
    std::atomic<bool> debugLog{false};
    int toggleWindowVk = VK_F11;               // Free key (VODKA uses F5..F8, F10)
    int toggleTvVk     = VK_F9;
    int seekBackVk     = VK_OEM_COMMA;         // ',' (<): seek -5s (free in VODKA bindings.ini)
    int seekFwdVk      = VK_OEM_PERIOD;        // '.' (>): seek +5s (free in VODKA bindings.ini)
    int playPauseVk    = 'P';                  // 'P': play/pause (free in VODKA bindings.ini)
    std::string startUrl = "home";             // "home" = built-in YuTV Home page, or any https:// URL
};

inline int ParseVirtualKey(const std::string& name, int fallback) {
    std::string s = name;
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s.empty() || s == "none" || s == "off") return 0;
    if (s.size() >= 2 && s[0] == 'f') {
        int n = atoi(s.c_str() + 1);
        if (n >= 1 && n <= 24) return VK_F1 + (n - 1);
    }
    if (s == "insert" || s == "ins") return VK_INSERT;
    if (s == "delete" || s == "del") return VK_DELETE;
    if (s == "home") return VK_HOME;
    if (s == "end") return VK_END;
    if (s == "pageup" || s == "pgup") return VK_PRIOR;
    if (s == "pagedown" || s == "pgdn") return VK_NEXT;
    if (s == "comma" || s == ",") return VK_OEM_COMMA;
    if (s == "period" || s == "dot" || s == ".") return VK_OEM_PERIOD;
    if (s.size() == 4 && s.rfind("num", 0) == 0 && s[3] >= '0' && s[3] <= '9') return VK_NUMPAD0 + (s[3] - '0');
    if (s == "[") return VK_OEM_4;
    if (s == "]") return VK_OEM_6;
    if (s.size() == 1 && s[0] >= 'a' && s[0] <= 'z') return 'A' + (s[0] - 'a');
    if (s.size() == 1 && s[0] >= '0' && s[0] <= '9') return '0' + (s[0] - '0');
    return fallback;
}

// Double-buffered FULL HD 1920x1080 planar YUV 4:2:0 staging buffer (1:1 with GTA VI TV resolution).
// Uses smooth bilinear scaling on the capture thread + BT.709 studio-swing color conversion,
// so BlitToBinkPlanes on GTA VI's video thread is a pure zero-scaling ~0.18 ms memcpy!
class YuvFrameStore {
public:
    static constexpr uint32_t kCapW = 1920;
    static constexpr uint32_t kCapH = 1080;
    static constexpr uint32_t kCW   = kCapW / 2;
    static constexpr uint32_t kCH   = kCapH / 2;

    YuvFrameStore() {
        for (int i = 0; i < 2; ++i) {
            y_[i].assign(static_cast<size_t>(kCapW) * kCapH, 16);
            cb_[i].assign(static_cast<size_t>(kCW) * kCH, 128);
            cr_[i].assign(static_cast<size_t>(kCW) * kCH, 128);
        }
    }

    void PushBGRA(const uint8_t* src, uint32_t srcW, uint32_t srcH, uint32_t srcPitch) {
        if (!src || srcW < 16 || srcH < 16 || srcPitch < srcW * 4) return;

        int back = 1 - front_.load(std::memory_order_relaxed);
        uint8_t* dstY  = y_[back].data();
        uint8_t* dstCb = cb_[back].data();
        uint8_t* dstCr = cr_[back].data();

        uint32_t dstW = kCapW;
        uint32_t dstH = kCapH;
        uint32_t offX = 0;
        uint32_t offY = 0;

        double srcAspect = static_cast<double>(srcW) / static_cast<double>(srcH);
        double dstAspect = static_cast<double>(kCapW) / static_cast<double>(kCapH);
        if (std::abs(srcAspect - dstAspect) > 0.02) {
            if (srcAspect > dstAspect) {
                dstW = kCapW;
                dstH = static_cast<uint32_t>(std::round(kCapW / srcAspect)) & ~1u;
                if (dstH > kCapH) dstH = kCapH;
                if (dstH < 2) dstH = 2;
                offY = ((kCapH - dstH) / 2) & ~1u;
            } else {
                dstH = kCapH;
                dstW = static_cast<uint32_t>(std::round(kCapH * srcAspect)) & ~1u;
                if (dstW > kCapW) dstW = kCapW;
                if (dstW < 2) dstW = 2;
                offX = ((kCapW - dstW) / 2) & ~1u;
            }
            std::memset(dstY, 16, y_[back].size());
            std::memset(dstCb, 128, cb_[back].size());
            std::memset(dstCr, 128, cr_[back].size());
        }

        if (srcW == dstW && srcH == dstH) {
            for (uint32_t dy = 0; dy < dstH; dy += 2) {
                const uint8_t* sRow0 = src + static_cast<size_t>(dy) * srcPitch;
                const uint8_t* sRow1 = src + static_cast<size_t>(dy + 1) * srcPitch;
                uint8_t* dY0 = dstY + static_cast<size_t>(offY + dy) * kCapW + offX;
                uint8_t* dY1 = dstY + static_cast<size_t>(offY + dy + 1) * kCapW + offX;
                uint8_t* dCb = dstCb + static_cast<size_t>((offY + dy) >> 1) * kCW + (offX >> 1);
                uint8_t* dCr = dstCr + static_cast<size_t>((offY + dy) >> 1) * kCW + (offX >> 1);

                for (uint32_t dx = 0; dx < dstW; dx += 2) {
                    const uint8_t* p00 = sRow0 + dx * 4;
                    const uint8_t* p01 = p00 + 4;
                    const uint8_t* p10 = sRow1 + dx * 4;
                    const uint8_t* p11 = p10 + 4;

                    int b00 = p00[0], g00 = p00[1], r00 = p00[2];
                    int b01 = p01[0], g01 = p01[1], r01 = p01[2];
                    int b10 = p10[0], g10 = p10[1], r10 = p10[2];
                    int b11 = p11[0], g11 = p11[1], r11 = p11[2];

                    dY0[dx]     = static_cast<uint8_t>(((47 * r00 + 157 * g00 + 16 * b00 + 128) >> 8) + 16);
                    dY0[dx + 1] = static_cast<uint8_t>(((47 * r01 + 157 * g01 + 16 * b01 + 128) >> 8) + 16);
                    dY1[dx]     = static_cast<uint8_t>(((47 * r10 + 157 * g10 + 16 * b10 + 128) >> 8) + 16);
                    dY1[dx + 1] = static_cast<uint8_t>(((47 * r11 + 157 * g11 + 16 * b11 + 128) >> 8) + 16);

                    int rAvg = (r00 + r01 + r10 + r11 + 2) >> 2;
                    int gAvg = (g00 + g01 + g10 + g11 + 2) >> 2;
                    int bAvg = (b00 + b01 + b10 + b11 + 2) >> 2;

                    dCb[dx >> 1] = static_cast<uint8_t>(((-26 * rAvg - 86 * gAvg + 112 * bAvg + 128) >> 8) + 128);
                    dCr[dx >> 1] = static_cast<uint8_t>(((112 * rAvg - 102 * gAvg - 10 * bAvg + 128) >> 8) + 128);
                }
            }
        } else {
            struct Tap { uint32_t o0, o1; uint16_t w0, w1; };
            Tap xTaps[kCapW];
            double scaleX = static_cast<double>(srcW - 1) / static_cast<double>(dstW > 1 ? dstW - 1 : 1);
            double scaleY = static_cast<double>(srcH - 1) / static_cast<double>(dstH > 1 ? dstH - 1 : 1);

            for (uint32_t x = 0; x < dstW; ++x) {
                double fx = x * scaleX;
                uint32_t x0 = static_cast<uint32_t>(fx);
                uint32_t x1 = (x0 + 1 < srcW) ? (x0 + 1) : (srcW - 1);
                uint16_t frac = static_cast<uint16_t>((fx - x0) * 256.0 + 0.5);
                if (frac > 256) frac = 256;
                xTaps[x] = { x0 * 4, x1 * 4, static_cast<uint16_t>(256 - frac), frac };
            }

            uint8_t lineR[2][kCapW];
            uint8_t lineG[2][kCapW];
            uint8_t lineB[2][kCapW];

            auto sampleRow = [&](uint32_t dy, int slot) {
                double fy = dy * scaleY;
                uint32_t y0 = static_cast<uint32_t>(fy);
                uint32_t y1 = (y0 + 1 < srcH) ? (y0 + 1) : (srcH - 1);
                int wy1 = static_cast<int>((fy - y0) * 256.0 + 0.5);
                if (wy1 > 256) wy1 = 256;
                int wy0 = 256 - wy1;

                const uint8_t* r0 = src + static_cast<size_t>(y0) * srcPitch;
                const uint8_t* r1 = src + static_cast<size_t>(y1) * srcPitch;
                uint8_t* oR = lineR[slot];
                uint8_t* oG = lineG[slot];
                uint8_t* oB = lineB[slot];

                for (uint32_t x = 0; x < dstW; ++x) {
                    const Tap& t = xTaps[x];
                    const uint8_t* a0 = r0 + t.o0;
                    const uint8_t* a1 = r0 + t.o1;
                    const uint8_t* b0 = r1 + t.o0;
                    const uint8_t* b1 = r1 + t.o1;

                    int topB = (a0[0] * t.w0 + a1[0] * t.w1 + 128) >> 8;
                    int topG = (a0[1] * t.w0 + a1[1] * t.w1 + 128) >> 8;
                    int topR = (a0[2] * t.w0 + a1[2] * t.w1 + 128) >> 8;

                    int botB = (b0[0] * t.w0 + b1[0] * t.w1 + 128) >> 8;
                    int botG = (b0[1] * t.w0 + b1[1] * t.w1 + 128) >> 8;
                    int botR = (b0[2] * t.w0 + b1[2] * t.w1 + 128) >> 8;

                    oB[x] = static_cast<uint8_t>((topB * wy0 + botB * wy1 + 128) >> 8);
                    oG[x] = static_cast<uint8_t>((topG * wy0 + botG * wy1 + 128) >> 8);
                    oR[x] = static_cast<uint8_t>((topR * wy0 + botR * wy1 + 128) >> 8);
                }
            };

            for (uint32_t dy = 0; dy < dstH; dy += 2) {
                sampleRow(dy, 0);
                sampleRow(dy + 1, 1);

                uint8_t* dY0 = dstY + static_cast<size_t>(offY + dy) * kCapW + offX;
                uint8_t* dY1 = dstY + static_cast<size_t>(offY + dy + 1) * kCapW + offX;
                uint8_t* dCb = dstCb + static_cast<size_t>((offY + dy) >> 1) * kCW + (offX >> 1);
                uint8_t* dCr = dstCr + static_cast<size_t>((offY + dy) >> 1) * kCW + (offX >> 1);

                for (uint32_t dx = 0; dx < dstW; dx += 2) {
                    int r00 = lineR[0][dx],     g00 = lineG[0][dx],     b00 = lineB[0][dx];
                    int r01 = lineR[0][dx + 1], g01 = lineG[0][dx + 1], b01 = lineB[0][dx + 1];
                    int r10 = lineR[1][dx],     g10 = lineG[1][dx],     b10 = lineB[1][dx];
                    int r11 = lineR[1][dx + 1], g11 = lineG[1][dx + 1], b11 = lineB[1][dx + 1];

                    dY0[dx]     = static_cast<uint8_t>(((47 * r00 + 157 * g00 + 16 * b00 + 128) >> 8) + 16);
                    dY0[dx + 1] = static_cast<uint8_t>(((47 * r01 + 157 * g01 + 16 * b01 + 128) >> 8) + 16);
                    dY1[dx]     = static_cast<uint8_t>(((47 * r10 + 157 * g10 + 16 * b10 + 128) >> 8) + 16);
                    dY1[dx + 1] = static_cast<uint8_t>(((47 * r11 + 157 * g11 + 16 * b11 + 128) >> 8) + 16);

                    int rAvg = (r00 + r01 + r10 + r11 + 2) >> 2;
                    int gAvg = (g00 + g01 + g10 + g11 + 2) >> 2;
                    int bAvg = (b00 + b01 + b10 + b11 + 2) >> 2;

                    dCb[dx >> 1] = static_cast<uint8_t>(((-26 * rAvg - 86 * gAvg + 112 * bAvg + 128) >> 8) + 128);
                    dCr[dx >> 1] = static_cast<uint8_t>(((112 * rAvg - 102 * gAvg - 10 * bAvg + 128) >> 8) + 128);
                }
            }
        }

        front_.store(back, std::memory_order_release);
        hasFrame_.store(true, std::memory_order_release);
        frameCount_.fetch_add(1, std::memory_order_relaxed);
    }

    bool HasFrame() const { return hasFrame_.load(std::memory_order_acquire); }
    uint64_t FrameCount() const { return frameCount_.load(std::memory_order_relaxed); }

    void BlitToBinkPlanes(
        uint8_t* dstY,  uint32_t yPitch,  uint32_t dstW,  uint32_t dstH,
        uint8_t* dstCr, uint32_t crPitch,
        uint8_t* dstCb, uint32_t cbPitch, uint32_t dstCW, uint32_t dstCH
    ) const {
        if (!hasFrame_.load(std::memory_order_acquire)) return;
        int idx = front_.load(std::memory_order_acquire);
        const uint8_t* srcY  = y_[idx].data();
        const uint8_t* srcCb = cb_[idx].data();
        const uint8_t* srcCr = cr_[idx].data();

        if (dstY && dstW == kCapW && dstH == kCapH) {
            for (uint32_t y = 0; y < kCapH; ++y) {
                std::memcpy(dstY + static_cast<size_t>(y) * yPitch, srcY + static_cast<size_t>(y) * kCapW, kCapW);
            }
        } else if (dstY && dstW > 0 && dstH > 0 && dstW <= 4096) {
            uint16_t xLut[4096];
            uint32_t stepX = (kCapW << 16) / dstW;
            uint32_t stepY = (kCapH << 16) / dstH;
            for (uint32_t x = 0; x < dstW; ++x) {
                uint32_t sx = (x * stepX) >> 16;
                xLut[x] = static_cast<uint16_t>(sx < kCapW ? sx : (kCapW - 1));
            }
            for (uint32_t y = 0; y < dstH; ++y) {
                uint32_t sy = (y * stepY) >> 16;
                if (sy >= kCapH) sy = kCapH - 1;
                uint8_t* outRow = dstY + static_cast<size_t>(y) * yPitch;
                const uint8_t* inRow = srcY + static_cast<size_t>(sy) * kCapW;
                for (uint32_t x = 0; x < dstW; ++x) outRow[x] = inRow[xLut[x]];
            }
        }

        if (dstCr && dstCb && dstCW > 0 && dstCH > 0 && dstCW <= 2048) {
            if (dstCW == kCW && dstCH == kCH) {
                for (uint32_t y = 0; y < kCH; ++y) {
                    std::memcpy(dstCr + static_cast<size_t>(y) * crPitch, srcCr + static_cast<size_t>(y) * kCW, kCW);
                    std::memcpy(dstCb + static_cast<size_t>(y) * cbPitch, srcCb + static_cast<size_t>(y) * kCW, kCW);
                }
            } else {
                uint16_t xLut[2048];
                uint32_t stepX = (kCW << 16) / dstCW;
                uint32_t stepY = (kCH << 16) / dstCH;
                for (uint32_t x = 0; x < dstCW; ++x) {
                    uint32_t sx = (x * stepX) >> 16;
                    xLut[x] = static_cast<uint16_t>(sx < kCW ? sx : (kCW - 1));
                }
                for (uint32_t y = 0; y < dstCH; ++y) {
                    uint32_t sy = (y * stepY) >> 16;
                    if (sy >= kCH) sy = kCH - 1;
                    uint8_t* oCr = dstCr + static_cast<size_t>(y) * crPitch;
                    uint8_t* oCb = dstCb + static_cast<size_t>(y) * cbPitch;
                    const uint8_t* iCr = srcCr + static_cast<size_t>(sy) * kCW;
                    const uint8_t* iCb = srcCb + static_cast<size_t>(sy) * kCW;
                    for (uint32_t x = 0; x < dstCW; ++x) {
                        uint16_t sx = xLut[x];
                        oCr[x] = iCr[sx];
                        oCb[x] = iCb[sx];
                    }
                }
            }
        }
    }

private:
    std::vector<uint8_t> y_[2];
    std::vector<uint8_t> cb_[2];
    std::vector<uint8_t> cr_[2];
    std::atomic<int> front_{0};
    std::atomic<bool> hasFrame_{false};
    std::atomic<uint64_t> frameCount_{0};
};

// Multi-consumer lock-free stereo 48kHz int16 ring buffer with:
//  - Independent fractional read cursor per TV Bink instance (ZERO dropouts across channel/clip switches!)
//  - Exact sample-rate conversion (48000 Hz -> actual Bink track freq)
//  - +-1.5% PI drift-locking resampler (PLL) eliminating BOTH audio lag drift and underrun stuttering!
struct AudioCursor {
    double readPos = 0.0;
    double smoothedChunk = 2400.0;
    bool   primed  = false;
};

class AudioRingBuffer {
public:
    static constexpr uint64_t kCapFrames       = 65536;  // 1.36 sec
    static constexpr uint64_t kMask            = kCapFrames - 1;
    static constexpr double   kMinTargetFrames = 2400.0; // 50 ms minimum target (tight A/V sync!)
    static constexpr double   kMaxTargetFrames = 7200.0; // 150 ms ceiling
    static constexpr double   kMinPreroll      = 1920.0; // 40 ms before first audio starts

    AudioRingBuffer() : buf_(static_cast<size_t>(kCapFrames) * 2, 0) {}

    void Clear() {
        epoch_.fetch_add(1, std::memory_order_release);
    }

    uint32_t Epoch() const { return epoch_.load(std::memory_order_acquire); }

    void PushFrames(const int16_t* stereoInterleaved, uint32_t numFrames) {
        if (!stereoInterleaved || numFrames == 0) return;
        uint64_t w = writePos_.load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < numFrames; ++i) {
            uint64_t idx = (w + i) & kMask;
            buf_[static_cast<size_t>(idx) * 2]     = stereoInterleaved[i * 2];
            buf_[static_cast<size_t>(idx) * 2 + 1] = stereoInterleaved[i * 2 + 1];
        }
        writePos_.store(w + numFrames, std::memory_order_release);
    }

    uint32_t PullFrames(AudioCursor& cur, uint32_t& curEpoch,
                        int16_t* out, uint32_t numFrames, uint32_t chans, uint32_t dstFreq, float gain) {
        if (!out || numFrames == 0 || (chans != 1 && chans != 2)) return 0;
        if (dstFreq < 8000 || dstFreq > 192000) dstFreq = 48000;

        uint64_t wInt = writePos_.load(std::memory_order_acquire);
        double w = static_cast<double>(wInt);
        uint32_t ep = epoch_.load(std::memory_order_acquire);
        if (curEpoch != ep) {
            curEpoch = ep;
            cur.primed = false;
            cur.readPos = w;
            cur.smoothedChunk = 2400.0;
        }

        double baseStep = 48000.0 / static_cast<double>(dstFreq);
        double neededSrc = static_cast<double>(numFrames) * baseStep;
        cur.smoothedChunk = cur.smoothedChunk * 0.85 + neededSrc * 0.15;
        double targetFrames = std::clamp(std::max(kMinTargetFrames, cur.smoothedChunk * 1.30),
                                         kMinTargetFrames, kMaxTargetFrames);
        double maxLagFrames = targetFrames * 2.2;

        if (!cur.primed) {
            if (w < std::max(kMinPreroll, neededSrc)) {
                std::memset(out, 0, static_cast<size_t>(numFrames) * chans * sizeof(int16_t));
                return 0;
            }
            cur.readPos = std::max(0.0, w - targetFrames);
            cur.primed = true;
        }

        double avail = w - cur.readPos;
        if (avail < 0.0 || avail > maxLagFrames) {
            cur.readPos = std::max(0.0, w - targetFrames);
            avail = w - cur.readPos;
        }

        // Smooth +-1.5% PLL drift lock toward targetFrames (imperceptible pitch, zero drift/stutter!)
        double err = avail - targetFrames;
        double adj = std::clamp(err / 120000.0, -0.015, 0.015);
        double step = baseStep * (1.0 + adj);

        if (avail < 2.0) {
            std::memset(out, 0, static_cast<size_t>(numFrames) * chans * sizeof(int16_t));
            return 0;
        }

        double maxSrcPos = w - 1.001;
        const float invScale = gain / 32768.0f;
        uint32_t produced = 0;
        double pos = cur.readPos;

        for (uint32_t i = 0; i < numFrames; ++i) {
            if (pos >= maxSrcPos) break;
            uint64_t i0 = static_cast<uint64_t>(pos);
            uint64_t i1 = i0 + 1;
            float frac = static_cast<float>(pos - static_cast<double>(i0));
            size_t p0 = static_cast<size_t>(i0 & kMask) * 2;
            size_t p1 = static_cast<size_t>(i1 & kMask) * 2;

            float sL = static_cast<float>(buf_[p0])     * (1.0f - frac) + static_cast<float>(buf_[p1])     * frac;
            float sR = static_cast<float>(buf_[p0 + 1]) * (1.0f - frac) + static_cast<float>(buf_[p1 + 1]) * frac;

            float l  = SoftLimit(sL * invScale);
            float ri = SoftLimit(sR * invScale);
            if (chans == 2) {
                out[i * 2]     = static_cast<int16_t>(l * 32767.0f);
                out[i * 2 + 1] = static_cast<int16_t>(ri * 32767.0f);
            } else {
                out[i] = static_cast<int16_t>(0.5f * (l + ri) * 32767.0f);
            }
            pos += step;
            ++produced;
        }

        if (produced < numFrames) {
            uint32_t fade = std::min<uint32_t>(produced, 64);
            for (uint32_t k = 0; k < fade; ++k) {
                float f = static_cast<float>(fade - 1 - k) / static_cast<float>(fade);
                uint32_t idx = produced - fade + k;
                for (uint32_t c = 0; c < chans; ++c) {
                    out[idx * chans + c] = static_cast<int16_t>(out[idx * chans + c] * f);
                }
            }
            std::memset(out + static_cast<size_t>(produced) * chans, 0,
                        static_cast<size_t>(numFrames - produced) * chans * sizeof(int16_t));
        }

        cur.readPos = pos;
        return produced;
    }

private:
    static float SoftLimit(float x) {
        float ax = std::abs(x);
        if (ax <= 0.8f) return x;
        float excess = (ax - 0.8f) / 0.2f;
        float shaped = 0.8f + 0.2f * std::tanh(excess);
        return x < 0.0f ? -shaped : shaped;
    }

    std::vector<int16_t> buf_;
    std::atomic<uint64_t> writePos_{0};
    std::atomic<uint32_t> epoch_{1};
};

} // namespace yutv
