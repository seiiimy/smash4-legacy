// SPDX-License-Identifier: GPL-3.0-or-later
// Use with video_fixture.py and only the generated synthetic screen guest.
#include "../../runtime/os/os.h"
#include "../../runtime/state/save.h"
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

namespace {
constexpr uint32_t work = 0x20000000, input = 0x20200000, pixels = 0x20300000;
constexpr uint32_t vars = 0x20400000, callback = 0x10040;
constexpr uint32_t bad = 0x01010000, stream_error = 0x01000000;
ppc::Context c{};
int checks = 0;
void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL video: %s\n", message); std::exit(1); }
    ++checks;
}
uint32_t invoke(const char* name, std::initializer_list<uint32_t> args, double seconds = 0) {
    auto fn = os::function("h264", name);
    check(fn != nullptr, name);
    int i = 3;
    for (auto arg : args) c.r[i++] = arg;
    c.r[1] = vars + 0x10000;
    c.f[1].ps0 = seconds;
    fn(c, ppc::g_memory);
    return c.r[3];
}
void receive(ppc::Context& cpu, uint8_t*) {
    const auto out = cpu.r[3];
    check(os::rd32(out) == 1 && os::rd32(out + 8) == 0x1234abcd, "callback frame count or user pointer");
    const auto result = os::rd32(os::rd32(out + 4));
    check(os::rd32(result + 0x44) == pixels && os::rd32(result + 0x10) == 64 &&
          os::rd32(result + 0x14) == 48 && os::rd32(result + 0x18) == 256, "NV12 descriptor");
    os::wr64(vars + 0x20, os::rd64(result + 8));
    os::wr32(vars + 0x28, os::rd32(vars + 0x28) + 1);
}
using Bytes = std::vector<uint8_t>;
Bytes load(const char* file) {
    std::ifstream src(file, std::ios::binary);
    check(src.good(), "fixture path");
    return Bytes(std::istreambuf_iterator<char>(src), {});
}
void upload(const Bytes& bytes) {
    check(!bytes.empty() && bytes.size() < 0x100000, "sample length");
    std::memcpy(ppc::span(input, uint32_t(bytes.size()), true), bytes.data(), bytes.size());
}
void sample(const Bytes& bits, const Bytes& nv12, unsigned index) {
    upload(bits);
    const double timestamp = index + .125;
    check(invoke("H264DECSetBitstream", {work, input, uint32_t(bits.size())}, timestamp) == 0, "set stream");
    check(invoke("H264DECExecute", {work, pixels}) == 0, "decode");
    check(os::rd32(vars + 0x28) == index + 1 && os::rd64(vars + 0x20) == std::bit_cast<uint64_t>(timestamp),
          "callback counter or double timestamp");
    check(nv12.size() == 64 * 72, "NV12 fixture length");
    for (unsigned y = 0; y < 72; ++y) {
        const auto* row = ppc::span(pixels + y * 256, 256, false);
        check(std::memcmp(row, nv12.data() + y * 64, 64) == 0, "NV12 pixels");
        check(row[64] == 0xcd && row[255] == 0xcd, "row padding overwritten");
    }
}
// Build a later IDR carrying just one parameter set. An access unit
// delimiter must still be the first NAL in the rebuilt packet.
Bytes partial_idr(const Bytes& opening, const Bytes& bare, uint8_t keep) {
    Bytes out{0, 0, 0, 1, 9, 0xf0};
    size_t start = opening.size();
    for (size_t i = 2; i + 1 < opening.size(); ++i) {
        if (opening[i] != 1 || opening[i - 1] || opening[i - 2]) continue;
        const size_t at = i >= 3 && !opening[i - 3] ? i - 3 : i - 2;
        if (start != opening.size()) {
            out.insert(out.end(), opening.begin() + start, opening.begin() + at);
            out.insert(out.end(), bare.begin(), bare.end());
            return out;
        }
        if ((opening[i + 1] & 31) == keep) start = at;
    }
    check(false, "missing parameter set");
    return {};
}

// Cross the old 256-packet limit with alternating dependent pictures.
// Periodic flushes must drop queued input without losing the reference.
void play_groups(bool skip, const std::array<Bytes, 3>& keys,
                 const Bytes& b, const Bytes& x, const Bytes& y) {
    // The checkpoint holds the first successfully rebuilt bare IDR.
    const auto size = os::rd32(work + 0x100);
    const auto* saved = ppc::span(work + 0x104, size, false);
    const Bytes expected(saved, saved + size);
    for (unsigned i = 0; i < 130; ++i) {
        const auto& key = keys[i % keys.size()];
        if (skip && i % 8 == 7) {
            upload(b);
            check(!invoke("H264DECSetBitstream", {work, input, uint32_t(b.size())}), "queue before skip");
            check(!invoke("H264DECEnd", {work}) && !invoke("H264DECBegin", {work}), "skip queued packet");
            check(invoke("H264DECExecute", {work, pixels}) == bad, "skipped packet survived flush");
        }
        sample(key, x, 2 * i + 3);
        check(os::rd32(work + 40) == 4 + os::rd32(work + 0x100), "prior group retained across IDR");
        const unsigned prefix = i % keys.size() == 0 ? 0 : 6;
        check(os::rd32(work + 0x100) == prefix + size, "missing or duplicated parameter set");
        const auto* packet = ppc::span(work + 0x104, prefix + size, false);
        check(!std::memcmp(packet, key.data(), prefix), "misplaced access unit delimiter");
        check(!std::memcmp(packet + prefix, expected.data(), size), "incorrect parameter set order");
        sample(b, y, 2 * i + 4);
    }
}

void zlib_rollback() {
    // One stored block containing "abc". The first output call can hold
    // just one byte. The next call uses the all-ones capacity sentinel.
    constexpr uint32_t z = 0x21000000, in = z + 0x100, out = z + 0x200, version = z + 0x300;
    const uint8_t data[] = {0x78, 1, 1, 3, 0, 0xfc, 0xff, 97, 98, 99, 2, 0x4d, 1, 0x27};
    std::memcpy(ppc::span(in, sizeof data, true), data, sizeof data);
    std::memcpy(ppc::span(version, 6, true), "1.2.5", 6);
    ppc::set_function(callback + 4, [](ppc::Context& cpu, uint8_t*) {
        const uint32_t allocations = os::rd32(vars + 0x80);
        check(allocations < 2 && cpu.r[4] * cpu.r[5] <= 0x10000, "zlib allocation");
        cpu.r[3] = 0x22000000 + allocations * 0x10000;
        os::wr32(vars + 0x80, allocations + 1);
    });
    ppc::set_function(callback + 8, [](ppc::Context&, uint8_t*) {
        os::wr32(vars + 0x80, os::rd32(vars + 0x80) - 1);
    });
    auto call = [&](const char* name, std::initializer_list<uint32_t> args) {
        const auto fn = os::function("zlib125", name);
        check(fn != nullptr, name);
        c.r[1] = vars + 0x10000;
        int i = 3;
        for (auto v : args) c.r[i++] = v;
        fn(c, ppc::g_memory);
        return c.r[3];
    };
    os::wr32(z + 32, callback + 4);
    os::wr32(z + 36, callback + 8);
    check(call("deflateInit2_", {z, 6, 8, 0x80000000, 8, 0, version, 56}) == uint32_t(-2),
          "invalid signed window bits");
    check(!call("inflateInit_", {z, version, 56}), "inflate initialization");
    os::wr32(z, in);
    os::wr32(z + 4, sizeof data);
    os::wr32(z + 12, out);
    os::wr32(z + 16, 1);
    check(!call("inflate", {z, 0}) && os::rd32(z + 20) == 1, "split inflate");
    state::save(7);
    auto finish = [&] {
        os::wr32(z + 16, UINT32_MAX);
        check(call("inflate", {z, 4}) == 1 && os::rd32(z + 20) == 3 && os::rd32(z + 16) == UINT32_MAX - 2 &&
              std::memcmp(ppc::span(out, 3, false), "abc", 3) == 0, "max capacity sentinel");
        check(!call("inflateEnd", {z}) && !os::rd32(vars + 0x80), "allocation lifetime");
        return state::hash_memory();
    };
    const auto end = finish();
    check(state::load(7) && finish() == end, "split inflate rollback");
    state::forget();
}
} // namespace

int main(int argc, char** argv) {
    const bool unavailable = argc == 6 && !std::strcmp(argv[5], "--unavailable");
    if ((argc != 5 && !unavailable) || !state::init()) return 2;
    zlib_rollback();
    const auto a = load(argv[1]), b = load(argv[2]), x = load(argv[3]), y = load(argv[4]);
    check(x != y, "identical reference frames");
    ppc::set_function(callback, receive);
    os::wr32(vars, 0x1234abcd);
    check(invoke("H264DECInitParam", {0, work}) == bad, "empty work buffer");
    check(invoke("H264DECInitParam", {1024, 0}) == bad, "null work buffer");
    check(invoke("H264DECMemoryRequirement", {66, 10, 64, 48, vars + 4}) == 0, "memory requirement");
    const auto room = os::rd32(vars + 4);
    check(room >= 1024 && room <= 0x100000, "unexpected requirement");
    check(invoke("H264DECInitParam", {room, work}) == 0, "initialize");
    check(invoke("H264DECSetParam_FPTR_OUTPUT", {work, callback}) == 0, "output function");
    check(invoke("H264DECSetParam_OUTPUT_PER_FRAME", {work, 1}) == 0, "immediate output");
    check(invoke("H264DECSetParam_USER_MEMORY", {work, vars}) == 0, "set user pointer");
    check(invoke("H264DECSetParam_USER_MEMORY", {work, 0}) == bad, "null user pointer location");
    check(invoke("H264DECOpen", {work}) == 0 && invoke("H264DECBegin", {work}) == 0, "begin stream");
    check(invoke("H264DECExecute", {work, pixels}) == bad, "no bitstream");
    check(invoke("H264DECSetBitstream", {work, 0xfffffff0, 32}) == bad, "invalid range");
    upload(a);
    check(invoke("H264DECGetImageSize", {input, uint32_t(a.size()), 0, vars + 8, vars + 12}) == 0 &&
          os::rd32(vars + 8) == 64 && os::rd32(vars + 12) == 48, "SPS dimensions");
    upload({0, 0, 1, 0x67, 66, 0, 10, 0x80});
    check(invoke("H264DECGetImageSize", {input, 8, 0, vars + 8, vars + 12}) == stream_error, "truncated SPS");
    upload({0, 0, 1, 0x67, 66, 0, 10, 0x80, 0, 0, 1, 0x68, 0xff, 0xff});
    check(invoke("H264DECGetImageSize", {input, 14, 0, vars + 8, vars + 12}) == stream_error, "SPS crossed NAL");
    check(invoke("H264DECSetBitstream", {work, input, 8}) == 0, "invalid sample setup");
    check(invoke("H264DECExecute", {work, pixels}) == stream_error && !os::rd32(vars + 0x28),
          "invalid stream reported a frame");
    std::memset(ppc::span(pixels, 256 * 72, true), 0xcd, 256 * 72);
    upload(a);
    check(!invoke("H264DECSetBitstream", {work, input, uint32_t(a.size())}), "valid bitstream");
    check(invoke("H264DECExecute", {work, work}) == bad && invoke("H264DECExecute", {work, input}) == bad &&
          invoke("H264DECExecute", {work, 0xfffffff0}) == bad, "overlapping or invalid target");
    if (unavailable) {
        const auto before = state::hash_memory();
        check(invoke("H264DECExecute", {work, pixels}) == stream_error &&
              !os::rd32(vars + 0x28) && state::hash_memory() == before, "unavailable backend mutated state");
        std::printf("PASS %d checks. No backend, no frame, no guest mutation\n", checks);
        return 0;
    }
    sample(a, x, 0);
    state::save(100);
    const auto first = state::hash_memory();
    sample(b, y, 1);
    const auto second = state::hash_memory();
    check(first != second && state::load(100) && state::hash_memory() == first, "rollback");
    // A flush between dependent packets must preserve the restored IDR.
    check(!invoke("H264DECEnd", {work}) && !invoke("H264DECBegin", {work}), "resume stream");
    sample(b, y, 1);
    check(state::hash_memory() == second, "replayed output differs");
    // Reuse the configured parameter sets at a new IDR boundary. Only
    // the new access unit should remain in the rollback history.
    size_t pos = 2;
    while (pos + 1 < a.size() && (a[pos] != 1 || a[pos - 1] || a[pos - 2] || (a[pos + 1] & 31) != 5)) ++pos;
    check(pos + 1 < a.size(), "IDR start");
    const Bytes bare(a.begin() + pos - 2, a.end());
    const auto length = os::rd32(work + 0x100);
    os::wr32(work + 0x100, os::rd32(work + 40));
    upload(bare);
    check(!invoke("H264DECSetBitstream", {work, input, uint32_t(bare.size())}), "set IDR after corrupted history");
    const auto corrupt = state::hash_memory();
    check(invoke("H264DECExecute", {work, pixels}) == stream_error && state::hash_memory() == corrupt,
          "invalid history changed guest state");
    os::wr32(work + 0x100, length);
    sample(bare, x, 2);
    check(os::rd32(work + 40) == 4 + os::rd32(work + 0x100), "history restarted at IDR");
    const auto restarted = state::hash_memory();
    sample(b, y, 3);
    check(state::load(100), "restore before IDR");
    sample(b, y, 1);
    sample(bare, x, 2);
    check(state::hash_memory() == restarted, "restarted group differs after restore");
    check(invoke("H264DECEnd", {work}) == 0 && invoke("H264DECClose", {work}) == 0, "close");
    check(invoke("H264DECExecute", {work, pixels}) == bad, "execute after close");
    check(!invoke("H264DECOpen", {work}) && !invoke("H264DECBegin", {work}), "reopen stream");
    upload(bare);
    check(!invoke("H264DECSetBitstream", {work, input, uint32_t(bare.size())}), "set unconfigured IDR");
    check(invoke("H264DECExecute", {work, pixels}) == stream_error, "reopen inherited parameter sets");
    upload(b);
    check(!invoke("H264DECSetBitstream", {work, input, uint32_t(b.size())}), "set dependent packet");
    check(invoke("H264DECExecute", {work, pixels}) == stream_error && os::rd32(vars + 0x28) == 3,
          "new stream inherited a reference or issued a callback");
    sample(a, x, 3);
    sample(b, y, 4);
    // Restore the earlier checkpoint after closing and starting a fresh stream.
    check(state::load(100), "rewind over skip and restart");
    sample(b, y, 1);
    sample(bare, x, 2);
    check(state::hash_memory() == restarted, "restart leaked into restored stream");
    const std::array<Bytes, 3> keys{bare, partial_idr(a, bare, 7), partial_idr(a, bare, 8)};
    state::save(101);
    play_groups(false, keys, b, x, y);
    const auto final = state::hash_memory();
    check(state::load(101), "rewind over multiple IDRs");
    play_groups(true, keys, b, x, y);
    check(state::hash_memory() == final, "long replay differs");
    std::printf("PASS %d checks. Split inflate, synthetic IDR and P, independent NV12, rollback and guest callbacks\n", checks);
}
