// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "practice.h"
#include "screens.h"

namespace presentation {
// Draw only while the offline practice controls are open. The host owns
// the switch between this menu and the live training view.
inline std::vector<Sprite> practice_screen(const Practice& practice, const std::string& feedback = {}) {
    if (!practice.opened()) return {};
    static constexpr const char* labels[] = {
        "P1 damage", "P2 damage", "P1 endless shield", "P2 endless shield",
        "CPU tech", "Camera lock", "Status", "Inputs", "Hitboxes",
        "Collision", "Ledges", "Camera", "Trails", "Frame rate"};
    static_assert(std::size(labels) == std::size(practice_controls));
    screens::Page page;
    page.base("Practice", "Up / Down   Move     Left / Right   Change     L / R   10%     B   Back");
    page.text(practice.frozen() ? "Paused" : "Running", 950, 58, 280, 42);
    if (!feedback.empty()) page.text(feedback, 650, 58, 265, 42);
    const std::string focus = practice.view();
    for (int i = 0; i < int(std::size(labels)); ++i) {
        const float x = i < 7 ? 112 : 744;
        const float y = 205 + 70 * (i % 7);
        if (i % 7 == 0) {
            page.layer(i ? "options/panel-p2" : "options/panel-p1", x, 130, 600, 590);
            page.text(i ? "Display" : "Training", x + 20, 146, 560, 36);
        }
        const auto& control = practice_controls[i];
        const int value = practice.value(control.id);
        const bool lit = focus == control.id;
        std::string text = value ? "On" : "Off";
        if (i < 2) text = std::to_string(value) + "%";
        if (i == 4) {
            switch (gameplay::Tech(value)) {
            case gameplay::Tech::Miss: text = "Miss"; break;
            case gameplay::Tech::InPlace: text = "In place"; break;
            case gameplay::Tech::Left: text = "Left"; break;
            case gameplay::Tech::Right: text = "Right"; break;
            case gameplay::Tech::Random: text = "Random"; break;
            }
        }
        if (lit) page.layer("options/row-lit", x + 10, y - 6, 580, 56);
        page.text((lit ? "> " : "") + std::string(labels[i]), x + 20, y, 340, 44);
        page.text(text, x + 370, y, 210, 44);
    }
    return std::move(page.out);
}
} // namespace presentation
