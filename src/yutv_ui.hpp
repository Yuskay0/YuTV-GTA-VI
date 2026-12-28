#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>
#include <fstream>
#include <cmath>
#include <algorithm>
#include "../third_party/webview2/WebView2.h"
#include "../third_party/webview2/WebView2EnvironmentOptions.h"
#include "yutv_frame.hpp"
#include "yutv_hook.hpp"
#include "yutv_capture.hpp"
#include "yutv_http.hpp"
#include "yutv_adblock.hpp"
#include "yutv_updater.hpp"
#include "yutv_input_guard.hpp"

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")

namespace yutv {

// Sleek, minimal 1-row dark Chrome-style Microsoft Edge WebView2 browser window for GTA VI Smart TV.
// Features:
//  - Single 44px dark toolbar with custom owner-drawn rounded flat controls & custom volume slider
//  - Built-in YuTV Home start page (YouTube, Twitch, VK Video, RuTube, Kinopoisk, Kick + search)
//  - Full RU + EN localization (auto-detect + live toggle in menu)
//  - Persistent cookies/logins (%LOCALAPPDATA%\YuTV\Profile)
//  - Built-in AdBlock + custom Chrome/Edge browser extensions (%LOCALAPPDATA%\YuTV\Extensions)
//  - Local video files, external window/monitor capture, full-frame video, in-game seek/pause,
//    and read-only GitHub Releases update notification banner.
class YuTvWindow {
public:
    static constexpr int kToolbarH  = 44;
    static constexpr int kBannerH   = 32;
    static constexpr int kIconResId = 101;

    static constexpr UINT WM_TRAYICON       = WM_APP + 10;
    static constexpr UINT WM_TOGGLE_SHOW    = WM_APP + 11;
    static constexpr UINT WM_SYNC_STATUS    = WM_APP + 12;
    static constexpr UINT WM_UPDATE_READY   = WM_APP + 13;
    static constexpr UINT WM_MEDIA_SEEK      = WM_APP + 14;
    static constexpr UINT WM_MEDIA_PLAYPAUSE = WM_APP + 15;
    static constexpr UINT_PTR ID_TIMER_BG    = 1;

    enum ControlId : int {
        ID_BTN_BACK = 1001,
        ID_BTN_FWD,
        ID_BTN_RELOAD,
        ID_BTN_HOME,
        ID_EDIT_URL,
        ID_BTN_FULLVIDEO,
        ID_SLIDER_VOL,
        ID_LABEL_VOL,
        ID_BTN_STREAM_TV,
        ID_BTN_MENU,

        ID_BANNER_TEXT = 1100,
        ID_BANNER_OPEN,
        ID_BANNER_CLOSE,

        ID_MENU_BROWSER = 2001,
        ID_MENU_FILE,
        ID_MENU_WINDOW,
        ID_MENU_3D_AUDIO,
        ID_MENU_ADBLOCK,
        ID_MENU_BILLBOARDS,
        ID_MENU_EXTENSIONS,
        ID_MENU_LANG,
        ID_MENU_CHECK_UPDATE,
        ID_MENU_GITHUB,
        ID_MENU_HIDE,

        ID_TRAY_SHOW = 2101,
        ID_TRAY_STREAM,
        ID_TRAY_AUDIO,
        ID_TRAY_BILLBOARDS,
        ID_TRAY_EXTENSIONS,

        ID_PICK_MONITOR  = 3000,
        ID_PICK_WIN_BASE = 3100,
    };

    YuTvWindow(HMODULE hMod, std::wstring modDir, RuntimeState& state, WindowVideoCapturer& cap,
               LocalMediaServer& media, Logger& log)
        : hMod_(hMod), modDir_(std::move(modDir)), state_(state), cap_(cap), media_(media), log_(log) {}

    ~YuTvWindow() { Stop(); }

    void Start() {
        if (running_.load()) return;
        running_.store(true);
        thread_ = std::thread([this]() { ThreadMain(); });
    }

    void Stop() {
        running_.store(false);
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) PostMessageW(h, WM_CLOSE, 1, 0);
        if (thread_.joinable()) thread_.join();
    }

    void ToggleVisibility() {
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) PostMessageW(h, WM_TOGGLE_SHOW, 0, 0);
    }

    void NotifyStatusChanged() {
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) PostMessageW(h, WM_SYNC_STATUS, 0, 0);
    }

    void SeekVideo(int deltaSeconds) {
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) PostMessageW(h, WM_MEDIA_SEEK, static_cast<WPARAM>(deltaSeconds), 0);
    }

    void TogglePlayPause() {
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) PostMessageW(h, WM_MEDIA_PLAYPAUSE, 0, 0);
    }

private:
    bool Ru() const { return state_.langRu.load(std::memory_order_relaxed); }

    const wchar_t* Tr(const wchar_t* ru, const wchar_t* en) const {
        return Ru() ? ru : en;
    }

    static std::wstring UrlEncodeUtf8(const std::wstring& w) {
        if (w.empty()) return L"";
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string u8(n > 0 ? n - 1 : 0, '\0');
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, u8.data(), n, nullptr, nullptr);
        std::wstring out;
        out.reserve(u8.size() * 2);
        static const wchar_t kHex[] = L"0123456789ABCDEF";
        for (unsigned char c : u8) {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
                out.push_back(static_cast<wchar_t>(c));
            } else if (c == ' ') {
                out.push_back(L'+');
            } else {
                out.push_back(L'%');
                out.push_back(kHex[(c >> 4) & 0xF]);
                out.push_back(kHex[c & 0xF]);
            }
        }
        return out;
    }

    static std::wstring Utf8ToWide(const std::string& s) {
        if (s.empty()) return L"";
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        std::wstring w(n > 0 ? n - 1 : 0, L'\0');
        if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
        return w;
    }

    static std::wstring GetAppBaseDir() {
        wchar_t appData[MAX_PATH] = {};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appData))) {
            std::wstring p = std::wstring(appData) + L"\\YuTV";
            SHCreateDirectoryExW(nullptr, p.c_str(), nullptr);
            return p;
        }
        return L"YuTV_Data";
    }

    static std::wstring GetProfileDir() {
        std::wstring p = GetAppBaseDir() + L"\\Profile";
        SHCreateDirectoryExW(nullptr, p.c_str(), nullptr);
        return p;
    }

    static std::wstring GetExtensionsDir() {
        std::wstring p = GetAppBaseDir() + L"\\Extensions";
        SHCreateDirectoryExW(nullptr, p.c_str(), nullptr);
        std::wstring notePath = p + L"\\README.txt";
        if (GetFileAttributesW(notePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            std::ofstream f(notePath);
            if (f.is_open()) {
                f << "YuTV Browser Extensions Folder\r\n"
                  << "==============================\r\n\r\n"
                  << "Drop unpacked Chrome / Edge extensions here (each in its own subfolder containing manifest.json).\r\n"
                  << "Examples: uBlock Origin, SponsorBlock, 7TV, BetterTTV, FrankerFaceZ.\r\n"
                  << "Restart GTA VI after adding extensions — YuTV loads them automatically.\r\n\r\n"
                  << "Положите сюда распакованные расширения Chrome / Edge (каждое в своей папке с manifest.json).\r\n"
                  << "Например: uBlock Origin, SponsorBlock, 7TV, BetterTTV.\r\n"
                  << "После добавления перезапустите GTA VI — YuTV подхватит их автоматически.\r\n";
            }
        }
        return p;
    }

    int CurrentTopOffset() const {
        return kToolbarH + (bannerVisible_ ? kBannerH : 0);
    }

    std::wstring ResolveStartUrl() const {
        std::string s = state_.startUrl;
        std::string low = s;
        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (low.empty() || low == "home") return media_.HomeUrl(Ru());
        return Utf8ToWide(s);
    }

    static HWND FindGameWindow() {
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

    // Hover tracking for sleek flat owner-drawn buttons
    static LRESULT CALLBACK HoverBtnProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR dwRef) {
        auto* self = reinterpret_cast<YuTvWindow*>(dwRef);
        if (msg == WM_MOUSEMOVE && self) {
            if (self->hoverHwnd_ != h) {
                HWND prev = self->hoverHwnd_;
                self->hoverHwnd_ = h;
                if (prev && IsWindow(prev)) InvalidateRect(prev, nullptr, FALSE);
                InvalidateRect(h, nullptr, FALSE);
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
                TrackMouseEvent(&tme);
            }
        } else if (msg == WM_MOUSELEAVE && self) {
            if (self->hoverHwnd_ == h) {
                self->hoverHwnd_ = nullptr;
                InvalidateRect(h, nullptr, FALSE);
            }
        }
        return DefSubclassProc(h, msg, wp, lp);
    }

    static LRESULT CALLBACK UrlEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR dwRef) {
        auto* self = reinterpret_cast<YuTvWindow*>(dwRef);
        if (msg == WM_KEYDOWN && wp == VK_RETURN && self) {
            self->NavigateFromEdit();
            return 0;
        }
        if ((msg == WM_SETFOCUS || msg == WM_KILLFOCUS) && self) {
            self->urlFocused_ = (msg == WM_SETFOCUS);
            HWND parent = GetParent(h);
            if (parent) InvalidateRect(parent, &self->urlBoxRect_, FALSE);
        }
        return DefSubclassProc(h, msg, wp, lp);
    }

    // Custom sleek dark volume slider (0% .. 400%, click/drag/wheel)
    static LRESULT CALLBACK VolumeSliderProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<YuTvWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        if (!self) return DefWindowProcW(h, msg, wp, lp);

        auto setFromX = [&](int x) {
            RECT rc{};
            GetClientRect(h, &rc);
            int pad = 7;
            int span = std::max<int>(1, static_cast<int>(rc.right - rc.left) - pad * 2);
            float t = std::clamp(static_cast<float>(x - pad) / static_cast<float>(span), 0.0f, 1.0f);
            float vol = std::round(t * 80.0f) * 0.05f; // crisp 5% steps from 0.0 to 4.0
            self->state_.volume.store(vol, std::memory_order_relaxed);
            self->UpdateVolumeLabel();
            InvalidateRect(h, nullptr, FALSE);
        };

        switch (msg) {
            case WM_LBUTTONDOWN:
                SetCapture(h);
                self->sliderDragging_ = true;
                setFromX(GET_X_LPARAM(lp));
                return 0;
            case WM_MOUSEMOVE:
                if (!self->sliderHover_) {
                    self->sliderHover_ = true;
                    TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
                    TrackMouseEvent(&tme);
                    InvalidateRect(h, nullptr, FALSE);
                }
                if (self->sliderDragging_) setFromX(GET_X_LPARAM(lp));
                return 0;
            case WM_LBUTTONUP:
                if (self->sliderDragging_) {
                    self->sliderDragging_ = false;
                    ReleaseCapture();
                    InvalidateRect(h, nullptr, FALSE);
                }
                return 0;
            case WM_MOUSELEAVE:
                self->sliderHover_ = false;
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            case WM_MOUSEWHEEL: {
                int delta = GET_WHEEL_DELTA_WPARAM(wp);
                float cur = self->state_.volume.load(std::memory_order_relaxed);
                cur = std::clamp(cur + (delta > 0 ? 0.10f : -0.10f), 0.0f, 4.0f);
                self->state_.volume.store(cur, std::memory_order_relaxed);
                self->UpdateVolumeLabel();
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(h, &ps);
                RECT rc{};
                GetClientRect(h, &rc);
                FillRect(hdc, &rc, self->bgBrush_);

                int pad = 7;
                int cy = (rc.top + rc.bottom) / 2;
                int x0 = pad;
                int x1 = std::max(x0 + 4, static_cast<int>(rc.right) - pad);
                float norm = std::clamp(self->state_.volume.load(std::memory_order_relaxed) / 4.0f, 0.0f, 1.0f);
                int kx = x0 + static_cast<int>(std::lround(norm * (x1 - x0)));

                // Inactive track
                HBRUSH trackBr = CreateSolidBrush(RGB(44, 49, 68));
                HPEN nullPen = static_cast<HPEN>(GetStockObject(NULL_PEN));
                HGDIOBJ oldP = SelectObject(hdc, nullPen);
                HGDIOBJ oldB = SelectObject(hdc, trackBr);
                RoundRect(hdc, x0, cy - 2, x1 + 1, cy + 3, 4, 4);

                // Active fill
                if (kx > x0 + 1) {
                    HBRUSH accBr = CreateSolidBrush(RGB(255, 36, 87));
                    SelectObject(hdc, accBr);
                    RoundRect(hdc, x0, cy - 2, kx + 1, cy + 3, 4, 4);
                    SelectObject(hdc, trackBr);
                    DeleteObject(accBr);
                }
                SelectObject(hdc, oldB);
                DeleteObject(trackBr);

                // Circular thumb
                int r = (self->sliderHover_ || self->sliderDragging_) ? 6 : 5;
                HBRUSH knobBr = CreateSolidBrush(RGB(246, 248, 255));
                HPEN knobPen = CreatePen(PS_SOLID, 1, self->sliderDragging_ ? RGB(255, 36, 87) : RGB(28, 32, 44));
                SelectObject(hdc, knobPen);
                SelectObject(hdc, knobBr);
                Ellipse(hdc, kx - r, cy - r, kx + r + 1, cy + r + 1);
                SelectObject(hdc, oldP);
                SelectObject(hdc, oldB);
                DeleteObject(knobBr);
                DeleteObject(knobPen);

                EndPaint(h, &ps);
                return 0;
            }
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    static LRESULT CALLBACK StaticWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        auto* self = reinterpret_cast<YuTvWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self) return self->WndProc(h, msg, wp, lp);
        return DefWindowProcW(h, msg, wp, lp);
    }

    void AddTooltip(HWND target, const wchar_t* text) {
        if (!hwndTip_ || !target) return;
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = hwnd_.load();
        ti.uId = reinterpret_cast<UINT_PTR>(target);
        ti.lpszText = const_cast<LPWSTR>(text);
        SendMessageW(hwndTip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    }

    void UpdateTooltip(HWND target, const wchar_t* text) {
        if (!hwndTip_ || !target) return;
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND;
        ti.hwnd = hwnd_.load();
        ti.uId = reinterpret_cast<UINT_PTR>(target);
        ti.lpszText = const_cast<LPWSTR>(text);
        SendMessageW(hwndTip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    }

    void CreateControls(HWND parent) {
        INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_WIN95_CLASSES };
        InitCommonControlsEx(&icc);

        font_ = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        boldFont_ = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        iconFont_ = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Symbol");

        bgBrush_      = CreateSolidBrush(RGB(18, 20, 27));
        editBgBrush_  = CreateSolidBrush(RGB(26, 29, 39));
        bannerBrush_  = CreateSolidBrush(RGB(28, 45, 82));
        bannerOkBrush_= CreateSolidBrush(RGB(22, 62, 44));

        // Register custom volume slider class
        WNDCLASSEXW sc{};
        sc.cbSize = sizeof(sc);
        sc.lpfnWndProc = &VolumeSliderProc;
        sc.hInstance = hMod_;
        sc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_HAND));
        sc.lpszClassName = L"YuTVVolumeSliderClass";
        RegisterClassExW(&sc);

        auto mkBtn = [&](int id, const wchar_t* text, bool visible = true) -> HWND {
            HWND b = CreateWindowExW(0, L"BUTTON", text,
                WS_CHILD | (visible ? WS_VISIBLE : 0) | BS_OWNERDRAW,
                0, 0, 30, 30, parent, reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), hMod_, nullptr);
            SetWindowSubclass(b, &HoverBtnProc, 1, reinterpret_cast<DWORD_PTR>(this));
            return b;
        };

        hwndBtnBack_   = mkBtn(ID_BTN_BACK,   L"\u25C0");
        hwndBtnFwd_    = mkBtn(ID_BTN_FWD,    L"\u25B6");
        hwndBtnReload_ = mkBtn(ID_BTN_RELOAD, L"\u21BB");
        hwndBtnHome_   = mkBtn(ID_BTN_HOME,   L"\u2302");

        hwndUrlEdit_ = CreateWindowExW(0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            0, 0, 300, 20, parent, reinterpret_cast<HMENU>(static_cast<intptr_t>(ID_EDIT_URL)), hMod_, nullptr);
        SendMessageW(hwndUrlEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SetWindowSubclass(hwndUrlEdit_, &UrlEditProc, 2, reinterpret_cast<DWORD_PTR>(this));

        hwndBtnFullVideo_ = mkBtn(ID_BTN_FULLVIDEO, L"\u26F6");

        hwndSliderVol_ = CreateWindowExW(0, L"YuTVVolumeSliderClass", L"",
            WS_CHILD | WS_VISIBLE,
            0, 0, 88, 30, parent, reinterpret_cast<HMENU>(static_cast<intptr_t>(ID_SLIDER_VOL)), hMod_, this);

        hwndLabelVol_ = CreateWindowExW(0, L"STATIC", L"250%",
            WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_LEFT,
            0, 0, 40, 30, parent, reinterpret_cast<HMENU>(static_cast<intptr_t>(ID_LABEL_VOL)), hMod_, nullptr);
        SendMessageW(hwndLabelVol_, WM_SETFONT, reinterpret_cast<WPARAM>(boldFont_), TRUE);

        hwndBtnStream_ = mkBtn(ID_BTN_STREAM_TV, L"TV");
        hwndBtnMenu_   = mkBtn(ID_BTN_MENU,      L"\u2630");

        // Update notification banner (hidden until GitHub returns a newer release)
        hwndBannerText_ = CreateWindowExW(0, L"STATIC", L"",
            WS_CHILD | SS_CENTERIMAGE,
            0, 0, 400, kBannerH, parent,
            reinterpret_cast<HMENU>(static_cast<intptr_t>(ID_BANNER_TEXT)), hMod_, nullptr);
        SendMessageW(hwndBannerText_, WM_SETFONT, reinterpret_cast<WPARAM>(boldFont_), TRUE);

        hwndBannerOpen_  = mkBtn(ID_BANNER_OPEN,  L"GitHub", false);
        hwndBannerClose_ = mkBtn(ID_BANNER_CLOSE, L"\u2715", false);

        // Tooltips
        hwndTip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
            WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            parent, nullptr, hMod_, nullptr);
        if (hwndTip_) {
            AddTooltip(hwndBtnBack_,      L"");
            AddTooltip(hwndBtnFwd_,       L"");
            AddTooltip(hwndBtnReload_,    L"");
            AddTooltip(hwndBtnHome_,      L"");
            AddTooltip(hwndBtnFullVideo_, L"");
            AddTooltip(hwndSliderVol_,    L"");
            AddTooltip(hwndBtnStream_,    L"");
            AddTooltip(hwndBtnMenu_,      L"");
        }

        ApplyLanguageTexts();
    }

    void ApplyLanguageTexts() {
        HWND h = hwnd_.load();
        if (h && IsWindow(h)) {
            SetWindowTextW(h, Tr(
                L"YuTV — GTA VI Smart TV  (F11: окно · F9: ТВ)",
                L"YuTV — GTA VI Smart TV  (F11: window · F9: TV)"));
        }
        if (trayAdded_) {
            wcscpy_s(nid_.szTip, Tr(
                L"YuTV — GTA VI Smart TV (F11: окно, F9: ТВ)",
                L"YuTV — GTA VI Smart TV (F11: window, F9: TV)"));
            Shell_NotifyIconW(NIM_MODIFY, &nid_);
        }
        if (hwndUrlEdit_) {
            const wchar_t* cue = Tr(L"Поиск в Google или адрес сайта (URL)...", L"Search Google or enter any website URL...");
            SendMessageW(hwndUrlEdit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue));
        }
        if (hwndTip_) {
            UpdateTooltip(hwndBtnBack_,      Tr(L"Назад", L"Back"));
            UpdateTooltip(hwndBtnFwd_,       Tr(L"Вперёд", L"Forward"));
            UpdateTooltip(hwndBtnReload_,    Tr(L"Обновить", L"Reload"));
            UpdateTooltip(hwndBtnHome_,      Tr(L"Главная YuTV (сайты и поиск)", L"YuTV Home (sites & search)"));
            UpdateTooltip(hwndBtnFullVideo_, Tr(L"Видео на весь экран телевизора", L"Expand video to full TV frame"));
            UpdateTooltip(hwndSliderVol_,    Tr(L"Громкость 3D-звука телевизора (0–400%)", L"3D TV audio volume (0–400%)"));
            UpdateTooltip(hwndBtnStream_,    Tr(L"Вкл/выкл трансляцию на ТВ в игре (F9)", L"Toggle streaming to in-game TV (F9)"));
            UpdateTooltip(hwndBtnMenu_,      Tr(L"Меню YuTV (файлы, захват, AdBlock, расширения, обновления, GitHub)", L"YuTV Menu (files, capture, AdBlock, extensions, updates, GitHub)"));
        }
        if (bannerVisible_ && hwndBannerText_) {
            UpdateBannerTexts();
        }
        SyncButtons();
    }

    void Layout(int w, int h) {
        const int y = 7;
        const int bh = 30;
        int lx = 8;
        MoveWindow(hwndBtnBack_,   lx, y, 30, bh, TRUE); lx += 34;
        MoveWindow(hwndBtnFwd_,    lx, y, 30, bh, TRUE); lx += 34;
        MoveWindow(hwndBtnReload_, lx, y, 30, bh, TRUE); lx += 34;
        MoveWindow(hwndBtnHome_,   lx, y, 30, bh, TRUE); lx += 38;

        // Right-aligned controls
        const int menuW = 34, tvW = 68, volLblW = 38, sliderW = 90, fullW = 34;
        int rx = w - 8;
        rx -= menuW;   MoveWindow(hwndBtnMenu_,      rx, y, menuW, bh, TRUE); rx -= 6;
        rx -= tvW;     MoveWindow(hwndBtnStream_,    rx, y, tvW, bh, TRUE);   rx -= 10;
        rx -= volLblW; MoveWindow(hwndLabelVol_,     rx, y, volLblW, bh, TRUE); rx -= 4;
        rx -= sliderW; MoveWindow(hwndSliderVol_,    rx, y, sliderW, bh, TRUE); rx -= 10;
        rx -= fullW;   MoveWindow(hwndBtnFullVideo_, rx, y, fullW, bh, TRUE); rx -= 10;

        int urlW = std::max(100, rx - lx);
        urlBoxRect_ = { lx, y, lx + urlW, y + bh };
        MoveWindow(hwndUrlEdit_, lx + 10, y + 6, std::max(60, urlW - 20), bh - 11, TRUE);

        if (bannerVisible_ && hwndBannerText_ && hwndBannerOpen_ && hwndBannerClose_) {
            int closeW = 28, openW = 122;
            MoveWindow(hwndBannerText_, 12, kToolbarH, std::max(100, w - openW - closeW - 30), kBannerH, TRUE);
            MoveWindow(hwndBannerOpen_, w - openW - closeW - 14, kToolbarH + 4, openW, 24, TRUE);
            MoveWindow(hwndBannerClose_, w - closeW - 8, kToolbarH + 4, closeW, 24, TRUE);
        }

        int topOff = CurrentTopOffset();
        if (controller_) {
            RECT bounds{ 0, topOff, w, std::max(topOff + 100, h) };
            controller_->put_Bounds(bounds);
        }
        if (state_.captureMode.load() == 0 && hwnd_.load()) {
            cap_.SetTargetWindow(hwnd_.load(), topOff);
        }
        if (hwnd_.load()) InvalidateRect(hwnd_.load(), nullptr, FALSE);
    }

    void DrawOwnerButton(const DRAWITEMSTRUCT* dis) {
        if (!dis) return;
        HDC hdc = dis->hDC;
        RECT rc = dis->rcItem;
        int id = static_cast<int>(dis->CtlID);
        bool pressed = (dis->itemState & ODS_SELECTED) != 0;
        bool hover = (dis->hwndItem == hoverHwnd_);

        // Paint parent background behind rounded corners
        bool inBanner = (id == ID_BANNER_OPEN || id == ID_BANNER_CLOSE);
        HBRUSH activeBannerBr = (updateInfo_.status == UpdateCheckStatus::UpToDate) ? bannerOkBrush_ : bannerBrush_;
        FillRect(hdc, &rc, inBanner ? activeBannerBr : bgBrush_);

        COLORREF fill   = RGB(28, 31, 42);
        COLORREF border = RGB(44, 49, 66);
        COLORREF fg     = RGB(224, 229, 242);

        if (id == ID_BTN_STREAM_TV) {
            bool on = state_.streamToTv.load(std::memory_order_relaxed);
            if (on) {
                fill   = pressed ? RGB(20, 62, 42) : (hover ? RGB(26, 72, 49) : RGB(20, 52, 37));
                border = RGB(42, 168, 102);
                fg     = RGB(224, 255, 236);
            } else {
                fill   = pressed ? RGB(48, 36, 44) : (hover ? RGB(44, 34, 42) : RGB(32, 28, 36));
                border = RGB(84, 58, 68);
                fg     = RGB(170, 174, 188);
            }
        } else if (id == ID_BTN_FULLVIDEO && fullVideoOn_) {
            fill   = pressed ? RGB(180, 24, 62) : (hover ? RGB(248, 52, 98) : RGB(224, 34, 80));
            border = RGB(255, 78, 118);
            fg     = RGB(255, 255, 255);
        } else if (id == ID_BANNER_OPEN) {
            fill   = pressed ? RGB(200, 26, 70) : (hover ? RGB(255, 56, 102) : RGB(230, 36, 84));
            border = fill;
            fg     = RGB(255, 255, 255);
        } else if (id == ID_BANNER_CLOSE) {
            fill   = pressed ? RGB(54, 78, 126) : (hover ? RGB(44, 66, 110) : RGB(28, 45, 82));
            border = hover ? RGB(90, 120, 180) : fill;
            fg     = RGB(220, 230, 248);
        } else {
            if (pressed)      { fill = RGB(52, 58, 78); border = RGB(88, 98, 130); }
            else if (hover)   { fill = RGB(40, 45, 62); border = RGB(68, 76, 102); }
        }

        HBRUSH br = CreateSolidBrush(fill);
        HPEN pen  = CreatePen(PS_SOLID, 1, border);
        HGDIOBJ oldB = SelectObject(hdc, br);
        HGDIOBJ oldP = SelectObject(hdc, pen);
        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 8, 8);
        SelectObject(hdc, oldB);
        SelectObject(hdc, oldP);
        DeleteObject(br);
        DeleteObject(pen);

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, fg);

        if (id == ID_BTN_STREAM_TV) {
            bool on = state_.streamToTv.load(std::memory_order_relaxed);
            HBRUSH dotBr = CreateSolidBrush(on ? RGB(46, 224, 120) : RGB(140, 126, 138));
            HPEN nullPen = static_cast<HPEN>(GetStockObject(NULL_PEN));
            oldB = SelectObject(hdc, dotBr);
            oldP = SelectObject(hdc, nullPen);
            int cy = (rc.top + rc.bottom) / 2;
            Ellipse(hdc, rc.left + 11, cy - 4, rc.left + 20, cy + 5);
            SelectObject(hdc, oldB);
            SelectObject(hdc, oldP);
            DeleteObject(dotBr);

            RECT tr = rc;
            tr.left += 18;
            HGDIOBJ oldF = SelectObject(hdc, boldFont_);
            const wchar_t* lbl = Ru() ? L"ТВ" : L"TV";
            DrawTextW(hdc, lbl, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, oldF);
            return;
        }

        wchar_t text[64] = {};
        GetWindowTextW(dis->hwndItem, text, 64);
        bool isIcon = (id == ID_BTN_BACK || id == ID_BTN_FWD || id == ID_BTN_RELOAD ||
                       id == ID_BTN_HOME || id == ID_BTN_FULLVIDEO || id == ID_BTN_MENU || id == ID_BANNER_CLOSE);
        HGDIOBJ oldF = SelectObject(hdc, isIcon ? iconFont_ : boldFont_);
        DrawTextW(hdc, text, -1, const_cast<RECT*>(&rc), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldF);
    }

    void UpdateVolumeLabel() {
        if (!hwndLabelVol_) return;
        int pct = std::clamp(static_cast<int>(std::lround(state_.volume.load() * 100.0f)), 0, 400);
        wchar_t buf[32];
        swprintf_s(buf, L"%d%%", pct);
        SetWindowTextW(hwndLabelVol_, buf);
    }

    void SyncButtons() {
        if (hwndBtnStream_)    InvalidateRect(hwndBtnStream_, nullptr, FALSE);
        if (hwndBtnFullVideo_) InvalidateRect(hwndBtnFullVideo_, nullptr, FALSE);
        if (hwndSliderVol_)    InvalidateRect(hwndSliderVol_, nullptr, FALSE);
        UpdateVolumeLabel();
    }

    void UpdateBannerTexts() {
        if (!hwndBannerText_) return;
        std::wstring text;
        if (updateInfo_.status == UpdateCheckStatus::UpdateAvailable) {
            text = Ru()
                ? (L"Доступна новая версия YuTV " + Utf8ToWide(updateInfo_.version) + L" (у вас v" + Utf8ToWide(kYuTvVersion) + L")")
                : (L"New YuTV version " + Utf8ToWide(updateInfo_.version) + L" available (current v" + Utf8ToWide(kYuTvVersion) + L")");
        } else if (updateInfo_.status == UpdateCheckStatus::UpToDate) {
            text = Ru()
                ? (L"У вас установлена последняя версия YuTV v" + Utf8ToWide(kYuTvVersion) + L" \u2713")
                : (L"You have the latest version of YuTV v" + Utf8ToWide(kYuTvVersion) + L" \u2713");
        } else {
            text = Tr(L"Не удалось проверить обновления на GitHub", L"Could not check GitHub for updates");
        }
        SetWindowTextW(hwndBannerText_, text.c_str());
        SetWindowTextW(hwndBannerOpen_, Tr(L"Открыть GitHub", L"Open GitHub"));
    }

    void ShowUpdateBanner(const UpdateInfo& info) {
        updateInfo_ = info;
        bannerVisible_ = true;
        UpdateBannerTexts();
        ShowWindow(hwndBannerText_, SW_SHOW);
        ShowWindow(hwndBannerOpen_, SW_SHOW);
        ShowWindow(hwndBannerClose_, SW_SHOW);
        RECT rc{};
        GetClientRect(hwnd_.load(), &rc);
        Layout(rc.right - rc.left, rc.bottom - rc.top);
        InvalidateRect(hwnd_.load(), nullptr, TRUE);
    }

    void DismissUpdateBanner() {
        bannerVisible_ = false;
        ShowWindow(hwndBannerText_, SW_HIDE);
        ShowWindow(hwndBannerOpen_, SW_HIDE);
        ShowWindow(hwndBannerClose_, SW_HIDE);
        RECT rc{};
        GetClientRect(hwnd_.load(), &rc);
        Layout(rc.right - rc.left, rc.bottom - rc.top);
        InvalidateRect(hwnd_.load(), nullptr, TRUE);
    }

    bool IsOnHomePage() const {
        return currentUrl_.empty() ||
               (currentUrl_.find(L"/home") != std::wstring::npos &&
                currentUrl_.find(L"127.0.0.1") != std::wstring::npos);
    }

    bool NeedsBackgroundCapture() const {
        if (!state_.streamToTv.load(std::memory_order_relaxed)) return false;
        if (state_.captureMode.load(std::memory_order_relaxed) != 0) return false;
        uint64_t now = GetTickCount64();
        bool tvActive = (now - state_.lastTvVideoMs.load(std::memory_order_relaxed) < 5000);
        bool bbActive = state_.streamToBillboards.load(std::memory_order_relaxed) &&
                        (now - state_.lastBillboardVideoMs.load(std::memory_order_relaxed) < 5000);
        return tvActive || bbActive;
    }

    void RestoreGameFocusIfStolen() {
        HWND h = hwnd_.load();
        if (!h || visibleToUser_) return;
        HWND fg = GetForegroundWindow();
        bool ours = (fg == h || (fg && IsChild(h, fg)));
        if (!ours && fg && webviewPid_ != 0) {
            DWORD fpid = 0;
            GetWindowThreadProcessId(fg, &fpid);
            if (fpid == webviewPid_) ours = true;
        }
        if (ours) {
            HWND game = FindGameWindow();
            if (game && game != fg) SetForegroundWindow(game);
        }
    }

    // Completely hide YuTvWindow (SW_HIDE + WebView2 invisible): zero popup, zero taskbar, zero focus steal!
    void HideCompletely() {
        HWND h = hwnd_.load();
        if (!h || !IsWindow(h)) return;
        bgCaptureShown_ = false;
        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        ex &= ~WS_EX_APPWINDOW;
        ex |= (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT);
        SetWindowLongPtrW(h, GWL_EXSTYLE, ex);
        if (controller_) controller_->put_IsVisible(FALSE);
        ShowWindow(h, SW_HIDE);
        RestoreGameFocusIfStolen();
    }

    // Place YuTvWindow invisibly right behind GTA VI's game window so WGC & media playback keep
    // running smoothly while GTA VI stays 100% in front and focused!
    void TuckBehindGame() {
        HWND h = hwnd_.load();
        if (!h || !IsWindow(h)) return;
        HWND game = FindGameWindow();
        if (!game) {
            HideCompletely();
            return;
        }

        RECT gameRc{};
        GetWindowRect(game, &gameRc);
        int gw = std::max<int>(320, static_cast<int>(gameRc.right - gameRc.left));
        int gh = std::max<int>(240, static_cast<int>(gameRc.bottom - gameRc.top));
        int w = std::min<int>(1280, gw);
        int hh = std::min<int>(720 + kToolbarH + 39, gh);
        int x = gameRc.left + (gw - w) / 2;
        int y = gameRc.top + (gh - hh) / 2;

        bool wasHidden = !bgCaptureShown_ || !IsWindowVisible(h);

        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        ex &= ~WS_EX_APPWINDOW;
        ex |= (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT);
        SetWindowLongPtrW(h, GWL_EXSTYLE, ex);

        // Atomic single SetWindowPos: shows window directly behind GTA VI with zero 1-frame flash!
        SetWindowPos(h, game, x, y, w, hh, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
        if (controller_) controller_->put_IsVisible(TRUE);
        bgCaptureShown_ = true;
        if (wasHidden && state_.captureMode.load(std::memory_order_relaxed) == 0) {
            cap_.SetTargetWindow(h, CurrentTopOffset());
        }
        RestoreGameFocusIfStolen();
    }

    void UpdateBackgroundCaptureState() {
        if (visibleToUser_) return;
        bool needBg = NeedsBackgroundCapture() || !IsOnHomePage();
        if (needBg) {
            if (!bgCaptureShown_) {
                TuckBehindGame();
            } else {
                // Keep tucked behind GTA VI if z-order ever shifted
                HWND h = hwnd_.load();
                HWND game = FindGameWindow();
                if (h && game && IsWindowVisible(h)) {
                    SetWindowPos(h, game, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                }
            }
        } else if (bgCaptureShown_) {
            HideCompletely();
        }
    }

    void ShowToUser(bool show) {
        HWND h = hwnd_.load();
        if (!h || !IsWindow(h)) return;

        if (!show && visibleToUser_) {
            RECT rc{};
            if (GetWindowRect(h, &rc) && (rc.right - rc.left) >= 400 && (rc.bottom - rc.top) >= 300) {
                savedUserRect_ = rc;
                hasSavedUserRect_ = true;
            }
        }

        visibleToUser_ = show;
        if (show) GameInputGuard::CaptureFrozenCursor();
        state_.uiVisible.store(show, std::memory_order_release);

        if (show) {
            ClipCursor(nullptr);
            while (ShowCursor(TRUE) < 0) {}

            bgCaptureShown_ = false;
            LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
            ex &= ~(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT);
            ex |= WS_EX_APPWINDOW;
            SetWindowLongPtrW(h, GWL_EXSTYLE, ex);

            if (hasSavedUserRect_) {
                SetWindowPos(h, HWND_TOPMOST,
                    savedUserRect_.left, savedUserRect_.top,
                    savedUserRect_.right - savedUserRect_.left,
                    savedUserRect_.bottom - savedUserRect_.top,
                    SWP_SHOWWINDOW | SWP_FRAMECHANGED);
            } else {
                int winW = 1280;
                int winH = 720 + kToolbarH + 39;
                int scrW = GetSystemMetrics(SM_CXSCREEN);
                int scrH = GetSystemMetrics(SM_CYSCREEN);
                int posX = std::max(0, (scrW - winW) / 2);
                int posY = std::max(0, (scrH - winH) / 2);
                SetWindowPos(h, HWND_TOPMOST, posX, posY, winW, winH, SWP_SHOWWINDOW | SWP_FRAMECHANGED);
            }
            ShowWindow(h, SW_SHOW);
            SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            if (controller_) controller_->put_IsVisible(TRUE);
            SetForegroundWindow(h);
            SyncButtons();
        } else {
            if (NeedsBackgroundCapture() || !IsOnHomePage()) {
                TuckBehindGame();
            } else {
                HideCompletely();
            }
            HWND game = FindGameWindow();
            if (game && GetForegroundWindow() != game) SetForegroundWindow(game);
        }
    }

    void Navigate(const std::wstring& url) {
        currentUrl_ = url;
        fullVideoOn_ = false;
        SetSourceBrowser();
        if (webview_) webview_->Navigate(url.c_str());
        if (hwndUrlEdit_) {
            bool isHome = (url.find(L"/home") != std::wstring::npos && url.find(L"127.0.0.1") != std::wstring::npos);
            SetWindowTextW(hwndUrlEdit_, isHome ? L"" : url.c_str());
        }
        SyncButtons();
    }

    void NavigateFromEdit() {
        if (!hwndUrlEdit_) return;
        wchar_t buf[2048] = {};
        GetWindowTextW(hwndUrlEdit_, buf, 2048);
        std::wstring s(buf);
        while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
        while (!s.empty() && iswspace(s.back())) s.pop_back();
        if (s.empty()) {
            Navigate(media_.HomeUrl(Ru()));
            return;
        }

        bool hasScheme = (s.find(L"://") != std::wstring::npos);
        bool looksLikeHost = (s.find(L'.') != std::wstring::npos && s.find(L' ') == std::wstring::npos);
        if (!hasScheme) {
            if (looksLikeHost) {
                s = L"https://" + s;
            } else {
                s = L"https://www.google.com/search?q=" + UrlEncodeUtf8(s);
            }
        }
        Navigate(s);
    }

    void SetSourceBrowser() {
        state_.captureMode.store(0);
        cap_.SetTargetWindow(hwnd_.load(), CurrentTopOffset());
        if (webviewPid_ != 0) state_.targetAudioPid.store(webviewPid_);
        SyncButtons();
    }

    void OpenLocalVideoFile() {
        wchar_t fileBuf[MAX_PATH * 2] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd_.load();
        ofn.lpstrFilter = Ru()
            ? L"Видеофайлы (*.mp4;*.mkv;*.webm;*.mov;*.m4v)\0*.mp4;*.mkv;*.webm;*.mov;*.m4v\0Все файлы (*.*)\0*.*\0"
            : L"Video files (*.mp4;*.mkv;*.webm;*.mov;*.m4v)\0*.mp4;*.mkv;*.webm;*.mov;*.m4v\0All files (*.*)\0*.*\0";
        ofn.lpstrFile = fileBuf;
        ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        ofn.lpstrTitle = Tr(L"YuTV — Выберите видеофайл", L"YuTV — Select Video File");

        if (GetOpenFileNameW(&ofn)) {
            std::wstring url = media_.SetFile(fileBuf);
            log_.Printf("ui: local media file loaded -> %ls", url.c_str());
            Navigate(url);
        }
    }

    void ShowMainMenu() {
        int mode = state_.captureMode.load();
        HMENU menu = CreatePopupMenu();

        AppendMenuW(menu, MF_STRING | (mode == 0 ? MF_CHECKED : 0), ID_MENU_BROWSER,
                    Tr(L"Браузер (Главная YuTV)", L"Browser (YuTV Home)"));
        AppendMenuW(menu, MF_STRING, ID_MENU_FILE,
                    Tr(L"Открыть видеофайл...", L"Open Local Video File..."));
        AppendMenuW(menu, MF_STRING | (mode != 0 ? MF_CHECKED : 0), ID_MENU_WINDOW,
                    Tr(L"Захват окна / экрана...", L"Capture Window / Screen..."));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

        AppendMenuW(menu, MF_STRING | (state_.spatialAudio.load() ? MF_CHECKED : 0), ID_MENU_3D_AUDIO,
                    Tr(L"3D-звук из телевизора", L"3D Spatial TV Audio"));
        AppendMenuW(menu, MF_STRING | (state_.adblockEnabled.load() ? MF_CHECKED : 0), ID_MENU_ADBLOCK,
                    Tr(L"Блокировка рекламы (AdBlock)", L"Built-in AdBlock"));
        AppendMenuW(menu, MF_STRING | (state_.streamToBillboards.load() ? MF_CHECKED : 0), ID_MENU_BILLBOARDS,
                    Tr(L"Стримить на анимированные билборды (без звука)", L"Stream to Animated Billboards (video only)"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

        AppendMenuW(menu, MF_STRING, ID_MENU_EXTENSIONS,
                    Tr(L"Папка расширений Chrome / Edge...", L"Chrome / Edge Extensions Folder..."));
        AppendMenuW(menu, MF_STRING, ID_MENU_LANG,
                    Ru() ? L"Language: Switch to English" : L"Язык: Переключить на Русский");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

        AppendMenuW(menu, MF_STRING, ID_MENU_CHECK_UPDATE,
                    Tr(L"Проверить обновления...", L"Check for Updates..."));
        AppendMenuW(menu, MF_STRING, ID_MENU_GITHUB,
                    Tr(L"Страница мода на GitHub", L"Open GitHub Repository"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

        AppendMenuW(menu, MF_STRING, ID_MENU_HIDE,
                    Tr(L"Скрыть окно (F11)", L"Hide Window (F11)"));

        RECT rc{};
        GetWindowRect(hwndBtnMenu_, &rc);
        TrackPopupMenu(menu, TPM_RIGHTALIGN | TPM_TOPALIGN, rc.right, rc.bottom + 4, 0, hwnd_.load(), nullptr);
        DestroyMenu(menu);
    }

    void ShowWindowPickerMenu() {
        pickedWindows_.clear();
        struct EnumCtx {
            HWND selfHwnd;
            DWORD selfPid;
            std::vector<std::pair<HWND, std::wstring>>* list;
        } ctx{ hwnd_.load(), GetCurrentProcessId(), &pickedWindows_ };

        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lp);
            if (h == c->selfHwnd || !IsWindowVisible(h) || IsIconic(h)) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == c->selfPid) return TRUE;
            int len = GetWindowTextLengthW(h);
            if (len <= 0) return TRUE;
            std::wstring title(len + 1, L'\0');
            GetWindowTextW(h, title.data(), len + 1);
            title.resize(len);
            DWORD cloaked = 0;
            DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
            if (cloaked) return TRUE;
            RECT rc{};
            GetWindowRect(h, &rc);
            if ((rc.right - rc.left) < 160 || (rc.bottom - rc.top) < 100) return TRUE;
            if (title.size() > 64) title = title.substr(0, 61) + L"...";
            c->list->push_back({h, title});
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));

        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, ID_PICK_MONITOR,
                    Tr(L"Весь основной экран (Монитор)", L"Entire Primary Monitor"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        for (size_t i = 0; i < pickedWindows_.size() && i < 40; ++i) {
            AppendMenuW(menu, MF_STRING, ID_PICK_WIN_BASE + static_cast<UINT>(i), pickedWindows_[i].second.c_str());
        }
        if (pickedWindows_.empty()) {
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0,
                        Tr(L"(Нет других открытых окон)", L"(No other visible windows)"));
        }

        RECT rc{};
        GetWindowRect(hwndBtnMenu_, &rc);
        TrackPopupMenu(menu, TPM_RIGHTALIGN | TPM_TOPALIGN, rc.right, rc.bottom + 4, 0, hwnd_.load(), nullptr);
        DestroyMenu(menu);
    }

    void ToggleFullVideoMode() {
        if (!webview_) return;
        fullVideoOn_ = !fullVideoOn_;
        if (fullVideoOn_) {
            static const wchar_t* kExpandJs = LR"JS(
(() => {
  if (document.getElementById('__yutv_full_style')) return;
  const st = document.createElement('style');
  st.id = '__yutv_full_style';
  st.textContent = `
    html, body { overflow: hidden !important; background: #000 !important; }
    .__yutv_fs_target {
      position: fixed !important; inset: 0 !important;
      width: 100vw !important; height: 100vh !important;
      max-width: 100vw !important; max-height: 100vh !important;
      z-index: 2147483647 !important; background: #000 !important;
      margin: 0 !important; padding: 0 !important;
    }
    .__yutv_fs_target video {
      width: 100% !important; height: 100% !important;
      object-fit: contain !important;
    }
  `;
  document.head.appendChild(st);
  const selectors = [
    '#movie_player',
    '.video-player__container',
    '[data-a-target="video-player"]',
    '.videoplayer',
    '.vk_video_player',
    'video'
  ];
  let best = null;
  for (const sel of selectors) {
    const els = document.querySelectorAll(sel);
    for (const el of els) {
      const r = el.getBoundingClientRect();
      if (r.width >= 200 && r.height >= 120) { best = el; break; }
    }
    if (best) break;
  }
  if (best) best.classList.add('__yutv_fs_target');
})();
)JS";
            webview_->ExecuteScript(kExpandJs, nullptr);
        } else {
            static const wchar_t* kRestoreJs = LR"JS(
(() => {
  const st = document.getElementById('__yutv_full_style');
  if (st) st.remove();
  document.querySelectorAll('.__yutv_fs_target').forEach(e => e.classList.remove('__yutv_fs_target'));
})();
)JS";
            webview_->ExecuteScript(kRestoreJs, nullptr);
        }
        SyncButtons();
    }

    // Execute in-game media seek / play-pause on active HTML5 <video> with subtle on-TV toast
    void ExecuteMediaSeek(int deltaSec) {
        if (!webview_) return;
        wchar_t js[2048];
        const wchar_t* label = (deltaSec < 0)
            ? (Ru() ? L"\u23EA -5 сек" : L"\u23EA -5s")
            : (Ru() ? L"\u23E9 +5 сек" : L"\u23E9 +5s");
        swprintf_s(js, LR"JS(
(() => {
  const pick = (doc) => {
    const vids = Array.from(doc.querySelectorAll('video'));
    let best = null, area = 0;
    for (const v of vids) {
      const r = v.getBoundingClientRect();
      const a = r.width * r.height;
      if (a > area) { area = a; best = v; }
    }
    if (best) return best;
    for (const f of doc.querySelectorAll('iframe')) {
      try { if (f.contentDocument) { const iv = pick(f.contentDocument); if (iv) return iv; } } catch {}
    }
    return null;
  };
  const v = pick(document);
  if (!v) return;
  if (isFinite(v.currentTime)) {
    const t = Math.max(0, v.currentTime + (%d));
    v.currentTime = isFinite(v.duration) ? Math.min(v.duration, t) : t;
  }
  let el = document.getElementById('__yutv_osd');
  if (!el) {
    el = document.createElement('div');
    el.id = '__yutv_osd';
    el.style.cssText = 'position:fixed;bottom:48px;right:48px;z-index:2147483647;background:rgba(12,14,20,0.84);color:#fff;font:700 28px "Segoe UI",sans-serif;padding:12px 22px;border-radius:10px;border:1px solid rgba(255,255,255,0.16);pointer-events:none;transition:opacity .25s;';
    document.body.appendChild(el);
  }
  el.textContent = '%s';
  el.style.opacity = '1';
  clearTimeout(window.__yutv_osd_t);
  window.__yutv_osd_t = setTimeout(() => { el.style.opacity = '0'; }, 1100);
})();
)JS", deltaSec, label);
        webview_->ExecuteScript(js, nullptr);
    }

    void ExecuteMediaPlayPause() {
        if (!webview_) return;
        wchar_t js[2048];
        const wchar_t* lblPause = Ru() ? L"\u23F8 Пауза" : L"\u23F8 Paused";
        const wchar_t* lblPlay  = Ru() ? L"\u25B6 Воспроизведение" : L"\u25B6 Playing";
        swprintf_s(js, LR"JS(
(() => {
  const pick = (doc) => {
    const vids = Array.from(doc.querySelectorAll('video'));
    let best = null, area = 0;
    for (const v of vids) {
      const r = v.getBoundingClientRect();
      const a = r.width * r.height;
      if (a > area) { area = a; best = v; }
    }
    if (best) return best;
    for (const f of doc.querySelectorAll('iframe')) {
      try { if (f.contentDocument) { const iv = pick(f.contentDocument); if (iv) return iv; } } catch {}
    }
    return null;
  };
  const v = pick(document);
  if (!v) return;
  let txt;
  if (v.paused) { v.play().catch(()=>{}); txt = '%s'; }
  else { v.pause(); txt = '%s'; }
  let el = document.getElementById('__yutv_osd');
  if (!el) {
    el = document.createElement('div');
    el.id = '__yutv_osd';
    el.style.cssText = 'position:fixed;bottom:48px;right:48px;z-index:2147483647;background:rgba(12,14,20,0.84);color:#fff;font:700 28px "Segoe UI",sans-serif;padding:12px 22px;border-radius:10px;border:1px solid rgba(255,255,255,0.16);pointer-events:none;transition:opacity .25s;';
    document.body.appendChild(el);
  }
  el.textContent = txt;
  el.style.opacity = '1';
  clearTimeout(window.__yutv_osd_t);
  window.__yutv_osd_t = setTimeout(() => { el.style.opacity = '0'; }, 1100);
})();
)JS", lblPlay, lblPause);
        webview_->ExecuteScript(js, nullptr);
    }

    void LoadBrowserExtensions(ICoreWebView2* wv) {
        if (!wv) return;
        Microsoft::WRL::ComPtr<ICoreWebView2_13> wv13;
        if (FAILED(wv->QueryInterface(IID_PPV_ARGS(&wv13))) || !wv13) return;
        Microsoft::WRL::ComPtr<ICoreWebView2Profile> prof;
        if (FAILED(wv13->get_Profile(&prof)) || !prof) return;
        Microsoft::WRL::ComPtr<ICoreWebView2Profile7> prof7;
        if (FAILED(prof.As(&prof7)) || !prof7) return;

        std::vector<std::wstring> roots = { GetExtensionsDir(), modDir_ + L"\\yutv_extensions" };
        for (const auto& root : roots) {
            WIN32_FIND_DATAW fd{};
            HANDLE hFind = FindFirstFileW((root + L"\\*").c_str(), &fd);
            if (hFind == INVALID_HANDLE_VALUE) continue;
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                std::wstring extDir = root + L"\\" + fd.cFileName;
                std::wstring manifest = extDir + L"\\manifest.json";
                if (GetFileAttributesW(manifest.c_str()) == INVALID_FILE_ATTRIBUTES) continue;

                prof7->AddBrowserExtension(
                    extDir.c_str(),
                    Microsoft::WRL::Callback<ICoreWebView2ProfileAddBrowserExtensionCompletedHandler>(
                        [this, extDir](HRESULT hr, ICoreWebView2BrowserExtension* ext) -> HRESULT {
                            if (SUCCEEDED(hr) && ext) {
                                LPWSTR name = nullptr;
                                ext->get_Name(&name);
                                log_.Printf("ui: loaded extension '%ls' from %ls",
                                    name ? name : L"?", extDir.c_str());
                                if (name) CoTaskMemFree(name);
                            } else {
                                log_.Printf("ui: failed to load extension %ls (hr=0x%08X)",
                                    extDir.c_str(), static_cast<unsigned>(hr));
                            }
                            return S_OK;
                        }).Get());
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
    }

    void InitWebView2(HWND hwnd) {
        std::wstring profile = GetProfileDir();
        GetExtensionsDir();

        auto opts = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
        if (opts) {
            opts->put_AreBrowserExtensionsEnabled(TRUE);
            // Keep <video> decoding & compositor frames running at full FPS while tucked behind GTA VI!
            opts->put_AdditionalBrowserArguments(
                L"--disable-backgrounding-occluded-windows "
                L"--disable-renderer-backgrounding "
                L"--disable-background-timer-throttling "
                L"--disable-features=CalculateNativeWinOcclusion,IntensiveWakeUpThrottling,HardwareMediaKeyHandling");
        }

        HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, profile.c_str(), opts.Get(),
            Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [this, hwnd](HRESULT res, ICoreWebView2Environment* env) -> HRESULT {
                    if (FAILED(res) || !env) {
                        log_.Printf("ui: CreateCoreWebView2Environment failed (hr=0x%08X)", static_cast<unsigned>(res));
                        return S_OK;
                    }
                    env_ = env;
                    env->CreateCoreWebView2Controller(
                        hwnd,
                        Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                            [this, hwnd](HRESULT cres, ICoreWebView2Controller* ctrl) -> HRESULT {
                                if (FAILED(cres) || !ctrl) {
                                    log_.Printf("ui: CreateCoreWebView2Controller failed (hr=0x%08X)", static_cast<unsigned>(cres));
                                    return S_OK;
                                }
                                controller_ = ctrl;
                                controller_->get_CoreWebView2(&webview_);
                                controller_->put_IsVisible((visibleToUser_ || bgCaptureShown_) ? TRUE : FALSE);
                                RestoreGameFocusIfStolen();

                                RECT rc{};
                                GetClientRect(hwnd, &rc);
                                Layout(rc.right - rc.left, rc.bottom - rc.top);

                                if (webview_) {
                                    UINT32 bpid = 0;
                                    if (SUCCEEDED(webview_->get_BrowserProcessId(&bpid)) && bpid != 0) {
                                        webviewPid_ = bpid;
                                        state_.webviewPid.store(bpid, std::memory_order_relaxed);
                                        if (state_.captureMode.load() == 0) state_.targetAudioPid.store(bpid);
                                        log_.Printf("ui: WebView2 ready (browserPid=%u)", static_cast<unsigned>(bpid));
                                    }

                                    LoadBrowserExtensions(webview_.Get());

                                    // Built-in network & DOM AdBlock
                                    webview_->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
                                    EventRegistrationToken tokAd{};
                                    webview_->add_WebResourceRequested(
                                        Microsoft::WRL::Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                                            [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                                                if (!state_.adblockEnabled.load(std::memory_order_relaxed) || !args || !env_) return S_OK;
                                                Microsoft::WRL::ComPtr<ICoreWebView2WebResourceRequest> req;
                                                if (FAILED(args->get_Request(&req)) || !req) return S_OK;
                                                LPWSTR uri = nullptr;
                                                if (FAILED(req->get_Uri(&uri)) || !uri) return S_OK;
                                                bool block = AdBlocker::ShouldBlockUrl(uri);
                                                CoTaskMemFree(uri);
                                                if (block) {
                                                    Microsoft::WRL::ComPtr<ICoreWebView2WebResourceResponse> resp;
                                                    if (SUCCEEDED(env_->CreateWebResourceResponse(
                                                            nullptr, 204, L"No Content", L"", &resp)) && resp) {
                                                        args->put_Response(resp.Get());
                                                    }
                                                }
                                                return S_OK;
                                            }).Get(),
                                        &tokAd);

                                    if (state_.adblockEnabled.load()) {
                                        webview_->AddScriptToExecuteOnDocumentCreated(AdBlocker::PageAdSkipScript(), nullptr);
                                    }

                                    EventRegistrationToken tok{};
                                    webview_->add_SourceChanged(
                                        Microsoft::WRL::Callback<ICoreWebView2SourceChangedEventHandler>(
                                            [this](ICoreWebView2* sender, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
                                                LPWSTR uri = nullptr;
                                                if (sender && SUCCEEDED(sender->get_Source(&uri)) && uri) {
                                                    currentUrl_ = uri;
                                                    bool isHome = (currentUrl_.find(L"/home") != std::wstring::npos &&
                                                                   currentUrl_.find(L"127.0.0.1") != std::wstring::npos);
                                                    if (hwndUrlEdit_) SetWindowTextW(hwndUrlEdit_, isHome ? L"" : uri);
                                                    CoTaskMemFree(uri);
                                                }
                                                fullVideoOn_ = false;
                                                SyncButtons();
                                                return S_OK;
                                            }).Get(),
                                        &tok);

                                    EventRegistrationToken tokNW{};
                                    webview_->add_NewWindowRequested(
                                        Microsoft::WRL::Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                            [this](ICoreWebView2* sender, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                                LPWSTR uri = nullptr;
                                                if (args && SUCCEEDED(args->get_Uri(&uri)) && uri) {
                                                    args->put_Handled(TRUE);
                                                    if (sender) sender->Navigate(uri);
                                                    CoTaskMemFree(uri);
                                                }
                                                return S_OK;
                                            }).Get(),
                                        &tokNW);

                                    Navigate(ResolveStartUrl());
                                }

                                cap_.SetTargetWindow(hwnd, CurrentTopOffset());
                                RestoreGameFocusIfStolen();
                                return S_OK;
                            }).Get());
                    return S_OK;
                }).Get());
        if (FAILED(hr)) {
            log_.Printf("ui: CreateCoreWebView2EnvironmentWithOptions failed (hr=0x%08X)", static_cast<unsigned>(hr));
        }
    }

    HICON LoadAppIcon(int size) {
        HICON ic = reinterpret_cast<HICON>(LoadImageW(
            hMod_, MAKEINTRESOURCEW(kIconResId), IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
        if (!ic) ic = LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
        return ic;
    }

    void AddTrayIcon(HWND hwnd) {
        nid_.cbSize = sizeof(nid_);
        nid_.hWnd = hwnd;
        nid_.uID = 1;
        nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid_.uCallbackMessage = WM_TRAYICON;
        nid_.hIcon = iconSmall_ ? iconSmall_ : LoadAppIcon(16);
        wcscpy_s(nid_.szTip, Tr(
            L"YuTV — GTA VI Smart TV (F11: окно, F9: ТВ)",
            L"YuTV — GTA VI Smart TV (F11: window, F9: TV)"));
        Shell_NotifyIconW(NIM_ADD, &nid_);
        trayAdded_ = true;
    }

    void RemoveTrayIcon() {
        if (trayAdded_) {
            Shell_NotifyIconW(NIM_DELETE, &nid_);
            trayAdded_ = false;
        }
    }

    void ShowTrayMenu(HWND hwnd) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW,
                    visibleToUser_ ? Tr(L"Скрыть окно YuTV (F11)", L"Hide YuTV Window (F11)")
                                   : Tr(L"Открыть окно YuTV (F11)", L"Open YuTV Window (F11)"));
        AppendMenuW(menu, MF_STRING | (state_.streamToTv.load() ? MF_CHECKED : 0),
                    ID_TRAY_STREAM, Tr(L"Транслировать на ТВ (F9)", L"Stream to TV (F9)"));
        AppendMenuW(menu, MF_STRING | (state_.spatialAudio.load() ? MF_CHECKED : 0),
                    ID_TRAY_AUDIO, Tr(L"3D-звук из телевизора", L"3D Spatial TV Audio"));
        AppendMenuW(menu, MF_STRING | (state_.streamToBillboards.load() ? MF_CHECKED : 0),
                    ID_TRAY_BILLBOARDS, Tr(L"Анимированные билборды (без звука)", L"Animated Billboards (video only)"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, ID_TRAY_EXTENSIONS,
                    Tr(L"Папка расширений...", L"Extensions Folder..."));
        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        TrackPopupMenu(menu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
    }

    LRESULT WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_CREATE:
                iconBig_   = LoadAppIcon(48);
                iconSmall_ = LoadAppIcon(16);
                SendMessageW(h, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(iconBig_));
                SendMessageW(h, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(iconSmall_));
                CreateControls(h);
                AddTrayIcon(h);
                InitWebView2(h);
                SetTimer(h, ID_TIMER_BG, 250, nullptr);
                if (state_.checkUpdates.load()) {
                    UpdateChecker::CheckAsync(false, [h](const UpdateInfo& info) {
                        auto* copy = new UpdateInfo(info);
                        if (!PostMessageW(h, WM_UPDATE_READY, 0, reinterpret_cast<LPARAM>(copy))) {
                            delete copy;
                        }
                    });
                }
                return 0;

            case WM_TIMER:
                if (wp == ID_TIMER_BG) UpdateBackgroundCaptureState();
                return 0;

            case WM_MOUSEACTIVATE:
                if (!visibleToUser_) return MA_NOACTIVATEANDEAT;
                return DefWindowProcW(h, msg, wp, lp);

            case WM_WINDOWPOSCHANGING:
                if (!visibleToUser_ && lp) {
                    auto* wpInfo = reinterpret_cast<WINDOWPOS*>(lp);
                    wpInfo->flags |= SWP_NOACTIVATE;
                }
                return DefWindowProcW(h, msg, wp, lp);

            case WM_SIZE:
                Layout(LOWORD(lp), HIWORD(lp));
                return 0;

            case WM_DRAWITEM:
                DrawOwnerButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                return TRUE;

            case WM_CTLCOLOREDIT: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                SetTextColor(hdc, RGB(238, 242, 250));
                SetBkColor(hdc, RGB(26, 29, 39));
                return reinterpret_cast<LRESULT>(editBgBrush_);
            }

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                HWND ctrl = reinterpret_cast<HWND>(lp);
                if (ctrl == hwndBannerText_) {
                    bool ok = (updateInfo_.status == UpdateCheckStatus::UpToDate);
                    SetTextColor(hdc, RGB(240, 246, 255));
                    SetBkColor(hdc, ok ? RGB(22, 62, 44) : RGB(28, 45, 82));
                    return reinterpret_cast<LRESULT>(ok ? bannerOkBrush_ : bannerBrush_);
                }
                SetTextColor(hdc, RGB(205, 212, 228));
                SetBkColor(hdc, RGB(18, 20, 27));
                return reinterpret_cast<LRESULT>(bgBrush_);
            }

            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(h, &ps);
                RECT rc{};
                GetClientRect(h, &rc);

                // Toolbar background
                RECT tbRc{ 0, 0, rc.right, kToolbarH };
                FillRect(hdc, &tbRc, bgBrush_);

                // Bottom divider under toolbar
                HPEN sepPen = CreatePen(PS_SOLID, 1, RGB(36, 40, 56));
                HGDIOBJ oldP = SelectObject(hdc, sepPen);
                MoveToEx(hdc, 0, kToolbarH - 1, nullptr);
                LineTo(hdc, rc.right, kToolbarH - 1);
                SelectObject(hdc, oldP);
                DeleteObject(sepPen);

                // Sleek rounded dark pill frame around URL Edit
                if (urlBoxRect_.right > urlBoxRect_.left) {
                    HPEN boxPen = CreatePen(PS_SOLID, 1, urlFocused_ ? RGB(255, 36, 87) : RGB(46, 52, 72));
                    oldP = SelectObject(hdc, boxPen);
                    HGDIOBJ oldB = SelectObject(hdc, editBgBrush_);
                    RoundRect(hdc, urlBoxRect_.left, urlBoxRect_.top, urlBoxRect_.right, urlBoxRect_.bottom, 10, 10);
                    SelectObject(hdc, oldB);
                    SelectObject(hdc, oldP);
                    DeleteObject(boxPen);
                }

                // Update banner background
                if (bannerVisible_) {
                    RECT brc{ 0, kToolbarH, rc.right, kToolbarH + kBannerH };
                    FillRect(hdc, &brc, (updateInfo_.status == UpdateCheckStatus::UpToDate) ? bannerOkBrush_ : bannerBrush_);
                }

                // Remaining background behind WebView2 while initializing
                RECT bodyRc{ 0, CurrentTopOffset(), rc.right, rc.bottom };
                FillRect(hdc, &bodyRc, bgBrush_);

                EndPaint(h, &ps);
                return 0;
            }

            case WM_TOGGLE_SHOW:
                ShowToUser(!visibleToUser_);
                return 0;

            case WM_SYNC_STATUS:
                SyncButtons();
                return 0;

            case WM_MEDIA_SEEK:
                ExecuteMediaSeek(static_cast<int>(wp));
                return 0;

            case WM_MEDIA_PLAYPAUSE:
                ExecuteMediaPlayPause();
                return 0;

            case WM_UPDATE_READY: {
                auto* info = reinterpret_cast<UpdateInfo*>(lp);
                if (info) {
                    ShowUpdateBanner(*info);
                    delete info;
                }
                return 0;
            }

            case WM_TRAYICON:
                if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) ShowToUser(!visibleToUser_);
                else if (lp == WM_RBUTTONUP) ShowTrayMenu(h);
                return 0;

            case WM_COMMAND: {
                int id = LOWORD(wp);
                switch (id) {
                    case ID_BTN_BACK:   if (webview_) webview_->GoBack(); break;
                    case ID_BTN_FWD:    if (webview_) webview_->GoForward(); break;
                    case ID_BTN_RELOAD: if (webview_) webview_->Reload(); break;
                    case ID_BTN_HOME:   Navigate(media_.HomeUrl(Ru())); break;
                    case ID_BTN_FULLVIDEO: ToggleFullVideoMode(); break;
                    case ID_BTN_MENU:      ShowMainMenu(); break;

                    case ID_BTN_STREAM_TV:
                    case ID_TRAY_STREAM:
                        state_.streamToTv.store(!state_.streamToTv.load());
                        SyncButtons();
                        break;

                    case ID_MENU_BROWSER:
                        Navigate(media_.HomeUrl(Ru()));
                        break;
                    case ID_MENU_FILE:
                        OpenLocalVideoFile();
                        break;
                    case ID_MENU_WINDOW:
                        ShowWindowPickerMenu();
                        break;

                    case ID_MENU_3D_AUDIO:
                    case ID_TRAY_AUDIO:
                        state_.spatialAudio.store(!state_.spatialAudio.load());
                        SyncButtons();
                        break;

                    case ID_MENU_ADBLOCK:
                        state_.adblockEnabled.store(!state_.adblockEnabled.load());
                        SyncButtons();
                        if (webview_) webview_->Reload();
                        break;

                    case ID_MENU_BILLBOARDS:
                    case ID_TRAY_BILLBOARDS:
                        state_.streamToBillboards.store(!state_.streamToBillboards.load());
                        SyncButtons();
                        break;

                    case ID_MENU_EXTENSIONS:
                    case ID_TRAY_EXTENSIONS: {
                        std::wstring dir = GetExtensionsDir();
                        ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        break;
                    }

                    case ID_MENU_LANG: {
                        bool nextRu = !Ru();
                        state_.langRu.store(nextRu, std::memory_order_relaxed);
                        ApplyLanguageTexts();
                        if (currentUrl_.find(L"/home") != std::wstring::npos &&
                            currentUrl_.find(L"127.0.0.1") != std::wstring::npos) {
                            Navigate(media_.HomeUrl(nextRu));
                        }
                        break;
                    }

                    case ID_MENU_CHECK_UPDATE:
                        UpdateChecker::CheckAsync(true, [h](const UpdateInfo& info) {
                            auto* copy = new UpdateInfo(info);
                            if (!PostMessageW(h, WM_UPDATE_READY, 0, reinterpret_cast<LPARAM>(copy))) {
                                delete copy;
                            }
                        });
                        break;

                    case ID_MENU_GITHUB: {
                        std::wstring url = Utf8ToWide(kYuTvRepoUrl);
                        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        break;
                    }

                    case ID_MENU_HIDE:
                        ShowToUser(false);
                        break;

                    case ID_TRAY_SHOW:
                        ShowToUser(!visibleToUser_);
                        break;

                    case ID_BANNER_OPEN: {
                        std::wstring url = Utf8ToWide(updateInfo_.htmlUrl.empty() ? kYuTvReleasesPage : updateInfo_.htmlUrl);
                        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        break;
                    }

                    case ID_BANNER_CLOSE:
                        DismissUpdateBanner();
                        break;

                    case ID_PICK_MONITOR: {
                        HMONITOR mon = MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY);
                        state_.captureMode.store(2);
                        cap_.SetTargetMonitor(mon);
                        SyncButtons();
                        break;
                    }

                    default:
                        if (id >= ID_PICK_WIN_BASE && id < ID_PICK_WIN_BASE + static_cast<int>(pickedWindows_.size())) {
                            HWND target = pickedWindows_[id - ID_PICK_WIN_BASE].first;
                            if (IsWindow(target)) {
                                DWORD tpid = 0;
                                GetWindowThreadProcessId(target, &tpid);
                                state_.captureMode.store(1);
                                cap_.SetTargetWindow(target, 0);
                                if (tpid != 0 && tpid != GetCurrentProcessId()) {
                                    state_.targetAudioPid.store(tpid);
                                }
                                log_.Printf("ui: external window capture -> hwnd=%p pid=%u", target, static_cast<unsigned>(tpid));
                                SyncButtons();
                            }
                        }
                        break;
                }
                return 0;
            }

            case WM_ACTIVATE: {
                // If the user clicked directly back onto GTA VI (instead of pressing F11),
                // automatically tuck YuTV silently behind GTA VI so it stays open & streaming
                // invisibly while GTA VI immediately regains 100% keyboard/mouse control!
                if (LOWORD(wp) == WA_INACTIVE && visibleToUser_) {
                    HWND newFg = reinterpret_cast<HWND>(lp);
                    HWND game = FindGameWindow();
                    if (newFg && game && newFg == game) {
                        ShowToUser(false);
                    }
                }
                return 0;
            }

            case WM_SYSCOMMAND:
                // Intercept Minimize ('_') so Windows DWM doesn't freeze WGC video capture!
                // Instead, seamlessly tuck YuTV invisibly behind GTA VI while streaming continues!
                if ((wp & 0xFFF0) == SC_MINIMIZE) {
                    ShowToUser(false);
                    return 0;
                }
                return DefWindowProcW(h, msg, wp, lp);

            case WM_CLOSE:
                if (wp == 1) DestroyWindow(h);
                else ShowToUser(false);
                return 0;

            case WM_DESTROY:
                KillTimer(h, ID_TIMER_BG);
                RemoveTrayIcon();
                if (controller_) { controller_->Close(); controller_.Reset(); }
                webview_.Reset();
                env_.Reset();
                if (font_)        { DeleteObject(font_); font_ = nullptr; }
                if (boldFont_)    { DeleteObject(boldFont_); boldFont_ = nullptr; }
                if (iconFont_)    { DeleteObject(iconFont_); iconFont_ = nullptr; }
                if (bgBrush_)     { DeleteObject(bgBrush_); bgBrush_ = nullptr; }
                if (editBgBrush_) { DeleteObject(editBgBrush_); editBgBrush_ = nullptr; }
                if (bannerBrush_)   { DeleteObject(bannerBrush_); bannerBrush_ = nullptr; }
                if (bannerOkBrush_) { DeleteObject(bannerOkBrush_); bannerOkBrush_ = nullptr; }
                if (iconBig_)     { DestroyIcon(iconBig_); iconBig_ = nullptr; }
                if (iconSmall_)   { DestroyIcon(iconSmall_); iconSmall_ = nullptr; }
                hwnd_.store(nullptr);
                PostQuitMessage(0);
                return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    void ThreadMain() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        state_.uiThreadId.store(GetCurrentThreadId(), std::memory_order_release);

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &StaticWndProc;
        wc.hInstance = hMod_;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.lpszClassName = L"YuTVBrowserWindowClass";
        RegisterClassExW(&wc);

        int winW = 1280;
        int winH = 720 + kToolbarH + 39;
        int scrW = GetSystemMetrics(SM_CXSCREEN);
        int scrH = GetSystemMetrics(SM_CYSCREEN);
        int posX = std::max(0, (scrW - winW) / 2);
        int posY = std::max(0, (scrH - winH) / 2);

        DWORD exStyle = state_.openOnStart.load()
            ? WS_EX_APPWINDOW
            : (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT);

        HWND h = CreateWindowExW(
            exStyle,
            wc.lpszClassName,
            Tr(L"YuTV — GTA VI Smart TV  (F11: окно · F9: ТВ)",
               L"YuTV — GTA VI Smart TV  (F11: window · F9: TV)"),
            WS_OVERLAPPEDWINDOW,
            posX, posY, winW, winH,
            nullptr, nullptr, hMod_, this);

        hwnd_.store(h);
        state_.uiHwndVal.store(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(h)), std::memory_order_release);

        if (h) {
            BOOL dark = TRUE;
            DwmSetWindowAttribute(h, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
            if (state_.openOnStart.load()) {
                ShowToUser(true);
            } else {
                // Stay genuinely hidden (SW_HIDE) on startup — never pop up or steal GTA VI focus!
                HideCompletely();
            }
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        state_.uiHwndVal.store(0, std::memory_order_release);
        state_.uiThreadId.store(0, std::memory_order_release);
        UnregisterClassW(L"YuTVVolumeSliderClass", hMod_);
        UnregisterClassW(wc.lpszClassName, hMod_);
        CoUninitialize();
    }

    HMODULE hMod_ = nullptr;
    std::wstring modDir_;
    RuntimeState& state_;
    WindowVideoCapturer& cap_;
    LocalMediaServer& media_;
    Logger& log_;

    std::atomic<bool> running_{false};
    std::atomic<HWND> hwnd_{nullptr};
    std::thread thread_;

    HFONT font_ = nullptr;
    HFONT boldFont_ = nullptr;
    HFONT iconFont_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    HBRUSH editBgBrush_ = nullptr;
    HBRUSH bannerBrush_ = nullptr;
    HBRUSH bannerOkBrush_ = nullptr;
    HICON iconBig_ = nullptr;
    HICON iconSmall_ = nullptr;

    HWND hwndBtnBack_ = nullptr;
    HWND hwndBtnFwd_ = nullptr;
    HWND hwndBtnReload_ = nullptr;
    HWND hwndBtnHome_ = nullptr;
    HWND hwndUrlEdit_ = nullptr;
    HWND hwndBtnFullVideo_ = nullptr;
    HWND hwndSliderVol_ = nullptr;
    HWND hwndLabelVol_ = nullptr;
    HWND hwndBtnStream_ = nullptr;
    HWND hwndBtnMenu_ = nullptr;
    HWND hwndTip_ = nullptr;

    HWND hwndBannerText_ = nullptr;
    HWND hwndBannerOpen_ = nullptr;
    HWND hwndBannerClose_ = nullptr;
    bool bannerVisible_ = false;
    UpdateInfo updateInfo_{};

    RECT urlBoxRect_{};
    bool urlFocused_ = false;
    HWND hoverHwnd_ = nullptr;
    bool sliderHover_ = false;
    bool sliderDragging_ = false;

    NOTIFYICONDATAW nid_{};
    bool trayAdded_ = false;
    bool visibleToUser_ = false;
    bool bgCaptureShown_ = false;
    bool fullVideoOn_ = false;
    bool hasSavedUserRect_ = false;
    RECT savedUserRect_{};
    uint32_t webviewPid_ = 0;
    std::wstring currentUrl_;
    std::vector<std::pair<HWND, std::wstring>> pickedWindows_;

    Microsoft::WRL::ComPtr<ICoreWebView2Environment> env_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
};

} // namespace yutv
