// SPDX-License-Identifier: GPL-3.0-or-later
// Saving, listing and playing back games. See docs/presentation/REPLAYS.md.
#pragma once
#include "menu.h"
#include "../../host/driver_pad.h"
#include <algorithm>
#include <optional>
#include <utility>

namespace presentation {
// A game is its settings and what both players held. The settings are the host's own bytes for everything
// that has to be equal at the start, such as mu_net::serialize of the session descriptor.
struct Recording {
    std::string build, settings;
    std::vector<driver::Pads> pads;
    uint64_t end = 0;                              // a hash of the game after the last frame
};

namespace replay_file {
constexpr char magic[] = "s4-replay-1\n";
constexpr uint32_t most_frames = 60 * 60 * 60, most_text = 1 << 16;    // an hour

inline void number(std::string& out, uint64_t v, int bytes) { for (int i = 0; i < bytes; ++i) out += char(v >> (8 * i)); }
inline uint64_t sum(const std::string& data, size_t size) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < size; ++i) h = (h ^ uint8_t(data[i])) * 1099511628211ull;
    return h;
}
// Empty if it cannot be written, such as with a pad that no controller could give.
inline std::string write(const Recording& r) {
    if (r.pads.empty() || r.pads.size() > most_frames || r.build.size() > most_text || r.settings.size() > most_text) return {};
    std::string out = magic;
    for (const auto* text : {&r.build, &r.settings}) {
        number(out, text->size(), 4);
        out += *text;
    }
    number(out, r.pads.size(), 4);
    for (const auto& frame : r.pads) for (const auto& pad : frame.player) {
        host::pad_wire::Bytes bytes;
        if (!host::pad_wire::pack(pad, bytes)) return {};
        out.append(bytes.begin(), bytes.end());
    }
    number(out, r.end, 8);
    number(out, sum(out, out.size()), 8);
    return out;
}
inline std::optional<Recording> read(const std::string& data) {
    size_t at = std::size(magic) - 1;
    if (data.size() < at + 8 || data.compare(0, at, magic) != 0) return {};
    const size_t end = data.size() - 8;            // the sum is the last thing in it
    bool good = true;
    const auto take = [&](int bytes) {
        uint64_t v = 0;
        if (end - at < size_t(bytes)) return good = false, v;
        for (int i = 0; i < bytes; ++i) v |= uint64_t(uint8_t(data[at++])) << (8 * i);
        return v;
    };
    Recording r;
    for (auto* text : {&r.build, &r.settings}) {
        const auto size = take(4);
        if (!good || size > most_text || size > end - at) return {};
        *text = data.substr(at, size);
        at += size;
    }
    const auto frames = take(4);
    if (!good || !frames || frames > most_frames || end - at != frames * driver::PLAYERS * host::pad_wire::size + 8) return {};
    r.pads.resize(frames);
    for (auto& frame : r.pads) for (auto& pad : frame.player) {
        host::pad_wire::Bytes bytes;
        for (auto& b : bytes) b = uint8_t(data[at++]);
        if (!host::pad_wire::unpack(bytes, pad)) return {};
    }
    r.end = take(8);
    for (int i = 0; i < 8; ++i) if (uint8_t(data[end + i]) != uint8_t(sum(data, end) >> (8 * i))) return {};
    return r;
}
} // namespace replay_file

// The host's folder. Vanilla never calls it.
struct ReplayStore {
    virtual ~ReplayStore() = default;
    virtual std::vector<std::string> names() = 0;
    virtual std::optional<std::string> read(const std::string& name) = 0;
    // Create atomically. Never replace an existing file, even if another writer raced names().
    virtual bool write(const std::string& name, const std::string& data) = 0;
};
enum class Kept { Nothing, Memory, Saved, Failed };
enum class Playable { Ready, Missing, Corrupt, OtherBuild };
struct ReplayEntry {
    std::string id;                                // the file's name
    Playable state = Playable::Missing;
    uint32_t frames = 0;
};

class Replays {
    ReplayStore* store = nullptr;                  // null unless a Legacy session is open
    std::string build, previous, previous_name;    // the last game, and its file once it has one
    bool automatic = false, retry_auto = false;
    std::vector<std::string> waiting;              // earlier autosaves that the disk did not take, oldest first
    std::vector<ReplayEntry> entries;
    int row = 0;
    std::optional<Recording> picked;

    static constexpr char prefix[] = "replay-";
    static constexpr size_t most_waiting = 64 << 20;    // bytes. Some hundred games. Then the oldest go
    // The number after the highest one, so an earlier game is never replaced.
    std::string next_name() const {
        constexpr size_t max_digits = 18;
        uint64_t last = 0;
        for (const auto& name : store->names()) {
            const std::string digits = name.starts_with(prefix) ? name.substr(std::size(prefix) - 1) : "";
            if (digits.empty() || digits.size() > max_digits || digits.find_first_not_of("0123456789") != std::string::npos) continue;
            last = std::max(last, uint64_t(std::stoull(digits)));
        }
        const auto number = std::to_string(last + 1);
        if (number.size() > max_digits) return {};
        return prefix + std::string(number.size() < 6 ? 6 - number.size() : 0, '0') + number;
    }
    std::optional<Recording> look(ReplayEntry& entry) const {
        const auto data = store->read(entry.id);
        entry.frames = 0;
        entry.state = Playable::Missing;
        if (!data) return {};
        auto r = replay_file::read(*data);
        entry.state = !r ? Playable::Corrupt : r->build != build ? Playable::OtherBuild : Playable::Ready;
        if (r) entry.frames = uint32_t(r->pads.size());
        return entry.state == Playable::Ready ? std::move(r) : std::nullopt;
    }

public:
    // With the exact build, as in the frame log. Another build can play the same pads to another end.
    bool open(ReplayStore& source, const std::string& revision, bool autosave, Profile profile = Profile::Legacy) {
        if ((profile != Profile::Legacy && profile != Profile::Vanilla) || revision.empty()) return false;
        *this = {};
        if (profile == Profile::Vanilla) return true;
        store = &source;
        build = revision;
        automatic = autosave;
        return true;
    }
    void autosave(bool on) { if (store) automatic = on; }
    // Only a failed *write* has retryable bytes. Manual mode still keeps
    // just the previous game and never forces a save when launching.
    bool pending_autosave() const { return automatic && retry_auto; }
    // How many autosaves the disk has not taken. They are only in memory, so a player should know.
    int unsaved() const { return int(waiting.size()) + retry_auto; }
    // When a game ends. The build is filled in here. Without autosave it is kept until the next game ends. An autosave that
    // failed is not replaced by the next game: it waits, and every later save takes it along, in the order of the games.
    Kept finished(Recording game) {
        if (!store) return Kept::Nothing;
        game.build = build;
        auto data = replay_file::write(game);
        if (data.empty()) return Kept::Failed;     // the game before it can still be saved
        // The current option controls future games and the rotation gate.
        // A failed automatic write still owns its bytes after a switch to manual.
        if (retry_auto) {
            waiting.push_back(std::move(previous));
            size_t size = 0;
            for (const auto& w : waiting) size += w.size();
            for (; size > most_waiting; waiting.erase(waiting.begin())) size -= waiting.front().size();
        }
        previous = std::move(data);
        previous_name.clear();
        retry_auto = automatic;
        return automatic ? save_previous() : Kept::Memory;
    }
    // Any number of times: one game is one file. After a failure it can be tried again.
    Kept save_previous() {
        if (!store || previous.empty()) return Kept::Nothing;
        for (; !waiting.empty(); waiting.erase(waiting.begin())) {
            const auto name = next_name();
            if (name.empty() || !store->write(name, waiting.front())) return Kept::Failed;
        }
        if (!previous_name.empty()) return Kept::Saved;
        const auto name = next_name();
        if (name.empty() || !store->write(name, previous)) return Kept::Failed;
        previous_name = name;
        retry_auto = false;
        return Kept::Saved;
    }

    // Reads the folder again, newest first. A file that cannot be played stays in the list and says why.
    void refresh() {
        entries.clear();
        row = 0;
        if (!store) return;
        auto names = store->names();
        std::sort(names.rbegin(), names.rend());
        for (auto& name : names) {
            entries.push_back({std::move(name)});
            look(entries.back());
        }
    }
    const std::vector<ReplayEntry>& list() const { return entries; }
    int focus() const { return row; }
    // Up and down, A to play, X to save the previous game, B to leave. Confirm only comes for one that can be played.
    Event tick(const MenuInput& input) {
        if (!store) return Event::None;
        uint32_t pressed = 0;
        for (int i = 0; i < PORTS; ++i) if (input.plugged[i]) pressed |= input.pressed[i];
        const int count = int(entries.size());
        switch (pressed) {
        case MENU_UP:
        case MENU_DOWN:
            if (count < 2) return Event::None;
            row = (row + (pressed == MENU_UP ? count - 1 : 1)) % count;
            return Event::Preview;
        case MENU_CONFIRM: {
            if (!count) return Event::None;
            const auto before = entries[row].state;
            auto r = look(entries[row]);           // it can have changed since it was listed
            if (r) picked = std::move(r);
            return entries[row].state == Playable::Ready ? Event::Confirm : entries[row].state == before ? Event::None : Event::Preview;
        }
        case MENU_NEXT: {
            if (!previous_name.empty()) return Event::None;
            const auto before = waiting.size();
            if (save_previous() != Kept::Saved && waiting.size() == before) return Event::None;
            refresh();                             // also if only some of them went through
            return Event::Preview;
        }
        case MENU_CANCEL: return Event::Back;
        }
        return Event::None;
    }
    // After Confirm. Start the game with its settings, then hand both to Playback.
    const std::optional<Recording>& pick() const { return picked; }
};

// Plays a recording into the driver. It refuses a game that was started in any other way.
class Playback {
    std::optional<Recording> game;
    size_t at = 0;
public:
    bool start(const Recording& recording, const std::string& build, const std::string& settings) {
        game.reset();
        at = 0;
        if (recording.pads.empty() || recording.build != build || recording.settings != settings) return false;
        game = recording;
        return true;
    }
    bool done() const { return !game || at == game->pads.size(); }
    // The live controllers play no part. Empty once it is over.
    std::optional<driver::Pads> next() {
        if (done()) return {};
        return game->pads[at++];
    }
    // After the last frame: whether the game got to the same end.
    bool same_end(uint64_t hash) const { return game && done() && hash == game->end; }
};
} // namespace presentation
