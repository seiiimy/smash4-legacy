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

// Duplicate the synthetic ID 0 pair as ID 1 without changing its syntax
// or dimensions. Work on the RBSP so emulation prevention and end padding
// remain correct when ue(0) = 1 grows to ue(1) = 010.
Bytes alternate_set(const Bytes& parameter, bool sequence) {
    const size_t header = parameter.at(2) == 1 ? 3 : 4;
    check((parameter.at(header) & 31) == (sequence ? 7 : 8), "parameter NAL type");
    Bytes out(parameter.begin(), parameter.begin() + header + 1), bits;
    unsigned zeros = 0;
    for (size_t i = header + 1; i < parameter.size(); ++i) {
        const auto byte = parameter[i];
        if (zeros >= 2 && byte == 3) { zeros = 0; continue; }
        for (int j = 7; j >= 0; --j) bits.push_back((byte >> j) & 1);
        zeros = byte ? 0 : zeros + 1;
    }
    while (!bits.empty() && !bits.back()) bits.pop_back(); // keep rbsp_stop_one_bit
    const size_t first = sequence ? 24 : 0;
    const size_t count = sequence ? 1 : 2; // PPS and its referenced SPS
    check(bits.size() > first + count, "short parameter RBSP");
    for (size_t i = 0; i < count; ++i) {
        const auto pos = first + i * 3;
        check(bits.at(pos) == 1, "fixture must start with parameter ID zero");
        bits[pos] = 0;
        bits.insert(bits.begin() + pos + 1, {1, 0});
    }
    while (bits.size() % 8) bits.push_back(0);
    zeros = 0;
    for (size_t i = 0; i < bits.size(); i += 8) {
        uint8_t byte = 0;
        for (size_t j = 0; j < 8; ++j) byte = uint8_t((byte << 1) | bits[i + j]);
        if (zeros >= 2 && byte <= 3) { out.push_back(3); zeros = 0; }
        out.push_back(byte);
        zeros = byte ? 0 : zeros + 1;
    }
    return out;
}

void reject_picture(const Bytes& packet, const char* reason) {
    upload(packet);
    check(!invoke("H264DECSetBitstream", {work, input, uint32_t(packet.size())}), "queue order check");
    const auto before = state::hash_memory();
    const auto callbacks = os::rd32(vars + 0x28);
    check(invoke("H264DECExecute", {work, pixels}) == stream_error &&
          os::rd32(vars + 0x28) == callbacks && state::hash_memory() == before, reason);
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
    // The opening prepends the decoder configuration to an AUD-led IDR.
    const auto sps = partial_idr(a, {}, 7);
    const auto pps = partial_idr(a, {}, 8);
    Bytes opening(sps.begin() + 6, sps.end());
    opening.insert(opening.end(), pps.begin() + 6, pps.end());
    opening.insert(opening.end(), sps.begin(), sps.begin() + 6);
    opening.insert(opening.end(), bare.begin(), bare.end());
    sample(opening, x, 3);
    sample(b, y, 4);
    check(state::load(101), "restore after configuration prefix");
    opening.insert(opening.begin(), sps.begin() + 6, sps.end());
    reject_picture(opening, "accepted extra header before delimiter");
    check(state::load(101), "restore after invalid configuration prefix");
    play_groups(false, keys, b, x, y);
    const auto final = state::hash_memory();
    check(state::load(101), "rewind over multiple IDRs");
    play_groups(true, keys, b, x, y);
    check(state::hash_memory() == final, "long replay differs");
    // A dependent picture refreshes the same PPS ID. Change only
    // nal_ref_idc between two legal nonzero values to distinguish the
    // two definitions without changing the FFmpeg reference pixels.
    check(state::load(101), "restore before parameter refresh");
    auto refreshed = partial_idr(a, {}, 8);
    refreshed.erase(refreshed.begin(), refreshed.begin() + 6); // omit the synthetic AUD
    const size_t header = refreshed.at(2) == 1 ? 3 : 4;
    check((refreshed.at(header) & 31) == 8, "PPS header");
    refreshed[header] = refreshed[header] == 0x68 ? 0x48 : 0x68;
    auto dependent = b;
    size_t slice = 2;
    while (slice + 1 < b.size() && (b[slice] != 1 || b[slice - 1] || b[slice - 2] ||
                                   (b[slice + 1] & 31) != 1)) ++slice;
    check(slice + 1 < b.size(), "dependent slice");
    const size_t offset = slice >= 3 && !b[slice - 3] ? slice - 3 : slice - 2;
    dependent.insert(dependent.begin() + offset, refreshed.begin(), refreshed.end());
    sample(dependent, y, 3);
    state::save(102);
    sample(keys[1], x, 4); // IDR with SPS only
    const auto packet = uint32_t(keys[1].size() + refreshed.size());
    check(os::rd32(work + 40) == 4 + packet && os::rd32(work + 0x100) == packet,
          "expected one updated packet");
    const auto* updated = ppc::span(work + 0x104, packet, false);
    check(!std::memcmp(updated + keys[1].size() - bare.size(), refreshed.data(), refreshed.size()),
          "discarded PPS refresh from dependent picture");
    check(state::load(102), "restore refreshed history");
    const auto second_length = work + 0x104 + os::rd32(work + 0x100);
    os::wr32(second_length, os::rd32(work + 40));
    upload(keys[1]);
    check(!invoke("H264DECSetBitstream", {work, input, uint32_t(keys[1].size())}), "queue partial IDR");
    const auto invalid = state::hash_memory();
    check(invoke("H264DECExecute", {work, pixels}) == stream_error && state::hash_memory() == invalid,
          "malformed dependent packet accepted during restart");
    // A second access unit, a late header or a new delimiter after the
    // first slice must not be silently hidden by a successful first frame.
    const std::array<Bytes, 3> suffixes{refreshed, bare, Bytes{0, 0, 0, 1, 9, 0xf0}};
    for (const auto& suffix : suffixes) {
        check(state::load(102), "restore saved order check");
        const auto used = os::rd32(work + 40);
        const auto added = uint32_t(suffix.size());
        check(used + added <= room - 0x100, "fixture history capacity");
        std::memcpy(ppc::span(work + 0x100 + used, added, true), suffix.data(), added);
        os::wr32(work + 40, used + added);
        os::wr32(second_length, os::rd32(second_length) + added);
        reject_picture(bare, "ignored invalid NAL order in saved P packet");
    }
    for (const auto& suffix : suffixes) {
        check(state::load(101), "restore incoming order check");
        auto invalid_order = b;
        invalid_order.insert(invalid_order.end(), suffix.begin(), suffix.end());
        reject_picture(invalid_order, "ignored invalid NAL order in incoming P packet");
    }

    check(state::load(101), "restore before prefix check");
    auto prefixed = b;
    prefixed.insert(prefixed.begin(), {0, 0});
    prefixed[0] = 0x7f;
    reject_picture(prefixed, "nonzero junk before start code");
    prefixed[0] = 0;
    sample(prefixed, y, 3);

    // P still references 0. A later, unused ID 1 pair must not replace the
    // latest ID 0 PPS refresh when the next IDR requests ID 0 again.
    check(state::load(101), "restore before advertising ID 1");
    auto sequence = partial_idr(a, {}, 7);
    sequence.erase(sequence.begin(), sequence.begin() + 6);
    auto unused = alternate_set(sequence, true);
    const auto alternate = alternate_set(refreshed, false);
    unused.insert(unused.end(), alternate.begin(), alternate.end());
    auto advertised = dependent;
    advertised.insert(advertised.begin() + offset + refreshed.size(), unused.begin(), unused.end());
    sample(advertised, y, 3);
    sample(bare, x, 4);
    auto wanted = sequence;
    wanted.insert(wanted.end(), refreshed.begin(), refreshed.end());
    wanted.insert(wanted.end(), bare.begin(), bare.end());
    check(os::rd32(work + 40) == 4 + wanted.size() && os::rd32(work + 0x100) == wanted.size() &&
          !std::memcmp(ppc::span(work + 0x104, uint32_t(wanted.size()), false), wanted.data(), wanted.size()),
          "unused pair displaced the requested refreshed pair");
    sample(b, y, 5);
    std::printf("PASS %d checks. Split inflate, synthetic IDR and P, independent NV12, rollback and guest callbacks\n", checks);
}
