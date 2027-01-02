// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "fighter_kinetics.h"
#include "../runtime/driver/motion_reader.h"

namespace host {
// Post-step observations can check a launch, never supply self motion to
// the pre-acceleration resolver. Leave the action frame invalid (-1).
inline std::optional<KineticSample> boundary_motion(const driver::motion::Body& body) {
    if (body.a.entry>=driver::PLAYERS || body.a.kind>=58 || body.mask>UINT8_MAX ||
        (body.gate && body.mask)) return {};
    KineticSample sample{};
    sample.owner={{body.a.entry,body.a.kind},body.a.handle};
    sample.suppressed=body.gate!=0;
    sample.enabled=uint8_t(body.mask);
    for (unsigned i=0; i<sample.component.size(); ++i) {
        if (!(sample.enabled & (1u<<i))) continue;
        sample.component[i]={std::bit_cast<float>(body.slots[2*i]),
                             std::bit_cast<float>(body.slots[2*i+1])};
    }
    return sample;
}
} // namespace host
