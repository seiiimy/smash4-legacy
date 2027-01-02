// SPDX-License-Identifier: GPL-3.0-or-later
// Every other menu screen as a list of sprites, from one snapshot. See docs/presentation/SCREENS.md.
#pragma once
#include "fighter_screen.h"
#include "preview.h"

namespace presentation {
// What does not change while the menus are open. Layers here have their group in front, such as "main-menu/frame".
struct ScreenInfo {
    std::vector<StagePick> stages;                          // stage_screen().offered(), in the order of the grid
    std::function<std::string(const std::string&)> fighter = [](const std::string& id) { return id; };     // names to show
    std::function<std::string(const std::string&)> stage = [](const std::string& id) { return id; };
};

inline const char* option_label(const std::string& id) {
    static constexpr std::pair<const char*, const char*> labels[] = {
        {"a", "A"}, {"b", "B"}, {"x", "X"}, {"y", "Y"}, {"l", "L"}, {"r", "R"}, {"zl", "ZL"}, {"zr", "ZR / GC Z"},
        {"manual_landing", "L-cancel"}, {"buffer", "Input buffer"}, {"rumble", "Rumble"},
        {"jump_grab", "Jump-cancel grab"}, {"jump_up_smash", "Jump-cancel up smash"}, {"glide_toss", "Glide toss"},
        {"teeter_cancel", "Teeter cancel"}, {"taunt_cancel", "Taunt cancel"}};
    for (const auto& [key, text] : labels) if (id == key) return text;
    return "";
}
inline std::string option_text(int row, int value) {
    const auto& o = options[row];
    if (o.page == Page::Controls) return std::string("acts as ") + option_label(options[value].id);
    if (row == LANDING) return value ? "Manual" : "Automatic";
    if (row == BUFFER) return value == 0 ? "None" : value == 1 ? "1 frame" : std::to_string(value) + " frames";
    return value ? "On" : "Off";
}
inline std::string play_time(uint32_t frames) {
    const auto seconds = frames / 60 % 60;
    return std::to_string(frames / 3600) + (seconds < 10 ? ":0" : ":") + std::to_string(seconds);
}

// Whose edits wait for the disk. Seats and not tags, so a picture of it names nobody.
inline std::string unsaved_text(const Unsaved& u) {
    std::string out;
    const auto add = [&](bool on, const std::string& who) { if (on) out += (out.empty() ? "Not saved: " : ", ") + who; };
    for (int i = 0; i < PORTS; ++i) add(u.players[size_t(i)], "P" + std::to_string(i + 1));
    add(u.rules, "rules");
    add(u.elsewhere, "another tag");
    return out;
}

namespace screens {
struct Page {
    std::vector<Sprite> out;
    void layer(const std::string& id, float x, float y, float w, float h, int port = -1) { out.push_back({Sprite::Layer, id, x, y, w, h, port}); }
    void text(const std::string& words, float x, float y, float w, float h, int port = -1) { out.push_back({Sprite::Text, words, x, y, w, h, port}); }
    void base(const std::string& title, const std::string& hints) {
        layer("main-menu/background", 0, 0, 1456, 819);
        layer("main-menu/frame", 0, 0, 1456, 819);
        text(title, 330, 58, 480, 42);
        text(hints, 330, 746, 790, 28);
    }
};
// The first of `shown` rows, so that the one under the cursor is always among them.
inline int first_row(int cursor, int count, int shown) { return std::clamp(cursor - shown / 2, 0, std::max(0, count - shown)); }

inline void title(Page& p) {
    p.layer("main-menu/background", 0, 0, 1456, 819);
    p.layer("character-select/logo-energy-back", 260, 170, 936, 411);
    p.layer("character-select/logo", 370, 240, 716, 288);
    p.text("Press A or Start", 478, 620, 500, 46);
}
inline void main_menu(Page& p, MainEntry lit, bool practice_available) {
    struct Button { MainEntry entry; const char *layer, *name, *about; Cell at; };
    static constexpr Button buttons[] = {
        {MainEntry::Versus, "main-menu/smash-button-plain", "", "Two players in the same room.", {124, 138.2f, 824.7f, 497.7f}},
        {MainEntry::Practice, "main-menu/practice-button", "Practice", "Train alone or together, one frame at a time if you like.", {1000, 150, 330, 110}},
        {MainEntry::Options, "main-menu/options-button", "Options", "Buttons, L-cancel, buffer, rumble and rules.", {1000, 290, 330, 110}},
        {MainEntry::Replays, "main-menu/replays-button", "Replays", "Watch your saved games.", {1000, 430, 330, 110}}};
    p.base("Select mode", "");
    p.out.pop_back();                                       // the hint line says what the lit entry is instead
    p.layer("main-menu/logo-small", 1181.9f, 622.2f, 265, 106.9f);
    for (const auto& b : buttons) {
        if (b.entry == MainEntry::Practice && !practice_available) continue;
        const auto& c = b.at;
        p.layer(b.layer, c.x, c.y, c.w, c.h);
        if (*b.name) p.text(b.name, c.x + 30, c.y + 30, c.w - 60, 50);
        if (b.entry != lit) continue;
        // A mark beside it and words below, so nobody has to tell colors apart to see where they are.
        p.layer("main-menu/cursor", c.x - 34, c.y + c.h / 2 - 20, 40, 40);
        p.text(std::string(*b.name ? b.name : "Smash") + ": " + b.about, 330, 746, 790, 28);
    }
}
inline void option_page(Page& p, const Preview& v) {
    p.base("Options", v.tag_shortcuts ?
        "Left/right: edit   X: reset   Y: reset page   L/R: page   Start: tag   B: save" :
        "Left, right: change   X: reset   Y: reset page   L, R: page   B: save");
    p.text("Hold Z or ZR and press A to discard page edits", 330, 779, 790, 26);
    static constexpr const char* names[] = {"Controls", "Assist", "Rules for both"};
    for (int i = 0; i < PORTS; ++i) {
        const float x = i ? 744 : 112;
        const auto& at = v.options[i];
        p.layer(i ? "options/panel-p2" : "options/panel-p1", x, 130, 600, 590, i);
        const auto& who = v.players[i];
        p.text(who.tag.empty() ? "Player " + std::to_string(i + 1) + ", not saved" : who.tag, x + 20, 142, 270, 34, i);
        if (who.state == PlayerPanel::Absent) {
            p.text("No controller", x + 100, 380, 400, 40, i);
            continue;
        }
        p.text(std::string(names[int(at.page)]) + "  " + std::to_string(int(at.page) + 1) + " / 3", x + 310, 142, 270, 34, i);
        float y = 192;
        for (int o = 0; o < OPTIONS; ++o) if (options[o].page == at.page) {
            const bool lit = at.id == options[o].id;
            if (lit) p.layer("options/row-lit", x + 10, y - 6, 580, 56, i);
            p.text((lit ? "> " : "") + std::string(option_label(options[o].id)), x + 24, y, 270, 44, i);
            p.text(option_text(o, v.values[size_t(i)][size_t(o)]) + (v.values[size_t(i)][size_t(o)] == options[o].standard ? "" : " *"), x + 306, y, 270, 44, i);
            y += 64;
        }
    }
}
inline void replay_list(Page& p, const Preview& v) {
    p.base("Replays", v.replays.empty() ? "X saves the last game   B goes back" : "A plays   X saves the last game   B goes back");
    const int count = int(v.replays.size());
    if (!count) return p.text("No replays yet", 428, 380, 600, 48);
    constexpr int shown = 8;
    const int first = first_row(v.replay, count, shown);
    p.layer("replays/panel", 200, 130, 1056, 590);
    p.text(std::to_string(v.replay + 1) + " / " + std::to_string(count), 1080, 138, 160, 28);
    for (int i = first; i < std::min(count, first + shown); ++i) {
        const auto& r = v.replays[size_t(i)];
        const float y = 178 + float(i - first) * 66;
        if (i == v.replay) p.layer("replays/row-lit", 212, y - 6, 1032, 58);
        p.text((i == v.replay ? "> " : "") + r.id, 230, y, 520, 46);
        p.text(r.state == Playable::Ready ? play_time(r.frames) : r.state == Playable::Corrupt ? "Damaged" :
               r.state == Playable::OtherBuild ? "From another version" : "Missing", 780, y, 440, 46);
    }
}
inline void stage_select(Page& p, const Preview& v, const ScreenInfo& info) {
    p.layer("stage-select/background", 0, 0, 1456, 819);
    p.layer("stage-select/top-frame-and-back", 0, 0, 1456, 198.5f);
    p.text("Stage select", 1112, 30, 300, 48);              // the layer with this title also has a number of stages in it
    p.layer("stage-select/logo", 5.7f, 185.4f, 364, 147.9f);
    for (int i = 0; i < PORTS; ++i) {
        const float x = i ? 221.2f : 9.7f;
        const auto& who = v.players[i];
        p.layer(i ? "stage-select/vs-card-p2-empty" : "stage-select/vs-card-p1-empty", x, 328.2f, 166.6f, 87, i);
        if (who.state != PlayerPanel::Absent) p.out.push_back({Sprite::Stock, who.outfit.stock, x + 54, 338, 62, 62, i});
    }
    p.layer("stage-select/vs-text", 171.2f, 341.2f, 60.3f, 52.3f);

    const auto& at = v.stage;
    const bool any = at.state == StagePanel::AnyStage;
    if (any) p.layer("stage-select/preview-frame-random", 354.3f, 62.6f, 747.3f, 373.1f);
    else {
        p.layer("stage-select/preview-frame-empty-name", 354.3f, 62.6f, 747.3f, 373.1f);
        p.out.push_back({Sprite::Picture, at.pick.preview, 392, 100, 672, 232, -1});
        p.text(info.stage(at.pick.stage), 480, 340, 496, 46);
        p.text(at.state == StagePanel::AnyLook ? "Look: random" : at.pick.variant == "legal" ? "Look: original" : "Look: " + at.pick.variant,
               1112, 200, 290, 34);
    }
    constexpr int columns = 10, shown = 40;
    const int count = int(info.stages.size());
    // A hidden stage chosen by ID has a preview but no grid cell to highlight.
    int cursor = any ? count : -1;
    for (int i = 0; i < count; ++i) if (info.stages[size_t(i)].stage == at.pick.stage) cursor = i;
    const int page = std::clamp(cursor, 0, std::max(0, count - 1)) / shown;
    p.layer("stage-select/grid-plate", 155.8f, 406.1f, 1142, 319.1f);
    for (int i = page * shown; i < std::min(count, (page + 1) * shown); ++i) {
        const float x = 170 + float(i % shown % columns) * 112, y = 419 + float(i % shown / columns) * 75;
        if (i == cursor) p.layer("stage-select/thumb-lit", x - 8, y - 8, 122, 84);      // behind its picture
        p.out.push_back({Sprite::Picture, info.stages[size_t(i)].preview, x, y, 106, 68, -1});
        p.layer("stage-select/thumb-frame", x - 3.9f, y - 3.8f, 113.8f, 75.6f);
    }
    p.layer("stage-select/bottom-bar", 0, 724.6f, 1456, 94.4f);
    // The random entry comes after the last stage. The one layer for it is the lit one.
    if (any) p.layer("stage-select/tab-random-selected", 124, 713.8f, 460.1f, 83.6f);
    else p.text("Random", 230, 736, 240, 40);
    if (count > shown) p.text("Page " + std::to_string(page + 1) + " / " + std::to_string((count - 1) / shown + 1), 1040, 736, 230, 40);
    p.layer("stage-select/button-hints", 566.5f, 792.8f, 313.9f, 26.2f);
}
inline void results(Page& p, const Preview& v, const ScreenInfo& info) {
    const auto result = v.outcome.value_or(Outcome::NoContest);
    const int winner = result == Outcome::PlayerOne ? 0 : result == Outcome::PlayerTwo ? 1 : -1;
    bool everyone = true;
    for (const auto& who : v.players) everyone &= who.state != PlayerPanel::Absent;
    p.base("Results", everyone ? "A goes on   B goes back to the fighters" : "A controller is missing   B goes back to the fighters");
    if (!v.match) return;
    const auto name = [&](int i) { return v.match->players[size_t(i)].tag.empty() ? "Player " + std::to_string(i + 1) : v.match->players[size_t(i)].tag; };
    p.text(winner >= 0 ? name(winner) + " wins" : result == Outcome::Tie ? "Tie" : "No contest", 428, 126, 600, 70);
    for (int i = 0; i < PORTS; ++i) {
        const float x = i ? 818 : 178;
        const auto& who = v.match->players[size_t(i)];
        p.layer(i ? "results/panel-p2" : "results/panel-p1", x, 210, 460, 480, i);
        p.out.push_back({Sprite::Portrait, who.outfit.portrait, x + 40, 224, 380, 300, i});
        p.out.push_back({Sprite::Stock, who.outfit.stock, x + 20, 540, 64, 64, i});
        p.text(info.fighter(who.fighter), x + 96, 540, 340, 40, i);
        p.text(name(i), x + 96, 584, 340, 32, i);
        if (i == winner) p.text("Winner", x + 20, 640, 200, 38, i);
        if (v.score) p.text("Wins: " + std::to_string(v.score->wins[size_t(i)]), x + 240, 640, 200, 38, i);
    }
    if (v.score && v.score->ties) p.text("Ties: " + std::to_string(v.score->ties), 648, 640, 160, 34);
    p.text(info.stage(v.match->stage.stage), 648, 420, 160, 34);
}
} // namespace screens

// On fighter select, below the logo: what is missing before Start does something, and from whom. Draw it after fighter_screen.
inline Sprite fighter_status(const Preview& v) {
    Sprite s{Sprite::Text, "", 428, 716, 600, 38, -1};
    if (v.place != Place::Fighters) return s;
    std::vector<int> absent, choosing;
    for (int i = 0; i < PORTS; ++i) {
        if (v.players[i].state == PlayerPanel::Absent) absent.push_back(i);
        if (v.players[i].state == PlayerPanel::Choosing) choosing.push_back(i);
    }
    const auto player = [](int i) { return "Player " + std::to_string(i + 1); };
    if (v.can_retry_rematch) {
        if (v.refused_seat >= 0) s.id = "P" + std::to_string(v.refused_seat + 1) + " outfit. ";
        s.id += "A retry   Start new set";
    } else if (v.can_continue && v.refused_seat >= 0)
        s.id = "P" + std::to_string(v.refused_seat + 1) + " outfit failed. Start to retry";
    else if (v.can_continue) s.id = "Press Start to choose a stage";
    else if (v.can_retry_stages) s.id = "No stages. Press Start to retry";
    else if (absent.size() == PORTS) s.id = v.practice ? "Connect a controller" : "Connect two controllers";
    else if (!absent.empty() && !v.practice) s.id = player(absent[0]) + ": connect a controller";
    else if (choosing.size() == PORTS) s.id = "Both players: press A when ready";
    else if (!choosing.empty()) s.id = player(choosing[0]) + ": press A when ready";
    return s;
}

// Empty for what is not drawn from here: a closed session, fighter select, which has fighter_screen, and a game.
inline std::vector<Sprite> other_screen(const Preview& v, const ScreenInfo& info) {
    screens::Page p;
    switch (v.place) {
    case Place::Title: screens::title(p); break;
    case Place::Main: screens::main_menu(p, v.entry.value_or(MainEntry::Versus), v.practice_available); break;
    case Place::Options: screens::option_page(p, v); break;
    case Place::Replays: screens::replay_list(p, v); break;
    case Place::Stages: screens::stage_select(p, v, info); break;
    case Place::Results: screens::results(p, v, info); break;
    default: break;
    }
    if (v.replay_retry && (v.place == Place::Stages || v.place == Place::Results))
        p.text("Replay not saved. A retries before play.", v.place == Place::Stages ? 340 : 820, 60, 600, 34);
    else if (v.unsaved_replays && (v.place == Place::Results || v.place == Place::Main || v.place == Place::Replays)) {
        const auto count = std::to_string(v.unsaved_replays) + (v.unsaved_replays == 1 ? " replay" : " replays") + " not saved. ";
        if (v.place == Place::Main) p.text(count + "Press X in Replays.", 330, 102, 480, 28);       // the corner is the options'
        else p.text(count + (v.place == Place::Replays ? "Press X to retry." : "X in Replays retries."), 820, 60, 600, 34);
    }
    if (v.options_save_failed && (v.place == Place::Main || v.place == Place::Options)) {
        p.text(v.place == Place::Main ? "Options not saved. Reopen Options to retry." :
                                        "Options not saved. Press B to retry.", 820, 60, 600, 34);
        p.text(unsaved_text(v.unsaved), 820, 96, 600, 28);
    }
    return std::move(p.out);
}
} // namespace presentation
