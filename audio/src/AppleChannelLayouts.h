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

// AppleChannelLayouts.h
//
// CoreAudio's channel layout vocabulary as a CAF or AIFF channel layout chunk
// carries it, read without the CoreAudio headers: the chunk is the same on every
// platform, so its reading is portable code. A label names one speaker. Labels 1
// to 18 are the WAVEFORMATEXTENSIBLE speakers in bit order; a few more are
// Apple's own names for speakers the position table already has.
//
// One pair reads by the whole layout. Apple's 7.1 layouts call their side pair
// LeftSurround and RightSurround and their rear pair RearSurroundLeft and
// RearSurroundRight, while a 5.1 calls its only surround pair LeftSurround and
// RightSurround too, the pair WAVE puts at the back. So LeftSurround and
// RightSurround are the side pair in a layout that also names a rear surround,
// and the back pair otherwise; read one label at a time, a 7.1 would put its
// side pair on the rear speakers and its rear pair nowhere.
//
// The values are CoreAudioBaseTypes.h's (AudioChannelLabel). Private to the
// audio library, like ChannelPositions.h.

#pragma once

#include "ChannelPositions.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace rawform::audio {

/// CoreAudio's labels for the speakers the position table has, by their
/// CoreAudioBaseTypes.h names.
inline constexpr std::uint32_t kAppleLabelLeft                 = 1;
inline constexpr std::uint32_t kAppleLabelRight                = 2;
inline constexpr std::uint32_t kAppleLabelCenter               = 3;
inline constexpr std::uint32_t kAppleLabelLFEScreen            = 4;
inline constexpr std::uint32_t kAppleLabelLeftSurround         = 5;
inline constexpr std::uint32_t kAppleLabelRightSurround        = 6;
inline constexpr std::uint32_t kAppleLabelLeftCenter           = 7;
inline constexpr std::uint32_t kAppleLabelRightCenter          = 8;
inline constexpr std::uint32_t kAppleLabelCenterSurround       = 9;
inline constexpr std::uint32_t kAppleLabelLeftSurroundDirect   = 10;
inline constexpr std::uint32_t kAppleLabelRightSurroundDirect  = 11;
inline constexpr std::uint32_t kAppleLabelTopCenterSurround    = 12;
inline constexpr std::uint32_t kAppleLabelVerticalHeightLeft   = 13;
inline constexpr std::uint32_t kAppleLabelVerticalHeightCenter = 14;
inline constexpr std::uint32_t kAppleLabelVerticalHeightRight  = 15;
inline constexpr std::uint32_t kAppleLabelTopBackLeft          = 16;
inline constexpr std::uint32_t kAppleLabelTopBackCenter        = 17;
inline constexpr std::uint32_t kAppleLabelTopBackRight         = 18;
inline constexpr std::uint32_t kAppleLabelRearSurroundLeft     = 33;
inline constexpr std::uint32_t kAppleLabelRearSurroundRight    = 34;
inline constexpr std::uint32_t kAppleLabelMono                 = 42;
inline constexpr std::uint32_t kAppleLabelLeftTopRear          = 52;
inline constexpr std::uint32_t kAppleLabelCenterTopRear        = 53;
inline constexpr std::uint32_t kAppleLabelRightTopRear         = 54;
inline constexpr std::uint32_t kAppleLabelLeftSideSurround     = 55;
inline constexpr std::uint32_t kAppleLabelRightSideSurround    = 56;

/// The position one label names, read alone, so LeftSurround and RightSurround
/// are the back pair. The Atmos top rear labels are the top back pair, the
/// only top rear speakers a mask can name. nullopt for a label that names none
/// of the table's positions: a wide, top middle, top surround or bottom
/// speaker, a second LFE, a matrix-encoded or headphone channel, an ambisonic
/// component, Unknown, Unused.
[[nodiscard]] constexpr std::optional<ChannelPosition>
appleLabelPosition(std::uint32_t label) noexcept {
    using P = ChannelPosition;
    switch (label) {
        case kAppleLabelLeft:                 return P::FrontLeft;
        case kAppleLabelRight:                return P::FrontRight;
        case kAppleLabelCenter:               return P::FrontCenter;
        case kAppleLabelLFEScreen:            return P::Lfe;
        case kAppleLabelLeftSurround:
        case kAppleLabelRearSurroundLeft:     return P::BackLeft;
        case kAppleLabelRightSurround:
        case kAppleLabelRearSurroundRight:    return P::BackRight;
        case kAppleLabelLeftCenter:           return P::FrontLeftOfCenter;
        case kAppleLabelRightCenter:          return P::FrontRightOfCenter;
        case kAppleLabelCenterSurround:       return P::BackCenter;
        case kAppleLabelLeftSurroundDirect:
        case kAppleLabelLeftSideSurround:     return P::SideLeft;
        case kAppleLabelRightSurroundDirect:
        case kAppleLabelRightSideSurround:    return P::SideRight;
        case kAppleLabelTopCenterSurround:    return P::TopCenter;
        case kAppleLabelVerticalHeightLeft:   return P::TopFrontLeft;
        case kAppleLabelVerticalHeightCenter: return P::TopFrontCenter;
        case kAppleLabelVerticalHeightRight:  return P::TopFrontRight;
        case kAppleLabelTopBackLeft:
        case kAppleLabelLeftTopRear:          return P::TopBackLeft;
        case kAppleLabelTopBackCenter:
        case kAppleLabelCenterTopRear:        return P::TopBackCenter;
        case kAppleLabelTopBackRight:
        case kAppleLabelRightTopRear:         return P::TopBackRight;
        case kAppleLabelMono:                 return P::Mono;
        default:                              return std::nullopt;
    }
}

/// The positions of a layout that names one label per channel, in stream order:
/// positions[i] for labels[i], over the shorter of the two. In a layout that
/// names a rear surround, LeftSurround and RightSurround are its side pair;
/// every other label reads as appleLabelPosition has it.
constexpr void appleLabelPositions(
    std::span<const std::uint32_t> labels,
    std::span<std::optional<ChannelPosition>> positions) noexcept {
    const bool rears = std::ranges::any_of(labels, [](std::uint32_t label) {
        return label == kAppleLabelRearSurroundLeft ||
               label == kAppleLabelRearSurroundRight;
    });
    const std::size_t count = std::min(labels.size(), positions.size());
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t label = labels[i];
        if (rears && label == kAppleLabelLeftSurround) {
            positions[i] = ChannelPosition::SideLeft;
        } else if (rears && label == kAppleLabelRightSurround) {
            positions[i] = ChannelPosition::SideRight;
        } else {
            positions[i] = appleLabelPosition(label);
        }
    }
}

}  // namespace rawform::audio
