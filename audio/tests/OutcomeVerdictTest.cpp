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

// OutcomeVerdictTest.cpp
//
// The exact words of the CLI's Output verdict: each alteration alone, all
// three together (their order and the separator), and the depth figure, which
// names the device's depth only when the device is the narrower one and
// otherwise the 24 bits the float32 pipeline preserves. The verdict is a pure
// function of the mask and three figures, so every case is exact. Same
// hand-rolled harness as the rest of the suite; main returns non-zero on any
// failure.

#include "OutcomeVerdict.h"

#include "rawform/audio/Types.h"

#include <cstdio>
#include <string>

using rawform::audio::OutputAlteration;
using rawform::audio::OutputAlterations;
using rawform::audio::toMask;
using rawform::cli::outcomeVerdict;

namespace {

int g_failures = 0;

// A mismatch prints both texts, since the wording is what this test pins.
void checkVerdict(const std::string& actual, const char* expected, int line) {
    if (actual != expected) {
        ++g_failures;
        std::fprintf(stderr,
                     "CHECK failed  (%s:%d)\n  expected: %s\n  actual:   %s\n",
                     __FILE__, line, expected, actual.c_str());
    }
}

#define CHECK_VERDICT(actual, expected) checkVerdict((actual), (expected), __LINE__)

// The figures are ignored when nothing is altered.
void testEmptyMaskIsBitPerfect() {
    CHECK_VERDICT(outcomeVerdict(0, 44100, 24, 16), "bit-perfect");
}

void testResampledAlone() {
    CHECK_VERDICT(outcomeVerdict(toMask(OutputAlteration::Resampled), 44100, 16, 16),
                  "resampled from 44100 Hz");
}

void testSystemGainAlone() {
    CHECK_VERDICT(outcomeVerdict(toMask(OutputAlteration::SystemGain), 44100, 16, 16),
                  "system volume or mute");
}

// A 24-bit source on a 16-bit device: the device's depth is the figure.
void testReducedDepthNarrowDevice() {
    CHECK_VERDICT(outcomeVerdict(toMask(OutputAlteration::ReducedDepth), 44100, 24, 16),
                  "24-bit source, 16-bit output");
}

// A 32-bit source on a 32-bit device: the float32 pipeline is the narrower
// stage, so the figure is 24.
void testReducedDepthWideSource() {
    CHECK_VERDICT(outcomeVerdict(toMask(OutputAlteration::ReducedDepth), 44100, 32, 32),
                  "32-bit source, 24-bit output");
}

// A device that reports no depth: the figure is 24.
void testReducedDepthUnknownDevice() {
    CHECK_VERDICT(outcomeVerdict(toMask(OutputAlteration::ReducedDepth), 44100, 32, 0),
                  "32-bit source, 24-bit output");
}

void testAllThreeInOrder() {
    const auto all = static_cast<OutputAlterations>(
        toMask(OutputAlteration::Resampled) | toMask(OutputAlteration::SystemGain) |
        toMask(OutputAlteration::ReducedDepth));
    CHECK_VERDICT(outcomeVerdict(all, 96000, 24, 16),
                  "resampled from 96000 Hz; system volume or mute; "
                  "24-bit source, 16-bit output");
}

}  // namespace

int main() {
    testEmptyMaskIsBitPerfect();
    testResampledAlone();
    testSystemGainAlone();
    testReducedDepthNarrowDevice();
    testReducedDepthWideSource();
    testReducedDepthUnknownDevice();
    testAllThreeInOrder();

    if (g_failures == 0) {
        std::puts("OutcomeVerdictTest: all checks passed");
        return 0;
    }
    std::fprintf(stderr, "OutcomeVerdictTest: %d check(s) failed\n", g_failures);
    return 1;
}
