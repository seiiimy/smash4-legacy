// SPDX-License-Identifier: GPL-3.0-or-later
// Synchronous on the host thread, once per committed start or rematch.
// Keep the FileCatalog used to open the menus alive and unchanged during
// selection. Use the returned bytes locally, never reopen the file IDs.
#pragma once
#include "menu_bridge.h"
#include "../game/presentation/host_files.h"
#include <utility>

namespace host::menu {
template<class Launch>
struct CheckedLaunch {
    struct Ready {
        Launch launch;
        std::map<std::string, std::string> files;
    };
    std::optional<Ready> ready;
    int port = -1; // failed seat, or -1 for success or a non-seat-specific refusal
};

namespace detail {
template<class Launch>
CheckedLaunch<Launch> checked(presentation::Menus& menus, const driver::Pads& raw,
                              const presentation::FileCatalog& catalog, std::optional<Launch> launch) {
    if (!launch) return {};
    // A separately prepared ID binding must agree with this catalog. In
    // particular, it must not substitute a different model or results file.
    const auto installed = presentation::OutfitBinding(catalog.installed()).bind(menus);
    if (!installed.pair || *installed.pair != launch->outfits) {
        menus.cancel_launch(raw);
        return {{}, installed.port};
    }
    auto loaded = catalog.load(launch->outfits);
    if (loaded.port >= 0) {
        menus.cancel_launch(raw);
        return {{}, loaded.port};
    }
    CheckedLaunch<Launch> result;
    result.ready = typename CheckedLaunch<Launch>::Ready{std::move(*launch), std::move(loaded.files)};
    return result;
}
} // namespace detail

inline CheckedLaunch<PracticeLaunch> load_practice(
    presentation::Menus& menus, presentation::Go event, const driver::Pads& raw,
    const Bindings& ids, presentation::PracticeMode mode, const presentation::FileCatalog& catalog) {
    return detail::checked(menus, raw, catalog, launch_practice(menus, event, raw, ids, mode));
}

inline CheckedLaunch<VersusLaunch> load_versus(
    presentation::Menus& menus, presentation::Go event, const driver::Pads& raw,
    const Bindings& ids, const mu_net::SessionDescriptor& base, const presentation::FileCatalog& catalog) {
    return detail::checked(menus, raw, catalog, launch_versus(menus, event, raw, ids, base));
}
} // namespace host::menu
