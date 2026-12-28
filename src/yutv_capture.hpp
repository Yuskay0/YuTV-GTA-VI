#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <roapi.h>
#include <winstring.h>
#include <wrl/client.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <vector>
#include "yutv_frame.hpp"
#include "yutv_hook.hpp"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "runtimeobject.lib")

namespace yutv {

// Captures either a target HWND (cropped to a client sub-rect, e.g. WebView2 viewport or any
// external Windows app) OR an HMONITOR (full desktop) using Windows Graphics Capture (WGC) on
// D3D11 GPU, with automatic PrintWindow fallback, pushing 30 FPS YUV420 frames into YuvFrameStore.
class WindowVideoCapturer {
public:
    WindowVideoCapturer(RuntimeState& state, YuvFrameStore& store, Logger& log)
        : state_(state), store_(store), log_(log) {}

    ~WindowVideoCapturer() { Stop(); }

    void Start() {
        if (running_.load()) return;
        running_.store(true);
        thread_ = std::thread([this]() { ThreadMain(); });
    }

    void Stop() {
        running_.store(false);
        if (thread_.joinable()) thread_.join();
    }

    // Set capture target to a window; optional topCropClientPx trims top toolbar inside client area.
    void SetTargetWindow(HWND hwnd, int topCropClientPx) {
        std::lock_guard<std::mutex> lock(targetMtx_);
        targetHwnd_ = hwnd;
        targetMonitor_ = nullptr;
        topCropPx_ = topCropClientPx;
        ++targetGen_;
    }

    void SetTargetMonitor(HMONITOR mon) {
        std::lock_guard<std::mutex> lock(targetMtx_);
        targetHwnd_ = nullptr;
        targetMonitor_ = mon;
        topCropPx_ = 0;
        ++targetGen_;
    }

private:
    struct WgcSession {
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem> item;
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool> pool;
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession> session;
        ABI::Windows::Graphics::SizeInt32 size{};
        bool active = false;

        void Close() {
            if (session) {
                Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> c;
                if (SUCCEEDED(session.As(&c)) && c) c->Close();
                session.Reset();
            }
            if (pool) {
                Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> c;
                if (SUCCEEDED(pool.As(&c)) && c) c->Close();
                pool.Reset();
            }
            item.Reset();
            active = false;
        }
    };

    bool InitD3D() {
        D3D_FEATURE_LEVEL flOut{};
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            nullptr, 0, D3D11_SDK_VERSION,
            &d3dDevice_, &flOut, &d3dCtx_);
        if (FAILED(hr) || !d3dDevice_) {
            log_.Printf("capture: D3D11CreateDevice failed (hr=0x%08X)", static_cast<unsigned>(hr));
            return false;
        }
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
        if (FAILED(d3dDevice_.As(&dxgi))) return false;
        Microsoft::WRL::ComPtr<IInspectable> insp;
        hr = CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), &insp);
        if (FAILED(hr) || !insp) {
            log_.Printf("capture: CreateDirect3D11DeviceFromDXGIDevice failed (hr=0x%08X)", static_cast<unsigned>(hr));
            return false;
        }
        hr = insp.As(&winrtDevice_);
        return SUCCEEDED(hr) && winrtDevice_ != nullptr;
    }

    bool StartWgc(HWND hwnd, HMONITOR mon, WgcSession& out) {
        out.Close();
        if (!winrtDevice_) return false;

        // 1. Create GraphicsCaptureItem via interop
        HSTRING hClass = nullptr;
        const wchar_t* itemClass = RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem;
        if (FAILED(WindowsCreateString(itemClass, static_cast<UINT32>(wcslen(itemClass)), &hClass))) return false;
        Microsoft::WRL::ComPtr<IGraphicsCaptureItemInterop> interop;
        HRESULT hr = RoGetActivationFactory(hClass, IID_PPV_ARGS(&interop));
        WindowsDeleteString(hClass);
        if (FAILED(hr) || !interop) {
            log_.Printf("capture: RoGetActivationFactory(GraphicsCaptureItem) failed (0x%08X)", static_cast<unsigned>(hr));
            return false;
        }

        if (mon) {
            hr = interop->CreateForMonitor(
                mon, __uuidof(ABI::Windows::Graphics::Capture::IGraphicsCaptureItem),
                reinterpret_cast<void**>(out.item.GetAddressOf()));
        } else if (hwnd && IsWindow(hwnd)) {
            hr = interop->CreateForWindow(
                hwnd, __uuidof(ABI::Windows::Graphics::Capture::IGraphicsCaptureItem),
                reinterpret_cast<void**>(out.item.GetAddressOf()));
        } else {
            return false;
        }
        if (FAILED(hr) || !out.item) {
            log_.Printf("capture: CreateForWindow/Monitor failed (0x%08X)", static_cast<unsigned>(hr));
            return false;
        }

        hr = out.item->get_Size(&out.size);
        if (FAILED(hr) || out.size.Width <= 0 || out.size.Height <= 0) {
            out.Close();
            return false;
        }

        // 2. Create FreeThreaded Direct3D11CaptureFramePool
        const wchar_t* poolClass = RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool;
        if (FAILED(WindowsCreateString(poolClass, static_cast<UINT32>(wcslen(poolClass)), &hClass))) {
            out.Close();
            return false;
        }
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2> poolStatics;
        hr = RoGetActivationFactory(hClass, IID_PPV_ARGS(&poolStatics));
        WindowsDeleteString(hClass);
        if (FAILED(hr) || !poolStatics) {
            out.Close();
            return false;
        }

        hr = poolStatics->CreateFreeThreaded(
            winrtDevice_.Get(),
            ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
            2,
            out.size,
            &out.pool);
        if (FAILED(hr) || !out.pool) {
            log_.Printf("capture: CreateFreeThreaded failed (0x%08X)", static_cast<unsigned>(hr));
            out.Close();
            return false;
        }

        // 3. Create session, disable cursor & yellow border (Win11+)
        hr = out.pool->CreateCaptureSession(out.item.Get(), &out.session);
        if (FAILED(hr) || !out.session) {
            out.Close();
            return false;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2> sess2;
        if (SUCCEEDED(out.session.As(&sess2)) && sess2) {
            sess2->put_IsCursorCaptureEnabled(FALSE);
        }
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession3> sess3;
        if (SUCCEEDED(out.session.As(&sess3)) && sess3) {
            sess3->put_IsBorderRequired(FALSE);
        }

        hr = out.session->StartCapture();
        if (FAILED(hr)) {
            log_.Printf("capture: StartCapture failed (0x%08X)", static_cast<unsigned>(hr));
            out.Close();
            return false;
        }

        out.active = true;
        log_.Printf("capture: WGC started (%dx%d) hwnd=%p mon=%p",
            out.size.Width, out.size.Height, hwnd, mon);
        return true;
    }

    void EnsureStaging(uint32_t w, uint32_t h) {
        if (staging_ && stagingW_ == w && stagingH_ == h) return;
        staging_.Reset();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(d3dDevice_->CreateTexture2D(&desc, nullptr, &staging_))) {
            stagingW_ = w;
            stagingH_ = h;
        }
    }

    // Compute pixel crop rectangle inside the captured window texture so title bar & YuTV toolbar
    // are cleanly excluded and ONLY the browser/app viewport appears on the GTA VI TV!
    static void ComputeWindowCrop(HWND hwnd, int topCropClientPx, uint32_t texW, uint32_t texH,
                                  uint32_t& outX, uint32_t& outY, uint32_t& outW, uint32_t& outH) {
        outX = 0; outY = 0; outW = texW; outH = texH;
        if (!hwnd || !IsWindow(hwnd)) return;

        RECT winRect{};
        RECT cliRect{};
        if (!GetWindowRect(hwnd, &winRect) || !GetClientRect(hwnd, &cliRect)) return;
        POINT cliTL{0, 0};
        ClientToScreen(hwnd, &cliTL);

        int cX = cliTL.x - winRect.left;
        int cY = (cliTL.y - winRect.top) + topCropClientPx;
        int cW = cliRect.right - cliRect.left;
        int cH = (cliRect.bottom - cliRect.top) - topCropClientPx;

        // Guard against DWM invisible border offset (Win10/11 WGC captures visible frame, not shadow)
        // If texW is slightly smaller than winRect width, shift left/top accordingly.
        int winW = winRect.right - winRect.left;
        int winH = winRect.bottom - winRect.top;
        int shadowX = (winW > static_cast<int>(texW)) ? (winW - static_cast<int>(texW)) / 2 : 0;
        int shadowY = 0;
        if (winH > static_cast<int>(texH)) {
            // DWM shadow is usually on left, right, bottom (not top)
            shadowY = 0;
        }
        cX -= shadowX;
        cY -= shadowY;

        if (cX < 0) { cW += cX; cX = 0; }
        if (cY < 0) { cH += cY; cY = 0; }
        if (cX >= static_cast<int>(texW) || cY >= static_cast<int>(texH)) return;
        if (cX + cW > static_cast<int>(texW)) cW = static_cast<int>(texW) - cX;
        if (cY + cH > static_cast<int>(texH)) cH = static_cast<int>(texH) - cY;
        if (cW >= 64 && cH >= 64) {
            outX = static_cast<uint32_t>(cX);
            outY = static_cast<uint32_t>(cY);
            outW = static_cast<uint32_t>(cW);
            outH = static_cast<uint32_t>(cH);
        }
    }

    // Fallback when WGC isn't available or window failed WGC
    void CapturePrintWindowFallback(HWND hwnd, int topCropClientPx) {
        if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd)) return;
        RECT rc{};
        if (!GetClientRect(hwnd, &rc)) return;
        int cw = rc.right - rc.left;
        int ch = rc.bottom - rc.top;
        if (cw < 64 || ch < 64) return;

        HDC hdcScr = GetDC(nullptr);
        HDC hdcMem = CreateCompatibleDC(hdcScr);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = cw;
        bmi.bmiHeader.biHeight = -ch; // top-down BGRA
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP hBmp = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (hBmp && bits) {
            HGDIOBJ old = SelectObject(hdcMem, hBmp);
            if (PrintWindow(hwnd, hdcMem, PW_CLIENTONLY | PW_RENDERFULLCONTENT)) {
                int yOff = std::clamp(topCropClientPx, 0, ch - 32);
                const uint8_t* ptr = reinterpret_cast<const uint8_t*>(bits) + static_cast<size_t>(yOff) * cw * 4;
                store_.PushBGRA(ptr, static_cast<uint32_t>(cw), static_cast<uint32_t>(ch - yOff), static_cast<uint32_t>(cw * 4));
            }
            SelectObject(hdcMem, old);
            DeleteObject(hBmp);
        }
        DeleteDC(hdcMem);
        ReleaseDC(nullptr, hdcScr);
    }

    void ThreadMain() {
        RoInitialize(RO_INIT_MULTITHREADED);
        bool d3dOk = InitD3D();

        WgcSession wgc{};
        uint64_t appliedGen = 0;
        HWND curHwnd = nullptr;
        HMONITOR curMon = nullptr;
        int curTopCrop = 0;
        uint64_t lastWgcRetry = 0;
        uint64_t lastFrameGot = 0;

        while (running_.load()) {
            // Only capture actively when a GTA VI TV or enabled animated billboard is streaming
            uint64_t now = GetTickCount64();
            bool tvActive = (now - state_.lastTvVideoMs.load(std::memory_order_relaxed) < 2500);
            bool bbActive = state_.streamToBillboards.load(std::memory_order_relaxed) &&
                            (now - state_.lastBillboardVideoMs.load(std::memory_order_relaxed) < 2500);
            bool needCapture = state_.streamToTv.load(std::memory_order_relaxed) && (tvActive || bbActive);

            HWND wantHwnd = nullptr;
            HMONITOR wantMon = nullptr;
            int wantCrop = 0;
            uint64_t wantGen = 0;
            {
                std::lock_guard<std::mutex> lock(targetMtx_);
                wantHwnd = targetHwnd_;
                wantMon = targetMonitor_;
                wantCrop = topCropPx_;
                wantGen = targetGen_;
            }

            if (!wantHwnd && !wantMon) {
                wgc.Close();
                Sleep(100);
                continue;
            }

            if (wantGen != appliedGen) {
                appliedGen = wantGen;
                curHwnd = wantHwnd;
                curMon = wantMon;
                curTopCrop = wantCrop;
                wgc.Close();
                lastWgcRetry = 0;
            }

            if (!needCapture) {
                if (curHwnd && (!IsWindow(curHwnd) || !IsWindowVisible(curHwnd) || IsIconic(curHwnd))) {
                    if (wgc.active) wgc.Close();
                }
                Sleep(80);
                continue;
            }

            // Wait until target window is actually visible before starting/polling WGC
            // (prevents 0x80070057 on SW_HIDE and guarantees a fresh session after SW_HIDE -> SW_SHOW).
            if (curHwnd && (!IsWindow(curHwnd) || !IsWindowVisible(curHwnd) || IsIconic(curHwnd))) {
                if (wgc.active) wgc.Close();
                Sleep(40);
                continue;
            }

            if (d3dOk && !wgc.active && (now - lastWgcRetry > 1500)) {
                lastWgcRetry = now;
                StartWgc(curHwnd, curMon, wgc);
            }

            bool gotFrame = false;
            if (wgc.active && wgc.pool) {
                // Drain to the freshest available frame
                Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> latest;
                for (int k = 0; k < 4; ++k) {
                    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> f;
                    if (FAILED(wgc.pool->TryGetNextFrame(&f)) || !f) break;
                    latest = f;
                }

                if (latest) {
                    ABI::Windows::Graphics::SizeInt32 contentSize{};
                    latest->get_ContentSize(&contentSize);
                    if (contentSize.Width > 0 && contentSize.Height > 0 &&
                        (contentSize.Width != wgc.size.Width || contentSize.Height != wgc.size.Height)) {
                        wgc.size = contentSize;
                        wgc.pool->Recreate(
                            winrtDevice_.Get(),
                            ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
                            2,
                            wgc.size);
                    }

                    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface> surf;
                    if (SUCCEEDED(latest->get_Surface(&surf)) && surf) {
                        Microsoft::WRL::ComPtr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
                        if (SUCCEEDED(surf.As(&access)) && access) {
                            Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
                            if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex))) && tex) {
                                D3D11_TEXTURE2D_DESC td{};
                                tex->GetDesc(&td);
                                if (td.Width >= 32 && td.Height >= 32) {
                                    EnsureStaging(td.Width, td.Height);
                                    if (staging_) {
                                        d3dCtx_->CopyResource(staging_.Get(), tex.Get());
                                        D3D11_MAPPED_SUBRESOURCE map{};
                                        if (SUCCEEDED(d3dCtx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                                            uint32_t cx = 0, cy = 0, cw = td.Width, ch = td.Height;
                                            if (curHwnd) {
                                                ComputeWindowCrop(curHwnd, curTopCrop, td.Width, td.Height, cx, cy, cw, ch);
                                            }
                                            const uint8_t* ptr = reinterpret_cast<const uint8_t*>(map.pData)
                                                + static_cast<size_t>(cy) * map.RowPitch
                                                + static_cast<size_t>(cx) * 4;
                                            store_.PushBGRA(ptr, cw, ch, map.RowPitch);
                                            d3dCtx_->Unmap(staging_.Get(), 0);
                                            gotFrame = true;
                                            lastFrameGot = now;
                                        }
                                    }
                                }
                            }
                        }
                    }

                    Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> fc;
                    if (SUCCEEDED(latest.As(&fc)) && fc) fc->Close();
                }

                // If external window closed, reset session
                if (curHwnd && !IsWindow(curHwnd)) {
                    wgc.Close();
                }
            }

            // Fallback to PrintWindow ONLY if WGC isn't active (never overwrite live GPU WGC frames
            // with a black GDI PrintWindow frame while a WebView2 video is paused or momentarily static!).
            if (!gotFrame && curHwnd && !wgc.active) {
                CapturePrintWindowFallback(curHwnd, curTopCrop);
            }

            Sleep(28); // ~33 FPS steady capture cadence (matches GTA VI 30fps TV cleanly!)
        }

        wgc.Close();
        staging_.Reset();
        winrtDevice_.Reset();
        d3dCtx_.Reset();
        d3dDevice_.Reset();
        RoUninitialize();
    }

    RuntimeState& state_;
    YuvFrameStore& store_;
    Logger& log_;
    std::atomic<bool> running_{false};
    std::thread thread_;

    std::mutex targetMtx_;
    HWND targetHwnd_ = nullptr;
    HMONITOR targetMonitor_ = nullptr;
    int topCropPx_ = 0;
    uint64_t targetGen_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dCtx_;
    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice> winrtDevice_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
    uint32_t stagingW_ = 0;
    uint32_t stagingH_ = 0;
};

} // namespace yutv
