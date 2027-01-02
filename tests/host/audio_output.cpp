// SPDX-License-Identifier: GPL-3.0-or-later
// Deterministic PCM counters only. No audio client, hardware or real clock.
#include "../../host/confirmed_audio.h"
#include "../../host/windows_devices.h"
#include <cstdio>
#include <cstdlib>
#include <functional>

void (*sound::sink)(sound::Device, const int16_t*) = nullptr;

namespace {
void check(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "Audio handoff failed at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(x) check((x), __LINE__)
constexpr int priming = 16 * sound::PAIRS;  // same 48 ms start as play::Speakers
constexpr int frames = 3600;
constexpr int elapsed_pairs(int n) { return n * 8008 / 10; } // 48 kHz at 60000/1001 Hz
constexpr int16_t value(int n) { return int16_t((n % 60001) - 30000); }

int digest_calls;
void digest(sound::Device d, const int16_t* samples) {
    CHECK(d == (digest_calls % 2 ? sound::GAMEPAD : sound::TV));
    CHECK(samples[0] == digest_calls);
    ++digest_calls;
}

// A play window replaces the driver's digest sink with a speaker callback.
// That callback must hear only the replacement frame, never predictions or
// the same audio again during a pause redraw.
int heard, observed;
int16_t first;
void speaker(sound::Device d, const int16_t* block) {
    CHECK(d == sound::TV);
    first = block[0];
    ++heard;
}

void window_handoff() {
    sound::driver_digest = [](sound::Device, const int16_t*) { ++observed; };
    sound::sink = speaker;
    {
        host::ConfirmedAudio audio;
        CHECK(audio.install());
        auto emit = [](int16_t value) {
            int16_t block[2 * sound::PAIRS]{value};
            sound::sink(sound::TV, block);
        };
        CHECK(audio.begin(1));
        emit(10);
        CHECK(audio.finish() && !heard);
        CHECK(audio.begin(1));
        emit(20);
        CHECK(audio.finish() && !heard);
        CHECK(audio.publish(1, speaker) && heard == 1 && first == 20);
        CHECK(audio.discard_step([&] { emit(20); return true; }) && heard == 1);
        CHECK(!audio.publish(1, speaker));
        CHECK(audio.begin(2));
        emit(30);
        CHECK(audio.finish() && audio.begin(2) && audio.finish());
        CHECK(audio.publish(2, speaker) && heard == 1);
        CHECK(observed == 4);
    }
    CHECK(sound::sink == speaker);
    {
        host::ConfirmedAudio audio;
        CHECK(audio.install());
        CHECK(audio.begin(1));
        int16_t block[2 * sound::PAIRS]{40};
        sound::sink(sound::TV, block);
        CHECK(audio.finish());
        sound::sink = speaker;
        CHECK(!audio.publish(1, speaker) && heard == 1 && observed == 5);
    }
    CHECK(sound::sink == speaker);
    sound::sink = sound::driver_digest = nullptr;
}

void rebuild() {
    sound::sink = sound::driver_digest = digest;
    {
        host::ConfirmedAudio audio;
        int16_t samples[2 * sound::PAIRS]{};
        auto emit = [&] {
            samples[0] = int16_t(digest_calls);
            sound::sink(digest_calls % 2 ? sound::GAMEPAD : sound::TV, samples);
        };
        int calls = 0;
        auto unexpected = [&] { ++calls; return true; };
        CHECK(!audio.discard_step(unexpected));
        CHECK(audio.install());
        auto installed = sound::sink;
        CHECK(audio.begin(1));
        CHECK(!audio.discard_step(unexpected));
        emit();
        CHECK(audio.finish() && audio.begin(2));
        emit();
        CHECK(audio.finish());
        int sent = 0;
        auto consume = [&](sound::Device d, const int16_t* block) {
            CHECK(d == (sent ? sound::GAMEPAD : sound::TV) && block[0] == sent);
            ++sent;
        };
        CHECK(audio.publish(1, consume));
        CHECK(audio.discard_step([&] {
            CHECK(!audio.discard_step(unexpected));
            CHECK(!audio.begin(2) && !audio.publish(2, consume));
            for (int i = 0; i < 20; ++i) emit(); // exceed normal frame capacity
            return true;
        }));
        CHECK(!audio.discard_step([&] { emit(); return false; }));
        try {
            audio.discard_step([&]() -> bool { emit(); throw 42; });
            CHECK(false);
        } catch (int value) { CHECK(value == 42); }
        CHECK(calls == 0 && digest_calls == 24 && sound::sink == installed);
        CHECK(sent == 1 && !audio.begin(1) && audio.publish(2, consume) && sent == 2);
        CHECK(audio.begin(3) && audio.finish() && audio.publish(3, consume) && sent == 2);
        CHECK(!audio.discard_step([] { sound::sink = nullptr; return true; }));
        sound::sink = installed;
        CHECK(!audio.begin(4) && !audio.discard_step(unexpected) && !calls);
    }
    CHECK(sound::sink == digest);
    sound::sink = sound::driver_digest = nullptr;
}

struct Endpoint {
    int16_t buffer[2 * 480]{};
    UINT32 wanted = 0;
    int cursor = -priming;
    HRESULT GetCurrentPadding(UINT32* filled) {
        *filled = 480 - wanted;
        return S_OK;
    }
    HRESULT GetBuffer(UINT32 n, BYTE** out) {
        CHECK(n == wanted && n <= 480);
        *out = reinterpret_cast<BYTE*>(buffer);
        return S_OK;
    }
    HRESULT ReleaseBuffer(UINT32 n, DWORD flags) {
        CHECK(n == wanted && !flags);
        for (UINT32 i = 0; i < n; ++i, ++cursor) {
            const int expected = cursor < 0 ? 0 : value(cursor);
            CHECK(buffer[i * 2] == expected && buffer[i * 2 + 1] == -expected);
        }
        return S_OK;
    }
};

void missed_render_event() {
    host::windows::SpeakerFeed feed;
    Endpoint device;
    device.cursor = 0;
    int16_t samples[2 * sound::PAIRS]{};
    for (int block = 0; block < 2; ++block) {
        for (int i = 0; i < sound::PAIRS; ++i) {
            samples[2*i] = value(block * sound::PAIRS + i);
            samples[2*i+1] = -samples[2*i];
        }
        feed.submit(sound::GAMEPAD, samples);
        feed.submit(sound::TV, samples);
    }
    // A timeout with space, a late signal on a now full endpoint, another
    // timeout while full, a real event and shutdown. No repeated PCM.
    const DWORD wakes[]{WAIT_TIMEOUT, WAIT_OBJECT_0+1, WAIT_TIMEOUT, WAIT_OBJECT_0+1, WAIT_OBJECT_0};
    const UINT32 room[]{80, 0, 0, 2*sound::PAIRS-80};
    unsigned waits = 0, services = 0;
    auto wait = [&](DWORD ms) {
        CHECK(ms > 0 && ms < 48 && waits < 5);
        return wakes[waits++];
    };
    auto refill = [&](auto& pipe) {
        CHECK(services < 4);
        device.wanted = room[services++];
        HRESULT hr = host::windows::service(device, device, 480, pipe);
        CHECK(hr == (device.wanted ? S_OK : S_FALSE));
        return hr;
    };
    CHECK(feed.run(wait,refill) == S_OK && waits == 5 && services == 4 && feed.checks == 2);
    CHECK(device.cursor == 2 * sound::PAIRS && !feed.dropped() && !feed.queue.silenced());
    feed.submit(sound::GAMEPAD, samples);
    feed.submit(sound::TV, samples);
    CHECK(feed.dropped() == sound::PAIRS);
    CHECK(feed.queue.pull(samples, 1) == 0);
}

void worker_errors() {
    int calls = 0;
    auto fail = [&](auto&) -> HRESULT { ++calls; return E_FAIL; };
    host::windows::SpeakerFeed wait_error;
    CHECK(wait_error.run([](DWORD) { SetLastError(ERROR_INVALID_HANDLE); return DWORD(WAIT_FAILED); },fail)
          == HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE));
    CHECK(calls == 0);
    host::windows::SpeakerFeed refill_error;
    CHECK(refill_error.run([](DWORD) { return DWORD(WAIT_TIMEOUT); },fail) == E_FAIL);
    CHECK(calls == 1 && refill_error.checks == 1);
    host::windows::SpeakerFeed closing;
    CHECK(closing.run([&](DWORD) { closing.stop(); return DWORD(WAIT_TIMEOUT); },fail) == S_OK);
    CHECK(calls == 1 && !closing.checks);
    int16_t silence[2 * sound::PAIRS]{};
    for (auto* pipe : {&wait_error, &refill_error, &closing}) {
        pipe->submit(sound::TV, silence);
        CHECK(pipe->dropped() == sound::PAIRS && pipe->queue.pull(silence, 1) == 0);
    }
}
}

int main() {
    missed_render_event();
    worker_errors();
    window_handoff();
    rebuild();
    host::PcmPipe<> queue;
    host::ConfirmedAudio confirmed;
    Endpoint endpoint;
    int16_t samples[2 * sound::PAIRS]{};
    for (int i = 0; i < 16; ++i) CHECK(queue.submit(sound::TV, samples));
    CHECK(confirmed.install());
    int generated = 0;
    // Irregular synthetic render wakes, independent of 144-pair producer blocks.
    auto drain = [&](int end) {
        while (endpoint.cursor < end) {
            endpoint.wanted = std::min(127 + (endpoint.cursor + priming) % 349, end - endpoint.cursor);
            CHECK(host::windows::service(endpoint, endpoint, 480, queue) == S_OK);
        }
    };
    for (int n = 1; n <= frames; ++n) {
        // Service before frame production to exercise the priming reserve.
        drain(elapsed_pairs(n) - priming);
        CHECK(confirmed.begin(n));
        std::fill_n(samples, 2 * sound::PAIRS, int16_t(32767));
        sound::sink(sound::TV, samples);
        CHECK(confirmed.finish());
        CHECK(confirmed.begin(n));
        while (generated + sound::PAIRS <= elapsed_pairs(n)) {
            for (int i = 0; i < sound::PAIRS; ++i, ++generated) {
                samples[2 * i] = value(generated);
                samples[2 * i + 1] = -value(generated);
            }
            sound::sink(sound::GAMEPAD, samples);
            sound::sink(sound::TV, samples);
        }
        CHECK(confirmed.finish() && confirmed.publish(n, std::ref(queue)));
        CHECK(!confirmed.publish(n, std::ref(queue)));
    }
    drain(generated);
    CHECK(endpoint.cursor == elapsed_pairs(frames) && !queue.silenced() && !queue.dropped());
    CHECK(queue.pull(samples, 1) == 0 && !samples[0] && !samples[1]);
    std::printf("PASS %d corrected frames, %d ordered stereo pairs, memory endpoint only\n", frames, generated);
}
