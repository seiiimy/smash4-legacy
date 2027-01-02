// SPDX-License-Identifier: GPL-3.0-or-later
// Include on Windows only. No initialization or device discovery at load time.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "../runtime/os/os.h"
#include "pcm_pipe.h"
#include <windows.h>
#include <Xinput.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>
#pragma comment(lib, "xinput.lib")
#pragma comment(lib, "ole32.lib")

namespace host::windows {
inline DWORD read_pad(unsigned port, os::Pad& out, decltype(&XInputGetState) get = XInputGetState) {
    out = {};
    if (port >= XUSER_MAX_COUNT || !get) return ERROR_BAD_ARGUMENTS;
    XINPUT_STATE state{};
    auto error = get(port, &state);
    if (error != ERROR_SUCCESS) return error;
    const auto& g = state.Gamepad;
    constexpr struct { WORD bit; uint32_t button; } map[] = {
        {XINPUT_GAMEPAD_A, os::PAD_A}, {XINPUT_GAMEPAD_B, os::PAD_B},
        {XINPUT_GAMEPAD_X, os::PAD_X}, {XINPUT_GAMEPAD_Y, os::PAD_Y},
        {XINPUT_GAMEPAD_LEFT_SHOULDER, os::PAD_L}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, os::PAD_R},
        {XINPUT_GAMEPAD_START, os::PAD_PLUS}, {XINPUT_GAMEPAD_BACK, os::PAD_MINUS},
        {XINPUT_GAMEPAD_DPAD_UP, os::PAD_UP}, {XINPUT_GAMEPAD_DPAD_DOWN, os::PAD_DOWN},
        {XINPUT_GAMEPAD_DPAD_LEFT, os::PAD_LEFT}, {XINPUT_GAMEPAD_DPAD_RIGHT, os::PAD_RIGHT},
        {XINPUT_GAMEPAD_LEFT_THUMB, os::PAD_STICK_L}, {XINPUT_GAMEPAD_RIGHT_THUMB, os::PAD_STICK_R}
    };
    uint32_t buttons = 0;
    for (auto [bit, target] : map) if (g.wButtons & bit) buttons |= target;
    if (g.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) buttons |= os::PAD_ZL;
    if (g.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) buttons |= os::PAD_ZR;
    auto axis = [](SHORT n) { return n / (n < 0 ? 32768.f : 32767.f); };
    // The Pro controller exposes digital ZL/ZR only. Analog trigger data
    // belongs to GameCube packets and would cause false online corrections.
    out = {os::PadKind::Pro, buttons, axis(g.sThumbLX), axis(g.sThumbLY),
           axis(g.sThumbRX), axis(g.sThumbRY), 0.f, 0.f};
    return ERROR_SUCCESS;
}

inline WAVEFORMATEX output_format() {
    return {WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0};
}

// Single render thread for both start and service. Release the same number
// of pairs requested, including when the simulation has to wait on a peer.
template<class Client, class Render, class Pipe>
HRESULT service(Client& client, Render& render, UINT32 capacity, Pipe& queue) {
    UINT32 queued = 0;
    HRESULT hr = client.GetCurrentPadding(&queued);
    if (FAILED(hr)) return hr;
    if (queued > capacity) return E_UNEXPECTED;
    const auto count = capacity - queued;
    if (!count) return S_FALSE;
    BYTE* buffer = nullptr;
    hr = render.GetBuffer(count, &buffer);
    if (FAILED(hr)) return hr;
    const auto actual = queue.pull(reinterpret_cast<int16_t*>(buffer), count);
    return render.ReleaseBuffer(count, actual ? 0 : AUDCLNT_BUFFERFLAGS_SILENT);
}

// The render thread normally wakes on the endpoint event. A timeout is
// neither a stop nor permission to replay a block. Use the same padding
// query as a normal wake, so a late event on a full buffer is a no-op.
class SpeakerFeed {
    std::atomic<bool> stopped{false};
    uint64_t rejected = 0;  // simulation thread only
public:
    static constexpr DWORD check_ms = 20;  // below the player's 48 ms priming reserve
    PcmPipe<> queue;
    uint64_t checks = 0;  // audio thread only

    void stop() { stopped.store(true, std::memory_order_release); }
    void submit(sound::Device device, const int16_t* pairs) {
        if (device != sound::TV) return;
        if (stopped.load(std::memory_order_acquire)) rejected += sound::PAIRS;
        else queue.submit(device, pairs);
    }
    uint64_t dropped() const { return queue.dropped() + rejected; }

    template<class Wait, class Refill>
    HRESULT run(Wait wait, Refill refill) {
        while (!stopped.load(std::memory_order_acquire)) {
            const DWORD result = wait(check_ms);
            if (result == WAIT_OBJECT_0 || stopped.load(std::memory_order_acquire)) break;
            if (result == WAIT_TIMEOUT) ++checks;
            else if (result != WAIT_OBJECT_0 + 1) {
                const DWORD code = result == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
                stop();
                return code ? HRESULT_FROM_WIN32(code) : E_UNEXPECTED;
            }
            const HRESULT hr = refill(queue);
            if (FAILED(hr)) { stop(); return hr; }
        }
        stop();
        return S_OK;
    }
};

// Construct, run and destroy this object on one dedicated thread. Wait on
// its event together with the host's stop event. No COM work on game threads.
class Output {
    Microsoft::WRL::ComPtr<IAudioClient> client;
    Microsoft::WRL::ComPtr<IAudioRenderClient> render;
    HANDLE signal = nullptr;
    UINT32 capacity = 0;
    bool com = false, running = false;
    HRESULT initialize() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(hr)) return hr;
        com = true;
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devices;
        Microsoft::WRL::ComPtr<IMMDevice> device;
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices));
        if (FAILED(hr)) return hr;
        hr = devices->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(hr)) return hr;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(client.GetAddressOf()));
        if (FAILED(hr)) return hr;
        WAVEFORMATEX fmt = output_format();
        constexpr DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &fmt, nullptr);
        if (FAILED(hr)) return hr;
        hr = client->GetBufferSize(&capacity);
        if (FAILED(hr)) return hr;
        signal = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!signal) return HRESULT_FROM_WIN32(GetLastError());
        hr = client->SetEventHandle(signal);
        if (FAILED(hr)) return hr;
        return client->GetService(IID_PPV_ARGS(&render));
    }
public:
    Output() = default;
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;
    ~Output() { close(); }
    HANDLE event() const { return signal; }
    void close() {
        if (running) client->Stop();
        running = false;
        render.Reset();
        client.Reset();
        if (signal) CloseHandle(signal);
        signal = nullptr;
        if (com) CoUninitialize();
        com = false;
        capacity = 0;
    }
    HRESULT start(PcmPipe<>& queue) {
        if (com) return E_UNEXPECTED;
        HRESULT hr = initialize();
        if (SUCCEEDED(hr)) hr = service(*client.Get(), *render.Get(), capacity, queue);
        if (SUCCEEDED(hr)) hr = client->Start();
        if (FAILED(hr)) close();
        else running = true;
        return hr;
    }
    HRESULT refill(PcmPipe<>& queue) {
        return running ? service(*client.Get(), *render.Get(), capacity, queue) : E_UNEXPECTED;
    }
};
} // namespace host::windows
