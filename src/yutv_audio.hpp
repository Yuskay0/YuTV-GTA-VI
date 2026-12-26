#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <audioclientactivationparams.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cmath>
#include "yutv_frame.hpp"
#include "yutv_hook.hpp"

#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "ole32.lib")

namespace yutv {

// WASAPI Process Loopback capture (Windows 10 2004+ / Windows 11):
// Captures audio exclusively from a target PID tree (WebView2 browser OR selected window process),
// ducks its Windows audio session to -80 dB (0.0001f) ONLY while a GTA VI TV is actively playing
// our 3D spatial audio, multiplies captured float32 PCM by 10000x, resamples to 48kHz stereo int16,
// and feeds it into AudioRingBuffer for Bink2's 3D TV emitter!
class ProcessAudioCapture {
public:
    static constexpr float kDuckVolume = 0.0001f; // -80 dB
    static constexpr float kDuckGain   = 1.0f / kDuckVolume; // 10000.0f
    static constexpr float kPeakGuard  = 16.0f;   // Allow loud streams without false gain drops, still block 10000x burst

    ProcessAudioCapture(RuntimeState& state, AudioRingBuffer& ring, Logger& log)
        : state_(state), ring_(ring), log_(log) {}

    ~ProcessAudioCapture() { Stop(); }

    void Start() {
        if (running_.load()) return;
        running_.store(true);
        thread_ = std::thread([this]() { ThreadMain(); });
    }

    void Stop() {
        running_.store(false);
        if (thread_.joinable()) thread_.join();
        RestoreAllSessions();
    }

private:
    class ActivationHandler
        : public Microsoft::WRL::RuntimeClass<
              Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
              Microsoft::WRL::FtmBase,
              IActivateAudioInterfaceCompletionHandler> {
    public:
        ActivationHandler() { ev_ = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
        ~ActivationHandler() { if (ev_) CloseHandle(ev_); }

        STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* op) override {
            HRESULT hrAct = E_FAIL;
            Microsoft::WRL::ComPtr<IUnknown> unk;
            if (op && SUCCEEDED(op->GetActivateResult(&hrAct, &unk)) && SUCCEEDED(hrAct) && unk) {
                unk.As(&client_);
                hr_ = S_OK;
            } else {
                hr_ = FAILED(hrAct) ? hrAct : E_FAIL;
            }
            SetEvent(ev_);
            return S_OK;
        }

        HRESULT Wait(DWORD ms, Microsoft::WRL::ComPtr<IAudioClient>& out) {
            if (WaitForSingleObject(ev_, ms) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            out = client_;
            return hr_;
        }

    private:
        HANDLE ev_ = nullptr;
        HRESULT hr_ = E_FAIL;
        Microsoft::WRL::ComPtr<IAudioClient> client_;
    };

    // Collect rootPid and all descendant PIDs (important for multi-process WebView2 / Chrome!)
    static std::unordered_set<DWORD> CollectProcessTree(DWORD rootPid) {
        std::unordered_set<DWORD> tree;
        if (rootPid == 0) return tree;
        tree.insert(rootPid);

        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return tree;
        std::vector<std::pair<DWORD, DWORD>> procs;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                procs.push_back({pe.th32ProcessID, pe.th32ParentProcessID});
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);

        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& pp : procs) {
                if (tree.count(pp.second) && !tree.count(pp.first)) {
                    tree.insert(pp.first);
                    changed = true;
                }
            }
        }
        return tree;
    }

    // Duck or restore Windows per-session audio volumes for all processes in targetPid's tree.
    // Returns true if at least one active session in the tree is currently ducked at kDuckVolume.
    bool UpdateDucking(DWORD rootPid, bool shouldDuck) {
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(&enumerator)))) {
            return false;
        }
        Microsoft::WRL::ComPtr<IMMDevice> device;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) return false;
        Microsoft::WRL::ComPtr<IAudioSessionManager2> mgr;
        if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(mgr.GetAddressOf())))) {
            return false;
        }
        Microsoft::WRL::ComPtr<IAudioSessionEnumerator> se;
        if (FAILED(mgr->GetSessionEnumerator(&se))) return false;

        int count = 0;
        if (FAILED(se->GetCount(&count))) return false;

        std::unordered_set<DWORD> tree = shouldDuck ? CollectProcessTree(rootPid) : std::unordered_set<DWORD>{};
        bool anyDucked = false;

        for (int i = 0; i < count; ++i) {
            Microsoft::WRL::ComPtr<IAudioSessionControl> ctrl;
            if (FAILED(se->GetSession(i, &ctrl)) || !ctrl) continue;
            Microsoft::WRL::ComPtr<IAudioSessionControl2> ctrl2;
            if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;

            DWORD spid = 0;
            if (FAILED(ctrl2->GetProcessId(&spid)) || spid == 0) continue;
            // Never duck GTA VI itself!
            if (spid == GetCurrentProcessId()) continue;

            Microsoft::WRL::ComPtr<ISimpleAudioVolume> vol;
            if (FAILED(ctrl.As(&vol)) || !vol) continue;

            if (shouldDuck && tree.count(spid)) {
                float cur = 1.0f;
                vol->GetMasterVolume(&cur);
                if (savedVolumes_.find(spid) == savedVolumes_.end()) {
                    savedVolumes_[spid] = (cur > 0.01f) ? cur : 1.0f;
                }
                if (std::abs(cur - kDuckVolume) > 0.00005f) {
                    vol->SetMasterVolume(kDuckVolume, nullptr);
                }
                BOOL muted = FALSE;
                if (SUCCEEDED(vol->GetMute(&muted)) && muted) {
                    vol->SetMute(FALSE, nullptr);
                }
                anyDucked = true;
            } else {
                auto it = savedVolumes_.find(spid);
                if (it != savedVolumes_.end()) {
                    vol->SetMasterVolume(it->second, nullptr);
                    savedVolumes_.erase(it);
                }
            }
        }
        return anyDucked;
    }

    void RestoreAllSessions() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        UpdateDucking(0, false);
        savedVolumes_.clear();
        if (SUCCEEDED(hr)) CoUninitialize();
    }

    void ThreadMain() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        DWORD activePid = 0;
        Microsoft::WRL::ComPtr<IAudioClient> client;
        Microsoft::WRL::ComPtr<IAudioCaptureClient> cap;
        HANDLE hEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        uint32_t capRate = 48000;
        uint32_t capChans = 2;
        bool isDucked = false;
        uint64_t lastDuckCheck = 0;
        double resamplePhase = 0.0;
        std::vector<int16_t> outTmp;

        auto stopClient = [&]() {
            if (client) { client->Stop(); }
            cap.Reset();
            client.Reset();
            activePid = 0;
            if (isDucked) {
                UpdateDucking(0, false);
                isDucked = false;
            }
            ring_.Clear();
        };

        while (running_.load()) {
            DWORD wantPid = state_.targetAudioPid.load(std::memory_order_relaxed);
            // Keep target browser/app ducked at -80 dB continuously whenever 3D TV audio mode is ON!
            // This eliminates sudden full-volume bursts when pressing Windows key, Alt+Tab, pausing
            // GTA VI, or transitioning between TV clips/ads (same proven fix as VK-Music-GTA-VI).
            bool shouldDuck = state_.streamToTv.load(std::memory_order_relaxed) &&
                              state_.spatialAudio.load(std::memory_order_relaxed);
            bool tvAudioLive = shouldDuck &&
                               (GetTickCount64() - state_.lastTvAudioMs.load(std::memory_order_relaxed) < 1500);

            // Re-open loopback if target PID changed
            if (wantPid != activePid) {
                stopClient();
                if (wantPid == 0) {
                    Sleep(100);
                    continue;
                }

                AUDIOCLIENT_ACTIVATION_PARAMS params{};
                params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
                params.ProcessLoopbackParams.TargetProcessId = wantPid;
                params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

                PROPVARIANT pv{};
                pv.vt = VT_BLOB;
                pv.blob.cbSize = sizeof(params);
                pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

                auto handler = Microsoft::WRL::Make<ActivationHandler>();
                Microsoft::WRL::ComPtr<IActivateAudioInterfaceAsyncOperation> op;
                HRESULT hr = ActivateAudioInterfaceAsync(
                    VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                    __uuidof(IAudioClient),
                    &pv,
                    handler.Get(),
                    &op);

                if (FAILED(hr) || FAILED(handler->Wait(2000, client)) || !client) {
                    log_.Printf("audio: ActivateAudioInterfaceAsync failed for pid=%u (hr=0x%08X)",
                        static_cast<unsigned>(wantPid), static_cast<unsigned>(hr));
                    Sleep(500);
                    continue;
                }

                // Request 48kHz stereo float32 (Process Loopback supports standard WAVEFORMATEXTENSIBLE float32!)
                WAVEFORMATEX wf{};
                wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
                wf.nChannels = 2;
                wf.nSamplesPerSec = 48000;
                wf.wBitsPerSample = 32;
                wf.nBlockAlign = (wf.nChannels * wf.wBitsPerSample) / 8;
                wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

                hr = client->Initialize(
                    AUDCLNT_SHAREMODE_SHARED,
                    AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                    200000, // 20 ms
                    0,
                    &wf,
                    nullptr);

                if (FAILED(hr)) {
                    log_.Printf("audio: IAudioClient::Initialize failed (hr=0x%08X)", static_cast<unsigned>(hr));
                    client.Reset();
                    Sleep(500);
                    continue;
                }

                capRate = wf.nSamplesPerSec;
                capChans = wf.nChannels;
                client->SetEventHandle(hEvent);
                hr = client->GetService(IID_PPV_ARGS(&cap));
                if (FAILED(hr) || !cap) {
                    client.Reset();
                    Sleep(500);
                    continue;
                }

                hr = client->Start();
                if (FAILED(hr)) {
                    cap.Reset();
                    client.Reset();
                    Sleep(500);
                    continue;
                }

                activePid = wantPid;
                resamplePhase = 0.0;
                log_.Printf("audio: WASAPI Process Loopback active for pid=%u (%u Hz, %u ch)",
                    static_cast<unsigned>(activePid), capRate, capChans);
            }

            // Periodically keep newly spawned WebView2 audio sessions ducked at -80 dB whenever 3D TV audio is ON!
            uint64_t now = GetTickCount64();
            if (now - lastDuckCheck >= 150) {
                lastDuckCheck = now;
                if (shouldDuck) {
                    isDucked = UpdateDucking(activePid, true);
                } else if (isDucked || !savedVolumes_.empty()) {
                    UpdateDucking(0, false);
                    isDucked = false;
                }
            }

            // Wait for next audio packet (up to 40 ms)
            WaitForSingleObject(hEvent, 40);
            if (!cap) continue;

            UINT32 pktLen = 0;
            while (SUCCEEDED(cap->GetNextPacketSize(&pktLen)) && pktLen > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                HRESULT hr = cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr)) break;

                if (tvAudioLive && frames > 0) {
                    bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                    float scale = isDucked ? kDuckGain : 1.0f;

                    outTmp.resize(static_cast<size_t>(frames) * 2);
                    if (silent || !data) {
                        std::fill(outTmp.begin(), outTmp.end(), 0);
                    } else {
                        const float* f = reinterpret_cast<const float*>(data);
                        // Check peak to guard against transient volume ramp burst
                        float peak = 0.0f;
                        for (UINT32 i = 0; i < frames * 2; ++i) {
                            float a = std::abs(f[i] * scale);
                            if (a > peak) peak = a;
                        }
                        if (isDucked && peak > kPeakGuard) {
                            // Windows hasn't finished ramping down to -80dB yet; output raw unscaled safely!
                            scale = 1.0f;
                        }
                        for (UINT32 i = 0; i < frames * 2; ++i) {
                            float v = f[i] * scale;
                            // Soft clip / clamp to [-1, 1]
                            if (v > 1.0f) v = 1.0f;
                            else if (v < -1.0f) v = -1.0f;
                            outTmp[i] = static_cast<int16_t>(v * 32767.0f);
                        }
                    }
                    ring_.PushFrames(outTmp.data(), frames);
                }

                cap->ReleaseBuffer(frames);
            }
        }

        stopClient();
        if (hEvent) CloseHandle(hEvent);
        CoUninitialize();
    }

    RuntimeState& state_;
    AudioRingBuffer& ring_;
    Logger& log_;
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::unordered_map<DWORD, float> savedVolumes_;
};

} // namespace yutv
