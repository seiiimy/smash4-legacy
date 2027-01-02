// SPDX-License-Identifier: GPL-3.0-or-later
// Input from video_group.py. Read compressed access units and separate
// per-picture reference checksums. Never open a window or audio device.
#include "../../runtime/os/video_mf.h"
#include <cstdio>
#include <cstdlib>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {
void require(bool ok, const char* reason) {
    if (!ok) {
        std::fprintf(stderr, "FAIL %s\n", reason);
        std::exit(1);
    }
}
uint32_t word() {
    uint8_t b[4];
    require(std::fread(b, 1, sizeof b, stdin) == sizeof b, "short field");
    return b[0] | b[1] << 8 | b[2] << 16 | uint32_t(b[3]) << 24;
}
uint32_t framecrc(const std::vector<uint8_t>& data) {
    // FFmpeg framecrc uses Adler-32 with an initial value of zero.
    uint32_t a = 0, b = 0;
    for (size_t pos = 0; pos < data.size();) {
        const size_t end = data.size() - pos < 4096 ? data.size() : pos + 4096;
        while (pos < end) {
            a += data[pos++];
            b += a;
        }
        a %= 65521;
        b %= 65521;
    }
    return (b << 16) | a;
}
#ifdef S4_HAS_MF_VIDEO
void check_output_storage() {
    using namespace s4_video;
    Runtime runtime;
    require(runtime.active, "decoder runtime");
    Decoder d{{}, {}, 0, 64, 48, 0};
    d.info.cbSize = 64 * 72;
    ComPtr<IMFSample> first, next;
    ComPtr<IMFMediaBuffer> before, after;
    require(d.output_sample(first) && SUCCEEDED(first->GetBufferByIndex(0, &before)) &&
            SUCCEEDED(before->SetCurrentLength(d.info.cbSize)) &&
            SUCCEEDED(first->SetSampleTime(42)), "prepare used output");
    first.Reset();
    DWORD bytes = 0;
    LONGLONG stamp = 0;
    require(d.output_sample(next) && SUCCEEDED(next->GetBufferByIndex(0, &after)) &&
            before.Get() == after.Get() && SUCCEEDED(after->GetCurrentLength(&bytes)) &&
            !bytes && FAILED(next->GetSampleTime(&stamp)), "reuse storage without stale data");
}
#endif
}

int main(int argc, char** argv) {
    const bool check_init = argc == 2 && !std::strcmp(argv[1], "--check-init");
    if (argc != 1 && !check_init) return 2;
    os::video_trace = [](const char* op, double, uint32_t result) {
        std::fprintf(stderr, "Decoder rejected %s code=0x%08X\n", op, result);
    };
    if (check_init) {
#ifdef S4_HAS_MF_VIDEO
        using namespace s4_video;
        Runtime runtime;
        if (!runtime.active) return 1;
        // Both packet ordering modes, no packets, speakers, files or windows.
        for (LONGLONG mode : {-1, 0}) {
            Decoder d{{}, {}, 0, 1920, 1080, mode};
            if (!d.init()) return 1;
        }
        std::puts("PASS decoder initialization 1920x1080 NV12 both modes");
        return 0;
#else
        std::fputs("SKIP build has no Media Foundation decoder\n", stderr);
        return 77;
#endif
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    using namespace s4_video;
    const uint32_t w = word(), h = word(), count = word();
    require(w && h && w <= 2800 && h <= 1408 && count && count <= 256, "dimensions or count");
    const uint32_t stop = word();
    require(stop && stop <= count, "invalid stop position");
    std::vector<std::vector<uint8_t>> data(count);
    std::vector<Packet> packets;
    std::vector<uint32_t> order, expected;
    size_t total = 0;
    for (auto& bytes : data) {
        order.push_back(word());
        expected.push_back(word());
        uint32_t n = word();
        total += n;
        require(n && total <= 32u << 20, "packet size");
        bytes.resize(n);
        require(std::fread(bytes.data(), 1, n, stdin) == n, "short access unit");
        packets.push_back({bytes.data(), n});
    }
    require(std::getc(stdin)==EOF, "unexpected suffix");
    uint32_t received = 0;
    auto verify = [&](uint32_t i, const std::vector<uint8_t>& pixels) {
        require(i == received && i < count && pixels.size() == size_t(w) * h * 3 / 2, "frame order or layout");
        const auto got = framecrc(pixels);
        if (got != expected[i]) std::fprintf(stderr, "frame %u got %08x expected %08x\n", i, got, expected[i]);
        require(got == expected[i], "NV12 comparison");
        ++received;
        return true;
    };
    auto bad = order;
    if (count > 1) {
        bad.front() = bad.back();
        require(!present_group(packets, w, h, bad, verify) && !received, "duplicate index");
    }
    bad.front() = count;
    require(!present_group(packets, w, h, bad, verify) && !received, "index past end");
    bad = order;
    bad.pop_back();
    require(!present_group(packets, w, h, bad, verify) && !received, "short order");
    auto run = [&] {
        received = 0;
        const bool ok = present_group(packets, w, h, order, verify);
        if (!ok) std::fprintf(stderr, "received %u/%u\n", received, count);
        require(ok && received == count, "group output");
    };
#ifdef S4_HAS_MF_VIDEO
    check_output_storage();
    run();
    // A skip must abandon references and allow a clean restart.
    received = 0;
    auto skip = [&](uint32_t i, const auto& pixels) { return verify(i, pixels) && received < stop; };
    require(!present_group(packets, w, h, order, skip) && received == stop, "cancel delivery");
    run();
    if (count <= 16) {
        // Rebuild each prefix like the immediate guest path. The requested
        // access unit is last in coded order, not necessarily display order.
        // Limit the quadratic replay to small synthetic pictures.
        const uint32_t limit = w <= 64 && h <= 48 ? count : 1;
        std::vector<uint8_t> picture(1, 1);
        std::vector<Packet> prefix;
        for (uint32_t i = 0; i < limit; ++i) {
            prefix.push_back(packets[i]);
            require(decode(prefix, w, h, picture) && framecrc(picture) == expected[order[i]],
                    "immediate mode replay");
        }
        require(!decode({}, w, h, picture) && picture.empty(), "stale picture");
    }
    std::printf("PASS %u frames twice, cancel after %u and restart, invalid order rejected\n", count, stop);
#else
    (void)run;
    require(!present_group(packets, w, h, order, verify) && !received, "backend unavailable");
    std::puts("SKIP unavailable decoder");
    return 77;
#endif
}
