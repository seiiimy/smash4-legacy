// The window, the controllers and the speakers of the program people play with. Windows only for now. Elsewhere it is a
// window nobody sees, so that tests can run everything around it.
// Include it after everything of the engine: Windows gives a meaning to many short names.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "driver.h"
#include "play_pads.h"
#include "../sound/output.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <system_error>
#ifdef _WIN32
#include "../../host/windows_devices.h"
#include <mmsystem.h>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "winmm.lib")
#endif

namespace play {
using Clock = std::chrono::steady_clock;

#ifdef _WIN32
class Window {
public:
  bool closing = false, resized = false;
  uint32_t width = 1280, height = 720;
  bool open() {
    SetProcessDPIAware();
    timeBeginPeriod(1);                                  // so that waiting for the next frame is precise
    WNDCLASSW c{};
    c.lpfnWndProc = message; c.hInstance = GetModuleHandleW(nullptr); c.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW); c.lpszClassName = L"Smash4Legacy";
    c.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    if (!RegisterClassW(&c)) return false;
    RECT r{0, 0, (LONG)width, (LONG)height};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    window_ = CreateWindowExW(0, c.lpszClassName, L"Smash 4", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, c.hInstance, this);
    if (window_) ShowWindow(window_, SW_SHOW);
    return window_ != nullptr;
  }
  ~Window() { if (window_) DestroyWindow(window_); timeEndPeriod(1); }
  void* program() const { return GetModuleHandleW(nullptr); }
  void* handle() const { return window_; }
  void pump() { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } }
  void title(const std::string& text) { SetWindowTextW(window_, std::wstring(text.begin(), text.end()).c_str()); }   // plain letters only
  bool focused() const { return GetForegroundWindow() == window_; }
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
  // Detect a quick switch away and back even if both events arrived
  // between two polls. Only the private frame diagnostic reads this.
  bool continuous_focus() {
    const bool uninterrupted = !focus_lost_;
    focus_lost_ = false;
    return uninterrupted && focused();
  }
#endif
  // Used only after releasing the swap chain. The client area remains
  // visible in borderless fullscreen where a title-bar question would vanish.
  void replay_prompt(unsigned seconds, bool adapter) {
    if (!seconds || (seconds == seconds_ && adapter == adapter_)) return;
    seconds_ = seconds;
    adapter_ = adapter;
    InvalidateRect(window_, nullptr, FALSE);
  }
  // The first two controllers play. Without one, the keyboard is player 1. Only while the window is in front.
  driver::Pads pads(InputTiming::Frame* timing = nullptr) {
    return slots_.poll(focused(), Clock::now(),
                       [](unsigned port, os::Pad& p) { return host::windows::read_pad(port, p) == ERROR_SUCCESS; },
                       keyboard, timing);
  }

private:
  HWND window_ = nullptr;
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
  bool focus_lost_ = false;
#endif
  bool full_ = false, adapter_ = false;
  unsigned seconds_ = 0;
  void paint_choice() const {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window_, &paint);
    RECT r{};
    GetClientRect(window_, &r);
    const int w = int(r.right), h = int(r.bottom);
    const int unit = std::max(1, std::min(w / 42, h / 14));
    auto band = [&](int y, int height, COLORREF color) {
      RECT zone{0, y, w, y + height};
      SetDCBrushColor(dc, color);
      FillRect(dc, &zone, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    };
    band(0, h, RGB(10,16,34));
    band(h/2, 3*unit, RGB(20,46,76));
    band(h/2, std::max(1,unit/12), RGB(72,218,228));
    SetBkMode(dc, TRANSPARENT);
    auto line = [&](int y, int size, COLORREF ink, const std::wstring& text) {
      HFONT font = CreateFontW(-size,0,0,0,FW_BOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
          OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
      auto old = font ? SelectObject(dc, font) : nullptr;
      RECT bounds{0,y,w,y+size*2};
      SetTextColor(dc, ink);
      DrawTextW(dc,text.c_str(),-1,&bounds,DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
      if (old) SelectObject(dc,old);
      if (font) DeleteObject(font);
    };
    line(h/2-6*unit,unit,RGB(72,218,228),L"LEGACY    /    REPLAY");
    line(h/2-4*unit,2*unit,RGB(255,255,255),L"Save this replay?");
    line(h/2+unit/2,unit,RGB(255,255,255),adapter_ ? L"[X]  Save        [B]  Discard"
                                                  : L"[X]  Save        [B]  Discard      /      Keys I and K");
    line(h/2+4*unit,unit,RGB(204,220,240),L"Closes without saving in " + std::to_wstring(seconds_) + L" s");
    EndPaint(window_, &paint);
  }
  WINDOWPLACEMENT before_{sizeof(WINDOWPLACEMENT)};
  PadSlots<XUSER_MAX_COUNT> slots_;
  static os::Pad keyboard() {
    auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    os::Pad p;
    p.kind = os::PadKind::Pro;
    constexpr struct { int key; uint32_t button; } map[] = {
        {'J', os::PAD_A}, {'K', os::PAD_B}, {'I', os::PAD_X}, {'U', os::PAD_Y}, {'L', os::PAD_R}, {'Q', os::PAD_L}, {'O', os::PAD_ZR}, {'E', os::PAD_ZL},
        {VK_RETURN, os::PAD_PLUS}, {VK_BACK, os::PAD_MINUS}, {'T', os::PAD_UP}, {'G', os::PAD_DOWN}, {'F', os::PAD_LEFT}, {'H', os::PAD_RIGHT}};
    if (!down(VK_MENU)) for (auto [key, button] : map) if (down(key)) p.buttons |= button;
    p.left_x = float(down('D')) - float(down('A')); p.left_y = float(down('W')) - float(down('S'));
    if (p.left_x != 0 && p.left_y != 0) { p.left_x *= .7071f; p.left_y *= .7071f; }
    p.right_x = float(down(VK_RIGHT)) - float(down(VK_LEFT)); p.right_y = float(down(VK_UP)) - float(down(VK_DOWN));
    return p;
  }
  void whole_screen() {
    MONITORINFO m{sizeof m};
    if (!full_ && GetWindowPlacement(window_, &before_) && GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTOPRIMARY), &m)) {
      SetWindowLongW(window_, GWL_STYLE, WS_POPUP | WS_VISIBLE);
      SetWindowPos(window_, HWND_TOP, m.rcMonitor.left, m.rcMonitor.top, m.rcMonitor.right - m.rcMonitor.left, m.rcMonitor.bottom - m.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
      full_ = true;
    } else if (full_) {
      SetWindowLongW(window_, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
      SetWindowPlacement(window_, &before_);
      SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
      full_ = false;
    }
  }
  static LRESULT CALLBACK message(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_NCCREATE) SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)b)->lpCreateParams);
    auto* self = (Window*)GetWindowLongPtrW(w, GWLP_USERDATA);
    switch (m) {
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
      case WM_KILLFOCUS: if (self) self->focus_lost_ = true; break;
#endif
      case WM_CLOSE: if (self) self->closing = true; return 0;
      case WM_SIZE: if (self) { self->width = LOWORD(b); self->height = HIWORD(b); self->resized = true; if (self->seconds_) InvalidateRect(w, nullptr, FALSE); } return 0;
      case WM_PAINT: if (self && self->seconds_) { self->paint_choice(); return 0; } break;
      case WM_ERASEBKGND: return 1;
      case WM_SYSKEYDOWN: if (self && a == VK_RETURN && !(b & (1 << 30))) { self->whole_screen(); return 0; } break;
      case WM_SYSCHAR: if (a == VK_RETURN) return 0; break;       // no beep for Alt+Enter
      case WM_SYSCOMMAND: if ((a & 0xFFF0) == SC_KEYMENU || (a & 0xFFF0) == SC_SCREENSAVE || (a & 0xFFF0) == SC_MONITORPOWER) return 0; break;
    }
    return DefWindowProcW(w, m, a, b);
  }
};
#else
class Window {
public:
  bool closing = false, resized = false;
  uint32_t width = 1280, height = 720;
  bool open() { return true; }
  void* program() const { return nullptr; }
  void* handle() const { return nullptr; }
  void pump() {}
  void title(const std::string&) {}
  driver::Pads pads(InputTiming::Frame* = nullptr) { driver::Pads p; p.player[0].kind = os::PadKind::Pro; return p; }
};
#endif

// The game hands over sound while it runs; another thread feeds it to the speakers. See host/README.md.
class Speakers {
public:
#ifdef _WIN32
  Speakers() {
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_) {
      const DWORD code = GetLastError();
      feed_.stop();
      std::fprintf(stderr, "no sound: stop event error %lu\n", code);
      return;
    }
    int16_t silence[2 * sound::PAIRS]{};
    for (int i = 0; i < 16; ++i) feed_.submit(sound::TV, silence);     // 48 ms to start with
    try {
      thread_ = std::thread([this] {
        host::windows::Output out;
        HRESULT r = out.start(feed_.queue);
        if (FAILED(r)) {
          feed_.stop();
          std::fprintf(stderr, "no sound: error %08lX\n", (unsigned long)r);
          return;
        }
        HANDLE wake[] = {stop_, out.event()};
        r = feed_.run([&](DWORD ms) { return WaitForMultipleObjects(2, wake, FALSE, ms); },
                      [&](auto& queue) { return out.refill(queue); });
        if (FAILED(r)) std::fprintf(stderr, "the sound stopped: error %08lX\n", (unsigned long)r);
        if (feed_.checks) std::fprintf(stderr, "audio padding checks after timeout: %llu\n",
                                      (unsigned long long)feed_.checks);
      });
    } catch (const std::system_error& error) {
      feed_.stop();
      std::fprintf(stderr, "no sound: worker creation failed (%d)\n", error.code().value());
    }
  }
  ~Speakers() {
    feed_.stop();
    if (stop_) SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    if (stop_) CloseHandle(stop_);
  }
  void take(sound::Device d, const int16_t* pairs) { feed_.submit(d, pairs); }
  uint64_t dropped() const { return feed_.dropped(); }
  uint64_t silenced() const { return feed_.queue.silenced(); }

private:
  host::windows::SpeakerFeed feed_;
  HANDLE stop_ = nullptr;
  std::thread thread_;
#else
  void take(sound::Device, const int16_t*) {}
  uint64_t dropped() const { return 0; }
  uint64_t silenced() const { return 0; }
#endif
};

// Sleeps most of the way and watches the clock for the rest.
inline void wait_until(Clock::time_point t) {
  const auto almost = t - std::chrono::microseconds(1500);
  if (Clock::now() < almost) std::this_thread::sleep_until(almost);
  while (Clock::now() < t) std::this_thread::yield();
}
}  // namespace play
