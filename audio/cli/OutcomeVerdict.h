/*
 * This file is part of rawform.
 * Copyright (C) 2026 Etienne Fleurant
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

// OutcomeVerdict.h
//
// The words the CLI's Output line puts in parentheses for the engine's device
// outcome. Pure string building with no sink and no device, so the CLI and its
// test share one definition.

#pragma once

#include "rawform/audio/Types.h"

#include <cstdint>
#include <string>

namespace rawform::cli {

// The Output line's verdict: every alteration the engine reports, each with the
// figure that explains it, so a terminal reader gets the whole claim rather
// than the player bar's single phrase. Semicolons join the parts because the
// depth part holds a comma. The depth figure follows the player bar: the
// device's depth when it is the narrower one, otherwise the 24 bits the
// float32 pipeline preserves.
[[nodiscard]] inline std::string outcomeVerdict(rawform::audio::OutputAlterations mask,
                                                std::uint32_t sourceRateHz,
                                                std::uint16_t sourceBits,
                                                std::uint16_t deviceBits) {
    using rawform::audio::hasAlteration;
    using rawform::audio::OutputAlteration;
    if (mask == 0) {
        return "bit-perfect";
    }
    std::string out;
    const auto add = [&out](const std::string& part) {
        if (!out.empty()) {
            out += "; ";
        }
        out += part;
    };
    if (hasAlteration(mask, OutputAlteration::Resampled)) {
        add("resampled from " + std::to_string(sourceRateHz) + " Hz");
    }
    if (hasAlteration(mask, OutputAlteration::SystemGain)) {
        add("system volume or mute");
    }
    if (hasAlteration(mask, OutputAlteration::ReducedDepth)) {
        const bool deviceShallower = deviceBits > 0 && deviceBits < sourceBits;
        const unsigned shown = deviceShallower ? deviceBits : 24u;
        add(std::to_string(sourceBits) + "-bit source, " + std::to_string(shown) +
            "-bit output");
    }
    return out;
}

}  // namespace rawform::cli
