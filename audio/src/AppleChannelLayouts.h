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
// CoreAudio's channel layout vocabulary, read without the CoreAudio headers: as a
// CAF or AIFF channel layout chunk carries it, the same on every platform, and as
// a macOS device's speaker configuration names its outputs, once CoreAudioSink has
// expanded it to one label per channel. Both readings are portable code. A label
// names one speaker. Labels 1 to 18 are the WAVEFORMATEXTENSIBLE speakers in bit
// order; a few more are Apple's own names for speakers the position table already
// has.
//
// One pair reads by the whole layout. Apple's 7.1 layouts call their side pair
// LeftSurround and RightSurround and their rear pair RearSurroundLeft and
// RearSurroundRight, while a 5.1 calls its only surround pair LeftSurround and
// RightSurround too, the pair WAVE puts at the back. So LeftSurround and
// RightSurround are the side pair in a layout that also names a rear surround,
// and the back pair otherwise; read one label at a time, a 7.1 would put its
// side pair on the rear speakers and its rear pair nowhere.
//
// A device's configuration reads by the source it plays as well. Since a 5.1's
// only surround pair and a 7.1's side pair share those two labels, a device's
// LeftSurround and RightSurround take a source's only surround pair, back or side,
// and its rear surround pair then takes nothing; they are the side pair only for a
// source that names both pairs.
//
// A layout tag names a whole layout, which CoreAudio expands to one label per
// channel; the table below holds that expansion for the tags libsndfile does
// not read itself.
//
// The values are CoreAudioBaseTypes.h's (AudioChannelLabel,
// AudioChannelLayoutTag). Private to the audio library, like ChannelPositions.h.

#pragma once

#include "ChannelPositions.h"

#include <algorithm>
#include <array>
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

/// CoreAudio's label for a channel with no known use.
inline constexpr std::uint32_t kAppleLabelUnknown = 0xFFFFFFFFu;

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

/// The label a sink declares for a position: Apple's name for its WAVE speaker,
/// so the back pair is LeftSurround and RightSurround, as a 5.1 names its
/// surround pair, and the side pair LeftSurroundDirect and RightSurroundDirect.
[[nodiscard]] constexpr std::uint32_t appleLabelFor(ChannelPosition p) noexcept {
    using P = ChannelPosition;
    switch (p) {
        case P::Mono:               return kAppleLabelMono;
        case P::FrontLeft:          return kAppleLabelLeft;
        case P::FrontRight:         return kAppleLabelRight;
        case P::FrontCenter:        return kAppleLabelCenter;
        case P::Lfe:                return kAppleLabelLFEScreen;
        case P::BackLeft:           return kAppleLabelLeftSurround;
        case P::BackRight:          return kAppleLabelRightSurround;
        case P::BackCenter:         return kAppleLabelCenterSurround;
        case P::SideLeft:           return kAppleLabelLeftSurroundDirect;
        case P::SideRight:          return kAppleLabelRightSurroundDirect;
        case P::FrontLeftOfCenter:  return kAppleLabelLeftCenter;
        case P::FrontRightOfCenter: return kAppleLabelRightCenter;
        case P::TopCenter:          return kAppleLabelTopCenterSurround;
        case P::TopFrontLeft:       return kAppleLabelVerticalHeightLeft;
        case P::TopFrontCenter:     return kAppleLabelVerticalHeightCenter;
        case P::TopFrontRight:      return kAppleLabelVerticalHeightRight;
        case P::TopBackLeft:        return kAppleLabelTopBackLeft;
        case P::TopBackCenter:      return kAppleLabelTopBackCenter;
        case P::TopBackRight:       return kAppleLabelTopBackRight;
    }
    return kAppleLabelUnknown;
}

static_assert(std::ranges::all_of(detail::kMaskOrder,
                                  [](ChannelPosition p) {
                                      return appleLabelPosition(appleLabelFor(p)) == p;
                                  }) &&
                  appleLabelPosition(appleLabelFor(ChannelPosition::Mono)) ==
                      ChannelPosition::Mono,
              "every label a sink declares reads back as its own position");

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

/// The positions a device's speaker configuration names, one label per device
/// channel, as a stream with source's speakers meets them: positions[d] for
/// labels[d], over the shorter of the two. For a source that names both surround
/// pairs, the labels read as appleLabelPositions has them. For any other source,
/// LeftSurround and RightSurround are the back pair, which the source's only
/// surround pair matches or takes (routeToDevice), and the rear surround labels
/// name no position on a device that also names LeftSurround or RightSurround.
constexpr void appleDevicePositions(
    std::span<const std::uint32_t> labels, const ChannelPositionList& source,
    std::span<std::optional<ChannelPosition>> positions) noexcept {
    const auto names = [&source](ChannelPosition p) {
        return std::ranges::find(source, p) != source.end();
    };
    if (names(ChannelPosition::BackLeft) && names(ChannelPosition::BackRight) &&
        names(ChannelPosition::SideLeft) && names(ChannelPosition::SideRight)) {
        appleLabelPositions(labels, positions);
        return;
    }
    const bool surround = std::ranges::any_of(labels, [](std::uint32_t label) {
        return label == kAppleLabelLeftSurround || label == kAppleLabelRightSurround;
    });
    const std::size_t count = std::min(labels.size(), positions.size());
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t label = labels[i];
        if (surround && (label == kAppleLabelRearSurroundLeft ||
                         label == kAppleLabelRearSurroundRight)) {
            positions[i] = std::nullopt;
        } else {
            positions[i] = appleLabelPosition(label);
        }
    }
}

/// A CoreAudio layout tag: the layout's number in the high 16 bits, its
/// channel count in the low 16.
[[nodiscard]] constexpr std::uint32_t appleLayoutTag(std::uint32_t number,
                                                     std::uint32_t channels) noexcept {
    return (number << 16) | channels;
}

/// The channel count a layout tag names.
[[nodiscard]] constexpr std::size_t appleLayoutTagChannels(std::uint32_t tag) noexcept {
    return tag & 0xFFFFu;
}

/// A layout tag and the labels it stands for, one per channel in stream order.
struct AppleLayoutTagRow {
    std::uint32_t                                      tag = 0;
    std::array<std::uint32_t, kMaxPositionedChannels> labels{};
};

/// The layout tags libsndfile does not map whose every channel the label
/// vocabulary places, in CoreAudioBaseTypes.h's order, each with the labels
/// CoreAudio expands it to (kAudioFormatProperty_ChannelLayoutForTag). A tag
/// that names a speaker the position table lacks (a wide, top middle or top
/// surround speaker, a second LFE, a matrix-encoded or headphone pair) has no
/// row, so it keeps no positions. The labels read through appleLabelPositions,
/// so LeftSurround and RightSurround take their place from the rest of the
/// layout, as they do in a description list. The comment above each row is the
/// header's own for that tag.
///
/// Two rows differ from CoreAudio's expansion: WAVE_6_1 and Ogg_6_1 name the
/// side surround labels where it has LeftSurround and RightSurround. They are
/// the 6.1 layouts of WAVE and of Vorbis, and both formats put that pair at the
/// sides, beside a back center; read as labels, the pair would be the back one.
inline constexpr std::array<AppleLayoutTagRow, 68> kAppleLayoutTags{{
    // Hexagonal: L R Ls Rs C Cs
    {appleLayoutTag(110, 6), {1, 2, 5, 6, 3, 9}},
    // Cube: left, right, rear left, rear right, top left, top right, top rear
    // left, top rear right (L R Ls Rs Vhl Vhr Ltr Rtr)
    {appleLayoutTag(112, 8), {1, 2, 5, 6, 13, 15, 52, 54}},
    // MPEG_7_1_A: L R C LFE Ls Rs Lc Rc
    {appleLayoutTag(126, 8), {1, 2, 3, 4, 5, 6, 7, 8}},
    // MPEG_7_1_B: C Lc Rc L R Ls Rs LFE
    {appleLayoutTag(127, 8), {3, 7, 8, 1, 2, 5, 6, 4}},
    // MPEG_7_1_C: L R C LFE Ls Rs Rls Rrs
    {appleLayoutTag(128, 8), {1, 2, 3, 4, 5, 6, 33, 34}},
    // Emagic_Default_7_1: L R Ls Rs C LFE Lc Rc
    {appleLayoutTag(129, 8), {1, 2, 5, 6, 3, 4, 7, 8}},
    // AudioUnit_7_0: L R Ls Rs C Rls Rrs
    {appleLayoutTag(140, 7), {1, 2, 5, 6, 3, 33, 34}},
    // AudioUnit_7_0_Front: L R Ls Rs C Lc Rc
    {appleLayoutTag(148, 7), {1, 2, 5, 6, 3, 7, 8}},
    // AAC_7_0: C L R Ls Rs Rls Rrs
    {appleLayoutTag(143, 7), {3, 1, 2, 5, 6, 33, 34}},
    // AAC_7_1_B: C L R Ls Rs Rls Rrs LFE
    {appleLayoutTag(183, 8), {3, 1, 2, 5, 6, 33, 34, 4}},
    // AAC_7_1_C: C L R Ls Rs LFE Vhl Vhr
    {appleLayoutTag(184, 8), {3, 1, 2, 5, 6, 4, 13, 15}},
    // AAC_Octagonal: C L R Ls Rs Rls Rrs Cs
    {appleLayoutTag(144, 8), {3, 1, 2, 5, 6, 33, 34, 9}},
    // AC3_1_0_1: C LFE
    {appleLayoutTag(149, 2), {3, 4}},
    // AC3_3_0: L C R
    {appleLayoutTag(150, 3), {1, 3, 2}},
    // AC3_3_1: L C R Cs
    {appleLayoutTag(151, 4), {1, 3, 2, 9}},
    // AC3_3_0_1: L C R LFE
    {appleLayoutTag(152, 4), {1, 3, 2, 4}},
    // AC3_2_1_1: L R Cs LFE
    {appleLayoutTag(153, 4), {1, 2, 9, 4}},
    // AC3_3_1_1: L C R Cs LFE
    {appleLayoutTag(154, 5), {1, 3, 2, 9, 4}},
    // EAC_6_0_A: L C R Ls Rs Cs
    {appleLayoutTag(155, 6), {1, 3, 2, 5, 6, 9}},
    // EAC_7_0_A: L C R Ls Rs Rls Rrs
    {appleLayoutTag(156, 7), {1, 3, 2, 5, 6, 33, 34}},
    // EAC3_6_1_A: L C R Ls Rs LFE Cs
    {appleLayoutTag(157, 7), {1, 3, 2, 5, 6, 4, 9}},
    // EAC3_6_1_B: L C R Ls Rs LFE Ts
    {appleLayoutTag(158, 7), {1, 3, 2, 5, 6, 4, 12}},
    // EAC3_6_1_C: L C R Ls Rs LFE Vhc
    {appleLayoutTag(159, 7), {1, 3, 2, 5, 6, 4, 14}},
    // EAC3_7_1_A: L C R Ls Rs LFE Rls Rrs
    {appleLayoutTag(160, 8), {1, 3, 2, 5, 6, 4, 33, 34}},
    // EAC3_7_1_B: L C R Ls Rs LFE Lc Rc
    {appleLayoutTag(161, 8), {1, 3, 2, 5, 6, 4, 7, 8}},
    // EAC3_7_1_C: L C R Ls Rs LFE Lsd Rsd
    {appleLayoutTag(162, 8), {1, 3, 2, 5, 6, 4, 10, 11}},
    // EAC3_7_1_E: L C R Ls Rs LFE Vhl Vhr
    {appleLayoutTag(164, 8), {1, 3, 2, 5, 6, 4, 13, 15}},
    // EAC3_7_1_F: L C R Ls Rs LFE Cs Ts
    {appleLayoutTag(165, 8), {1, 3, 2, 5, 6, 4, 9, 12}},
    // EAC3_7_1_G: L C R Ls Rs LFE Cs Vhc
    {appleLayoutTag(166, 8), {1, 3, 2, 5, 6, 4, 9, 14}},
    // EAC3_7_1_H: L C R Ls Rs LFE Ts Vhc
    {appleLayoutTag(167, 8), {1, 3, 2, 5, 6, 4, 12, 14}},
    // DTS_3_1: C L R LFE
    {appleLayoutTag(168, 4), {3, 1, 2, 4}},
    // DTS_4_1: C L R Cs LFE
    {appleLayoutTag(169, 5), {3, 1, 2, 9, 4}},
    // DTS_6_0_A: Lc Rc L R Ls Rs
    {appleLayoutTag(170, 6), {7, 8, 1, 2, 5, 6}},
    // DTS_6_0_B: C L R Rls Rrs Ts
    {appleLayoutTag(171, 6), {3, 1, 2, 33, 34, 12}},
    // DTS_6_0_C: C Cs L R Rls Rrs
    {appleLayoutTag(172, 6), {3, 9, 1, 2, 33, 34}},
    // DTS_6_1_A: Lc Rc L R Ls Rs LFE
    {appleLayoutTag(173, 7), {7, 8, 1, 2, 5, 6, 4}},
    // DTS_6_1_B: C L R Rls Rrs Ts LFE
    {appleLayoutTag(174, 7), {3, 1, 2, 33, 34, 12, 4}},
    // DTS_6_1_C: C Cs L R Rls Rrs LFE
    {appleLayoutTag(175, 7), {3, 9, 1, 2, 33, 34, 4}},
    // DTS_7_0: Lc C Rc L R Ls Rs
    {appleLayoutTag(176, 7), {7, 3, 8, 1, 2, 5, 6}},
    // DTS_7_1: Lc C Rc L R Ls Rs LFE
    {appleLayoutTag(177, 8), {7, 3, 8, 1, 2, 5, 6, 4}},
    // DTS_8_0_A: Lc Rc L R Ls Rs Rls Rrs
    {appleLayoutTag(178, 8), {7, 8, 1, 2, 5, 6, 33, 34}},
    // DTS_8_0_B: Lc C Rc L R Ls Cs Rs
    {appleLayoutTag(179, 8), {7, 3, 8, 1, 2, 5, 9, 6}},
    // DTS_8_1_A: Lc Rc L R Ls Rs Rls Rrs LFE
    {appleLayoutTag(180, 9), {7, 8, 1, 2, 5, 6, 33, 34, 4}},
    // DTS_8_1_B: Lc C Rc L R Ls Cs Rs LFE
    {appleLayoutTag(181, 9), {7, 3, 8, 1, 2, 5, 9, 6, 4}},
    // DTS_6_1_D: C L R Ls Rs LFE Cs
    {appleLayoutTag(182, 7), {3, 1, 2, 5, 6, 4, 9}},
    // WAVE_4_0_B: L R Rls Rrs
    {appleLayoutTag(185, 4), {1, 2, 33, 34}},
    // WAVE_5_0_B: L R C Rls Rrs
    {appleLayoutTag(186, 5), {1, 2, 3, 33, 34}},
    // WAVE_5_1_B: L R C LFE Rls Rrs
    {appleLayoutTag(187, 6), {1, 2, 3, 4, 33, 34}},
    // WAVE_6_1: L R C LFE Cs Ls Rs, its Ls Rs given as the side surround labels
    {appleLayoutTag(188, 7), {1, 2, 3, 4, 9, 55, 56}},
    // WAVE_7_1: L R C LFE Rls Rrs Ls Rs
    {appleLayoutTag(189, 8), {1, 2, 3, 4, 33, 34, 5, 6}},
    // Atmos_5_1_4: L R C LFE Ls Rs Vhl Vhr Ltr Rtr
    {appleLayoutTag(195, 10), {1, 2, 3, 4, 5, 6, 13, 15, 52, 54}},
    // Atmos_7_1_4: L R C LFE Ls Rs Rls Rrs Vhl Vhr Ltr Rtr
    {appleLayoutTag(192, 12), {1, 2, 3, 4, 5, 6, 33, 34, 13, 15, 52, 54}},
    // Logic_4_0_C: L R Cs C
    {appleLayoutTag(197, 4), {1, 2, 9, 3}},
    // Logic_6_0_B: L R Ls Rs Cs C
    {appleLayoutTag(198, 6), {1, 2, 5, 6, 9, 3}},
    // Logic_6_1_B: L R Ls Rs Cs C LFE
    {appleLayoutTag(199, 7), {1, 2, 5, 6, 9, 3, 4}},
    // Logic_6_1_D: L C R Ls Cs Rs LFE
    {appleLayoutTag(200, 7), {1, 3, 2, 5, 9, 6, 4}},
    // Logic_7_1_B: L R Ls Rs Rls Rrs C LFE
    {appleLayoutTag(201, 8), {1, 2, 5, 6, 33, 34, 3, 4}},
    // Logic_Atmos_7_1_4_B: L R Rls Rrs Ls Rs C LFE Vhl Vhr Ltr Rtr
    {appleLayoutTag(202, 12), {1, 2, 33, 34, 5, 6, 3, 4, 13, 15, 52, 54}},
    // CICP_14: L R C LFE Ls Rs Vhl Vhr
    {appleLayoutTag(205, 8), {1, 2, 3, 4, 5, 6, 13, 15}},
    // CICP_19: L R C LFE Rls Rrs Lss Rss Vhl Vhr Ltr Rtr
    {appleLayoutTag(210, 12), {1, 2, 3, 4, 33, 34, 55, 56, 13, 15, 52, 54}},
    // Ogg_5_0: L C R Rls Rrs
    {appleLayoutTag(212, 5), {1, 3, 2, 33, 34}},
    // Ogg_5_1: L C R Rls Rrs LFE
    {appleLayoutTag(213, 6), {1, 3, 2, 33, 34, 4}},
    // Ogg_6_1: L C R Ls Rs Cs LFE, its Ls Rs given as the side surround labels
    {appleLayoutTag(214, 7), {1, 3, 2, 55, 56, 9, 4}},
    // Ogg_7_1: L C R Ls Rs Rls Rrs LFE
    {appleLayoutTag(215, 8), {1, 3, 2, 5, 6, 33, 34, 4}},
    // MPEG_5_0_E: L R Rls Rrs C
    {appleLayoutTag(216, 5), {1, 2, 33, 34, 3}},
    // MPEG_5_1_E: L R Rls Rrs C LFE
    {appleLayoutTag(217, 6), {1, 2, 33, 34, 3, 4}},
    // MPEG_6_1_B: L R Ls Rs C Cs LFE
    {appleLayoutTag(218, 7), {1, 2, 5, 6, 3, 9, 4}},
    // MPEG_7_1_D: L R Rls Rrs Ls Rs C LFE
    {appleLayoutTag(219, 8), {1, 2, 33, 34, 5, 6, 3, 4}},
}};

namespace detail {

// Whether a row names as many labels as its tag has channels, with nothing
// after them, each placed by appleLabelPositions and no two at one position:
// what lets every row declare a mask.
constexpr bool appleLayoutTagRowPlaced(const AppleLayoutTagRow& row) noexcept {
    const std::size_t count = appleLayoutTagChannels(row.tag);
    if (count < 1 || count > kMaxPositionedChannels) {
        return false;
    }
    std::array<std::optional<ChannelPosition>, kMaxPositionedChannels> positions{};
    appleLabelPositions(std::span(row.labels).first(count),
                        std::span(positions).first(count));
    std::uint32_t seen = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (!positions[i] || (seen & channelBit(*positions[i])) != 0) {
            return false;
        }
        seen |= channelBit(*positions[i]);
    }
    return std::ranges::all_of(std::span(row.labels).subspan(count),
                               [](std::uint32_t label) { return label == 0; });
}

// Whether no tag has two rows.
constexpr bool appleLayoutTagsDistinct() noexcept {
    for (std::size_t i = 0; i < kAppleLayoutTags.size(); ++i) {
        for (std::size_t j = i + 1; j < kAppleLayoutTags.size(); ++j) {
            if (kAppleLayoutTags[i].tag == kAppleLayoutTags[j].tag) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace detail

static_assert(std::ranges::all_of(kAppleLayoutTags, detail::appleLayoutTagRowPlaced),
              "every layout tag row places each of its channels once");
static_assert(detail::appleLayoutTagsDistinct(), "every layout tag has one row");

/// The labels a layout tag stands for, one per channel in stream order: its
/// kAppleLayoutTags row. Empty for a tag the table does not hold.
[[nodiscard]] constexpr std::span<const std::uint32_t>
appleLayoutTagLabels(std::uint32_t tag) noexcept {
    const auto row = std::ranges::find(kAppleLayoutTags, tag, &AppleLayoutTagRow::tag);
    if (row == kAppleLayoutTags.end()) {
        return {};
    }
    return std::span(row->labels).first(appleLayoutTagChannels(tag));
}

}  // namespace rawform::audio
