// SPDX-License-Identifier: GPL-3.0-or-later
// A boot-to-frame Legacy recording. The title handles every pick and menu
// transition itself. No external stage IDs, host paths or save bytes on disk.
#pragma once
#include "../game/modes/replay.h"
#include "../game/presentation/host_files.h"
#include "../runtime/driver/script.h"
#include "../runtime/files/content.h"
#include <string_view>

namespace host::title_replay {
namespace fs = std::filesystem;
namespace file = presentation::replay_file;

struct Request {
    const char* record = nullptr;  // directory
    const char* replay = nullptr;  // single replay-NNNNNN file
    const char* mode = nullptr;    // explicit policy for this directory
    const char* retry = nullptr;   // optional second directory after failed publication
    explicit operator bool() const { return record || replay || mode || retry; }
    bool valid(const os::Options& o, bool script, bool write_saves, uint64_t frames) const {
        if ((mode || retry) && !record) return false;
        if (mode && std::string_view(mode) != "auto" && std::string_view(mode) != "previous") return false;
        if (retry && (!*retry || std::string_view(retry) == record)) return false;
        return (record != nullptr) != (replay != nullptr) && script == (record != nullptr) &&
               *(record ? record : replay) && o.legacy_profile && o.game && *o.game &&
               !o.probe_update_only && !o.partial_archives && !write_saves &&
               frames && frames <= file::most_frames;
    }
};

inline fs::path path(const char* utf8) { return fs::path(reinterpret_cast<const char8_t*>(utf8)); }

// Keep the recording policy local to this directory. It never changes game
// settings and need not match for playback. Only an explicit mode writes it.
struct Policy {
    bool automatic = true, persisted = false;
    bool load(const fs::path& dir, const char* mode) {
        constexpr auto auto_text = "s4-title-save-1\nauto\n";
        constexpr auto previous_text = "s4-title-save-1\nprevious\n";
        const auto config = dir / ".legacy-save-mode";
        std::error_code error;
        const auto root = fs::symlink_status(dir, error);
        if (fs::is_symlink(root)) return false;
        // A file in place of the directory cannot hold a policy. Allow a
        // normal recording to reach the explicit write-failure retry path.
        if (fs::is_regular_file(root)) return !mode;
        const auto state = fs::symlink_status(config, error);
        if (state.type() != fs::file_type::not_found && !fs::is_regular_file(state)) return false;
        if (mode) {
            automatic = std::string_view(mode) == "auto";
            return presentation::files::write(config, automatic ? auto_text : previous_text);
        }
        if (!fs::exists(state)) return true;
        const auto value = presentation::files::read(config);
        if (value != auto_text && value != previous_text) return false;
        automatic = value == auto_text;
        persisted = true;
        return true;
    }
};

// A failed encode or exhausted sequence is not a write failure. Retry only
// after the disk store actually refused to publish this exact recording.
class Destination final : public presentation::ReplayStore {
    modes::ReplayDirectory disk;
    std::string fallback;
    bool write_failed = false;
public:
    Destination(const fs::path& dir, const char* retry) : disk(dir), fallback(retry ? retry : "") {}
    std::vector<std::string> names() override { return disk.names(); }
    std::optional<std::string> read(const std::string& name) override { return disk.read(name); }
    bool write(const std::string& name, const std::string& bytes) override {
        write_failed = !disk.write(name, bytes);
        return !write_failed;
    }
    bool redirect() {
        if (!write_failed || fallback.empty()) return false;
        auto dir = path(fallback.c_str());
        std::error_code error;
        if (fs::is_symlink(fs::symlink_status(dir, error))) return false;
        disk = modes::ReplayDirectory(std::move(dir));
        fallback.clear();
        return true;
    }
};

// This is a local change detector like the replay checksum. Use the mounted
// tree so changes inside an archive, loose updates and outfit overrides count.
// Never scan outside that tree. Cost is paid only on explicit replay runs.
inline std::optional<uint64_t> mounted_data() {
    const int count = content::count();
    if (!content::title() || count < 2 || !content::node(0).dir) return {};
    std::string chunk(1u << 20, '\0');
    std::string identity;
    auto add = [&](uint64_t value) { file::number(identity, value, 8); };
    add(content::title());
    add(count);
    for (int i = 0; i < count; ++i) {
        const auto& item = content::node(i);
        add(item.name.size());
        identity += item.name;
        add(item.dir);
        if (item.dir) {
            add(item.first);
            add(item.count);
            continue;
        }
        add(item.size);
        for (uint64_t pos = 0; pos < item.size;) {
            const auto n = uint32_t(std::min<uint64_t>(chunk.size(), item.size - pos));
            if (!content::read(i, pos, chunk.data(), n)) return {};
            add(file::sum(chunk, n));
            pos += n;
        }
    }
    return file::sum(identity, identity.size());
}

inline uint64_t state_id(const driver::Hashes& h, uint64_t pictures) {
    std::string data;
    for (auto n : {h.memory, h.threads, h.drawn, h.heard, pictures}) file::number(data, n, 8);
    return file::sum(data, data.size());
}

struct Start {
    std::string revision, build, platform;
    driver::Hashes hashes{};
    std::optional<std::array<unsigned,driver::PLAYERS>> windows;
    std::optional<std::array<bool,driver::PLAYERS>> manual;
    std::array<uint32_t,driver::PLAYERS> jump_buttons{os::PAD_X,os::PAD_X};
    std::optional<uint64_t> movement_sum{};
    bool all_aerials = false;
    bool aerial_window = false;
    bool calibrated = false;

    // Record the exact input consumed by this boot. Never reopen its path
    // during replay setup, which can occur after a long content scan.
    void movement(const std::string& loaded) {
        movement_sum.reset();
        if (!loaded.empty() && loaded.size() < 65536)
            movement_sum = file::sum(loaded,loaded.size());
    }
};

inline std::string settings(const Start& start, const os::Options& o, uint64_t content_id) {
    std::string bytes = "s4-title-replay-1";
    auto add = [&](uint64_t n) { file::number(bytes, n, 8); };
    for (const auto* s : {&start.build, &start.platform}) {
        add(s->size());
        bytes += *s;
    }
    add(content_id);
    add(state_id(start.hashes, 0));
    add(o.start_time);
    add(o.saves != nullptr);
    add(o.legacy_outfits != nullptr);
    add(o.legacy_auto_landing);
    add(o.legacy_jump_startup);
    // Existing tags 0 (stock), 1 (entry) and 2 (entry + run) keep their bytes.
    // A shared parameter file must not make two different rules compatible.
    if (!o.valid_landing() || bool(o.legacy_dash) != start.movement_sum.has_value()) return {};
    const unsigned movement = o.legacy_run ? 2u : unsigned(o.legacy_dash != nullptr);
    // Bit 8 distinguishes the calibrated guest height conversion. Without
    // it an older recording could accept the same file and launch differently.
    add(movement | (o.legacy_walk ? 4u : 0u) | (o.legacy_traction ? 8u : 0u) |
        (o.legacy_air_drift ? 16u : 0u) | (o.legacy_fall_speed ? 32u : 0u) |
        (o.legacy_gravity ? (64u | 256u) : 0u) | (o.legacy_jump_momentum ? 128u : 0u));
    if (start.movement_sum) add(*start.movement_sum);
    add(start.windows.has_value());
    if (start.windows) for (auto n : *start.windows) add(n);
    // Keep the absent and neutral-only tags stable. The expanded scope
    // must never play back as neutral-only, even for matching seat modes.
    if (start.all_aerials && !start.manual) return {};
    if (start.aerial_window && (!start.windows || start.manual)) return {};
    if (start.calibrated && !start.all_aerials && !start.aerial_window) return {};
    // 0/1 retain the original settings, 2/3 distinguish the per-seat
    // and window-only pilots. 4/5 use the build's private calibration.
    const unsigned scope = start.all_aerials ? 2u : start.aerial_window ? 3u : unsigned(start.manual.has_value());
    add(scope + (start.calibrated ? 2u : 0u));
    if (start.manual) for (bool on : *start.manual) add(on);
    // Keep the original settings bytes for the default X route. A different
    // selection is part of the rules even when the same pad bytes are replayed.
    if (start.jump_buttons[0] != os::PAD_X || start.jump_buttons[1] != os::PAD_X) {
        if (!start.windows) return {};
        for (auto button : start.jump_buttons) {
            if (button != os::PAD_X && button != os::PAD_Y) return {};
            add(button);
        }
    }
    return bytes;
}

class Run {
    std::optional<Destination> dest;
    Policy policy;
    presentation::Replays menu;
    presentation::Playback player;
    presentation::Recording game;
    uint64_t frames = 0;
    bool used = false, recovered = false;

public:
    const Policy& save_mode() const { return policy; }
    bool retried() const { return recovered; }
    // A replay retains the original script ID for comparing frame logs.
    // No script is required or read during playback.
    bool start(const Request& request, const os::Options& o, const Start& boot,
               uint64_t length, uint64_t& script_id, std::string& problem) {
        if (std::exchange(used, true) || !request.valid(o, request.record != nullptr, false, length) ||
            boot.revision.empty() || boot.revision.starts_with("unknown") ||
            boot.build.empty() || boot.build == "unknown" || boot.platform.empty()) {
            problem = "Legacy replay requires a known build and a complete offline game";
            return false;
        }
        auto content_id = mounted_data();
        if (!content_id || (game.settings = settings(boot, o, *content_id)).empty()) {
            problem = "cannot identify the mounted Legacy replay inputs";
            return false;
        }
        if (request.record) {
            file::number(game.settings, script_id, 8);
            auto dir = path(request.record);
            if (!policy.load(dir, request.mode)) {
                problem = "cannot read or persist the Legacy replay save mode";
                return false;
            }
            dest.emplace(dir, request.retry);
            if (!menu.open(*dest, boot.revision, policy.automatic)) return false;
        } else {
            const auto source = path(request.replay);
            const auto name = source.filename().u8string();
            modes::ReplayDirectory folder(source.parent_path());
            const auto bytes = folder.read(std::string(name.begin(), name.end()));
            const auto saved = bytes ? file::read(*bytes) : std::nullopt;
            if (!saved || saved->pads.size() != length ||
                saved->settings.size() != game.settings.size() + 8 ||
                !saved->settings.starts_with(game.settings) ||
                !player.start(*saved, boot.revision, saved->settings)) {
                problem = "Legacy replay is missing, damaged, or from different inputs, settings or build";
                return false;
            }
            script_id = 0;
            for (unsigned i = 0; i < 8; ++i)
                script_id |= uint64_t(uint8_t(saved->settings[game.settings.size() + i])) << (8 * i);
        }
        frames = length;
        game.pads.reserve(size_t(length));
        return true;
    }

    // Only the forward path consumes a new pad pair. A restore reuses the
    // already delivered pair and can never advance playback or duplicate it.
    std::optional<driver::Pads> next(uint64_t f, const driver::Script& script) {
        if (f >= frames || f != game.pads.size()) return {};
        if (dest) game.pads.push_back(script.at(f));
        else {
            const auto pair = player.next();
            if (!pair) return {};
            game.pads.push_back(*pair);
        }
        return game.pads.back();
    }
    const driver::Pads& at(uint64_t f) const { return game.pads.at(size_t(f)); }

    // The window captures at the same precision as Script::at and playback.
    // Quantize before stepping, so the simulation sees exactly the saved pads.
    // The poll callback is never invoked while playing back a recording.
    template<class Poll>
    std::optional<driver::Pads> next_live(uint64_t f, Poll poll) {
        if (f >= frames || f != game.pads.size()) return {};
        if (dest) {
            const auto raw = poll();
            driver::Pads pair{};
            for (int i = 0; i < driver::PLAYERS; ++i) {
                host::pad_wire::Bytes bytes;
                if (!host::pad_wire::pack(raw.player[i], bytes) ||
                    !host::pad_wire::unpack(bytes, pair.player[i])) return {};
            }
            game.pads.push_back(pair);
        } else {
            const auto pair = player.next();
            if (!pair) return {};
            game.pads.push_back(*pair);
        }
        return game.pads.back();
    }

    bool finish(const driver::Hashes& hashes, uint64_t pictures) {
        if (!frames || game.pads.size() != frames) return false;
        frames = 0;
        const auto id = state_id(hashes, pictures);
        if (!dest) return player.same_end(id);
        game.end = id;
        using presentation::Kept;
        auto result = menu.finished(std::move(game));
        // --legacy-record is an explicit save request in either policy. In
        // previous mode perform the same action as X on the replay screen.
        if (result == Kept::Memory) result = menu.save_previous();
        if (result == Kept::Failed && dest->redirect()) {
            recovered = true;
            result = menu.save_previous();
        }
        return result == Kept::Saved;
    }
};
} // namespace host::title_replay
