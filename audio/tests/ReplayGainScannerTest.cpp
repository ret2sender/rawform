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

// ReplayGainScannerTest.cpp
//
// The codec-free test for the ReplayGain scanner, in the spirit of EngineTest: a
// synthetic IDecoderFactory emits a known signal (a sine of a chosen amplitude, or
// digital silence) so the scanner can be exercised with no libsndfile, no FLAC, no
// MP3, and no audio hardware. libebur128 still runs (inside the library), so this
// is a real measurement, but the inputs are exact and reproducible.
//
// Loudness is a DSP result, so most assertions are STRUCTURAL (bounded deltas), not
// STRICT equality, deliberately. The strongest
// checks are level-relative and therefore independent of the K-weighting curve and
// the reference calibration: halving a track's amplitude must raise its gain by
// about 6.02 dB, and an album's combined gain must fall strictly between its
// loudest and quietest members'. A single generous absolute band guards against a
// sign flip or an order-of-magnitude scale error without over-fitting libebur128's
// exact numbers. The remaining checks pin the exact-fact corners: the sample peak
// of a known sine, silence is unmeasurable and excluded from the album combine, a
// failed open is reported, a cancel discards the in-flight track, and a reset
// starts a fresh album.
//
// Speaker weighting. A stream that names its speakers carries a tone in one
// channel, every other channel silent, so the result shows that speaker's BS.1770
// weight alone, against the same tone in mono: a weight of 1.0 adds nothing, the
// surround weight of 1.41 adds 1.49 dB, and a speaker left out (the LFE) leaves
// nothing to measure. A stream with no positions weighs every channel at 1.0, so
// each of its channels reads the mono tone's loudness. The STRICT checks are for
// the layouts libebur128's default channel map already weighs right (mono to 5.1
// in default order): measured here through libebur128 itself on that map, their
// results must equal the scanner's exactly.

#include "ChannelPositions.h"

#include "rawform/audio/IDecoder.h"
#include "rawform/audio/IDecoderFactory.h"
#include "rawform/audio/ReplayGainScanner.h"
#include "rawform/audio/Types.h"

#include <ebur128.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using rawform::audio::AudioFormat;
using rawform::audio::ChannelPosition;
using rawform::audio::channelBit;
using rawform::audio::channelPositionsFor;
using rawform::audio::IDecoder;
using rawform::audio::IDecoderFactory;
using rawform::audio::ReplayGainScanner;
using rawform::audio::SourceInfo;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::fprintf(stderr, "CHECK failed: %s  (%s:%d)\n", #cond,         \
                         __FILE__, __LINE__);                                  \
        }                                                                      \
    } while (0)

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// A synthetic decoder emitting a steady sine of a given amplitude and frequency
// into every channel, for a fixed number of frames, then end of stream. Amplitude
// 0 yields digital silence, which is how the "silence" spec is built. The sine is
// identical across channels, so a stereo source is two correlated channels (the
// realistic music-ish case for a loudness measurement, and the case for which the
// L and R channel weights of 1.0 sum cleanly). The second constructor takes a
// whole format, speaker mask included, and one level per channel instead: a level
// of 0 leaves that channel silent.
class SineDecoder final : public IDecoder {
public:
    SineDecoder(std::uint32_t rate, std::uint16_t channels, double freqHz,
                double amplitude, std::uint64_t totalFrames)
        : SineDecoder(AudioFormat{.sampleRate  = rate,
                                  .channels    = channels,
                                  .channelMask = 0},
                      freqHz, std::vector<double>(channels, amplitude),
                      totalFrames) {}

    SineDecoder(AudioFormat fmt, double freqHz, std::vector<double> levels,
                std::uint64_t totalFrames)
        : m_fmt(fmt), m_freq(freqHz), m_levels(std::move(levels)),
          m_total(totalFrames) {}

    [[nodiscard]] AudioFormat   format() const override { return m_fmt; }
    [[nodiscard]] SourceInfo    sourceInfo() const override { return SourceInfo{}; }
    [[nodiscard]] std::uint64_t totalFrames() const override { return m_total; }
    [[nodiscard]] bool          seekable() const override { return true; }

    bool seek(std::uint64_t frame) override {
        m_pos = (frame > m_total) ? m_total : frame;
        return true;
    }

    std::size_t read(float* dst, std::size_t frames) override {
        const std::size_t ch = m_fmt.channels;
        const double      w  = 2.0 * kPi * m_freq /
                         static_cast<double>(m_fmt.sampleRate);
        std::size_t produced = 0;
        while (produced < frames && m_pos < m_total) {
            const double phase = std::sin(w * static_cast<double>(m_pos));
            for (std::size_t c = 0; c < ch; ++c) {
                dst[produced * ch + c] = static_cast<float>(m_levels[c] * phase);
            }
            ++m_pos;
            ++produced;
        }
        return produced;
    }

private:
    AudioFormat         m_fmt;
    double              m_freq;
    std::vector<double> m_levels;
    std::uint64_t       m_total;
    std::uint64_t       m_pos = 0;
};

// Split a colon-delimited spec, the same readable path-spec style EngineTest uses
// for its ramp factory.
std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string              cur;
    for (const char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

// The injected factory. Specs:
//   "sine:<rate>:<channels>:<freqHz>:<amplitude>:<frames>"  -> steady sine
//   "silence:<rate>:<channels>:<frames>"                    -> all zeros
//   "fail"                                                   -> open failure
class SyntheticFactory final : public IDecoderFactory {
public:
    std::unique_ptr<IDecoder> open(const std::string& path,
                                   std::string*       error) override {
        const std::vector<std::string> t = split(path, ':');
        if (!t.empty() && t[0] == "fail") {
            if (error) {
                *error = "synthetic open failure";
            }
            return nullptr;
        }
        if (t.size() == 6 && t[0] == "sine") {
            return std::make_unique<SineDecoder>(
                static_cast<std::uint32_t>(std::stoul(t[1])),
                static_cast<std::uint16_t>(std::stoul(t[2])), std::stod(t[3]),
                std::stod(t[4]), std::stoull(t[5]));
        }
        if (t.size() == 4 && t[0] == "silence") {
            return std::make_unique<SineDecoder>(
                static_cast<std::uint32_t>(std::stoul(t[1])),
                static_cast<std::uint16_t>(std::stoul(t[2])), 1000.0, 0.0,
                std::stoull(t[3]));
        }
        if (error) {
            *error = "unrecognized synthetic spec: " + path;
        }
        return nullptr;
    }
};

// A 1 kHz stereo sine at 44.1 kHz, three seconds long: comfortably more than the
// integrated-loudness gating window needs, fast to generate and measure.
std::string sineSpec(double amplitude) {
    return "sine:44100:2:1000:" + std::to_string(amplitude) + ":132300";
}

// The progress callback that never cancels.
bool noCancel(double) { return true; }

// ---------------------------------------------------------------------------
// Speaker weighting helpers.

// The speaker cases' tone: the same 1 kHz sine at 44.1 kHz, three seconds long,
// as sineSpec.
constexpr std::uint32_t kToneRate   = 44100;
constexpr double        kToneHz     = 1000.0;
constexpr std::uint64_t kToneFrames = 132300;
constexpr double        kToneLevel  = 0.5;

// The scanner's chunk size, so the reference measurement makes the same
// libebur128 calls the scanner makes.
constexpr std::size_t kScannerChunkFrames = 8192;

// Opens every path as the same stream: a format, speaker mask included, and a
// level per channel.
class ToneFactory final : public IDecoderFactory {
public:
    ToneFactory(AudioFormat fmt, std::vector<double> levels)
        : m_fmt(fmt), m_levels(std::move(levels)) {}

    std::unique_ptr<IDecoder> open(const std::string& /*path*/,
                                   std::string* /*error*/) override {
        return std::make_unique<SineDecoder>(m_fmt, kToneHz, m_levels, kToneFrames);
    }

private:
    AudioFormat         m_fmt;
    std::vector<double> m_levels;
};

// The format of a stream whose source names these speakers: one channel each,
// interleaved in ascending bit order, as a decoder delivers them.
AudioFormat layoutOf(std::initializer_list<ChannelPosition> speakers) {
    std::uint32_t mask = 0;
    for (const ChannelPosition p : speakers) {
        mask |= channelBit(p);
    }
    return AudioFormat{.sampleRate  = kToneRate,
                       .channels    = static_cast<std::uint16_t>(speakers.size()),
                       .channelMask = mask};
}

// The format of a stream with no mask: the count's default order, or no
// positions beyond 8 channels.
AudioFormat unmasked(std::uint16_t channels) {
    return AudioFormat{
        .sampleRate = kToneRate, .channels = channels, .channelMask = 0};
}

// The levels for a tone in one channel, every other channel silent.
std::vector<double> toneAt(const AudioFormat& fmt, std::size_t channel) {
    std::vector<double> levels(fmt.channels, 0.0);
    levels[channel] = kToneLevel;
    return levels;
}

// The scanner's result for one stream.
ReplayGainScanner::TrackResult scanTone(const AudioFormat&         fmt,
                                        const std::vector<double>& levels) {
    ToneFactory                    factory(fmt, levels);
    ReplayGainScanner              scanner(factory);
    ReplayGainScanner::TrackResult r;
    std::string                    err;
    CHECK(scanner.addTrack("tone", noCancel, &r, &err) ==
          ReplayGainScanner::Status::Ok);
    return r;
}

// A tone in one channel, every other channel silent, reads the mono tone's
// loudness plus 10*log10 of that channel's weight: wantDb, or nothing measurable
// when wantDb is empty. The scanner's histogram mode reports loudness as 0.1 LU
// bin centers, so the 1.41 weight reads +1.50 dB rather than +1.49: inside the
// tolerance, because this tone's mono loudness sits 0.08 LU into its bin, well
// clear of the 0.008 or less that would make it read +1.40.
void expectWeightAt(const std::string& label, const AudioFormat& fmt,
                    std::size_t channel, std::optional<double> wantDb,
                    double monoLufs) {
    const ReplayGainScanner::TrackResult r  = scanTone(fmt, toneAt(fmt, channel));
    const bool                           ok = wantDb
        ? r.measurable && std::fabs(r.integratedLufs - monoLufs - *wantDb) < 0.01
        : !r.measurable;
    if (ok) {
        return;
    }
    ++g_failures;
    std::fprintf(stderr, "CHECK failed: %s, channel %zu: ", label.c_str(), channel);
    if (r.measurable) {
        std::fprintf(stderr, "measured %+.4f dB", r.integratedLufs - monoLufs);
    } else {
        std::fprintf(stderr, "not measurable");
    }
    if (wantDb) {
        std::fprintf(stderr, ", expected %+.4f dB\n", *wantDb);
    } else {
        std::fprintf(stderr, ", expected not measurable\n");
    }
}

// The same, with the tone in the channel that carries speaker p.
void expectWeight(const char* layout, const AudioFormat& fmt, ChannelPosition p,
                  std::optional<double> wantDb, double monoLufs) {
    const auto positions = channelPositionsFor(fmt);
    const auto it        = std::ranges::find(positions, p);
    CHECK(it != positions.end());
    if (it == positions.end()) {
        return;
    }
    std::array<char, 96> label{};
    std::snprintf(label.data(), label.size(), "%s, speaker bit 0x%X", layout,
                  static_cast<unsigned int>(channelBit(p)));
    expectWeightAt(label.data(), fmt, static_cast<std::size_t>(it - positions.begin()),
                   wantDb, monoLufs);
}

// libebur128's own measurement of a stream on its default channel map, which
// weighs channels by index: the scanner's modes, chunk size and reading of the
// result, without the scanner.
struct ByIndex {
    bool   measurable = false;
    double lufs       = 0.0;
    double peak       = 0.0;
};

ByIndex measureByIndex(const AudioFormat& fmt, const std::vector<double>& levels) {
    ByIndex        out;
    SineDecoder    dec(fmt, kToneHz, levels, kToneFrames);
    ebur128_state* st = ebur128_init(
        fmt.channels, fmt.sampleRate,
        EBUR128_MODE_I | EBUR128_MODE_HISTOGRAM | EBUR128_MODE_SAMPLE_PEAK);
    CHECK(st != nullptr);
    if (!st) {
        return out;
    }
    std::vector<float> buf(kScannerChunkFrames * fmt.channels);
    for (;;) {
        const std::size_t got = dec.read(buf.data(), kScannerChunkFrames);
        if (got > 0) {
            CHECK(ebur128_add_frames_float(st, buf.data(), got) == EBUR128_SUCCESS);
        }
        if (got < kScannerChunkFrames) {
            break;
        }
    }
    double    lufs = 0.0;
    const int rc   = ebur128_loudness_global(st, &lufs);
    out.measurable = rc == EBUR128_SUCCESS && std::isfinite(lufs) &&
                     lufs > ReplayGainScanner::kLoudnessFloorLufs;
    out.lufs       = out.measurable ? lufs : 0.0;
    for (unsigned int c = 0; c < fmt.channels; ++c) {
        double chPeak = 0.0;
        if (ebur128_sample_peak(st, c, &chPeak) == EBUR128_SUCCESS &&
            chPeak > out.peak) {
            out.peak = chPeak;
        }
    }
    ebur128_destroy(&st);
    return out;
}

// The scanner's result equals libebur128's default-map measurement bit for bit,
// with a different level in every channel so every channel's weight counts.
void expectSameAsByIndex(const AudioFormat& fmt) {
    std::vector<double> levels(fmt.channels);
    for (std::size_t c = 0; c < levels.size(); ++c) {
        levels[c] = 0.5 - 0.04 * static_cast<double>(c);
    }
    const ReplayGainScanner::TrackResult r   = scanTone(fmt, levels);
    const ByIndex                        ref = measureByIndex(fmt, levels);
    if (r.measurable == ref.measurable && r.integratedLufs == ref.lufs &&
        r.peak == ref.peak) {
        return;
    }
    ++g_failures;
    std::fprintf(stderr,
                 "CHECK failed: %u channels, mask 0x%X: scanner %.17g LUFS peak "
                 "%.17g, default map %.17g LUFS peak %.17g\n",
                 static_cast<unsigned int>(fmt.channels),
                 static_cast<unsigned int>(fmt.channelMask), r.integratedLufs,
                 r.peak, ref.lufs, ref.peak);
}

// ---------------------------------------------------------------------------

// A failed open is reported as OpenFailed with a reason, and nothing is retained.
void testOpenFailedReported() {
    SyntheticFactory  factory;
    ReplayGainScanner scanner(factory);

    ReplayGainScanner::TrackResult r;
    std::string                    err;
    const auto st = scanner.addTrack("fail", noCancel, &r, &err);

    CHECK(st == ReplayGainScanner::Status::OpenFailed);
    CHECK(!err.empty());

    ReplayGainScanner::AlbumResult album;
    CHECK(scanner.albumResult(&album) == false);
}

// The sample peak of a 0.5-amplitude sine is 0.5, and the track is measurable.
void testSamplePeak() {
    SyntheticFactory  factory;
    ReplayGainScanner scanner(factory);

    ReplayGainScanner::TrackResult r;
    std::string                    err;
    const auto st = scanner.addTrack(sineSpec(0.5), noCancel, &r, &err);

    CHECK(st == ReplayGainScanner::Status::Ok);
    CHECK(r.measurable == true);
    CHECK(std::fabs(r.peak - 0.5) < 1e-3);
}

// Halving the amplitude (exactly -6.02 dB quieter) must raise the track gain by
// about 6.02 dB. This is the K-weighting- and calibration-independent check.
void testLevelRelativeGain() {
    SyntheticFactory  factory;
    ReplayGainScanner scanner(factory);

    ReplayGainScanner::TrackResult loud;
    ReplayGainScanner::TrackResult quiet;
    std::string                    err;

    CHECK(scanner.addTrack(sineSpec(0.5), noCancel, &loud, &err) ==
          ReplayGainScanner::Status::Ok);
    CHECK(scanner.addTrack(sineSpec(0.25), noCancel, &quiet, &err) ==
          ReplayGainScanner::Status::Ok);

    CHECK(loud.measurable && quiet.measurable);
    const double delta = quiet.gainDb - loud.gainDb;
    CHECK(std::fabs(delta - 6.02) < 0.2);  // half level -> ~+6.02 dB gain
}

// A single absolute sanity band: a near-half-scale 1 kHz sine lands in a plausible
// gain range. Wide on purpose; it only has to catch a sign flip or a 10x error.
void testAbsoluteGainBand() {
    SyntheticFactory  factory;
    ReplayGainScanner scanner(factory);

    ReplayGainScanner::TrackResult r;
    std::string                    err;
    CHECK(scanner.addTrack(sineSpec(0.5), noCancel, &r, &err) ==
          ReplayGainScanner::Status::Ok);

    CHECK(r.measurable == true);
    CHECK(r.gainDb > -14.0 && r.gainDb < -8.0);
}

// An album of a loud and a moderately quieter track: combined gain falls strictly
// between the two members', and the album peak is the louder track's peak. The
// level gap is kept to 6 dB on purpose: BS.1770 integrated loudness applies a
// relative gate that drops blocks more than 10 LU below the surviving mean, so a
// much quieter track (say 20 dB down) would be gated out of the album integration
// entirely and the album gain would collapse onto the loud track's, which is
// correct ReplayGain behavior but not a "strictly between" case. At 6 dB both
// tracks stay inside the gate and genuinely combine.
void testAlbumCombineBetween() {
    SyntheticFactory  factory;
    ReplayGainScanner scanner(factory);

    ReplayGainScanner::TrackResult loud;
    ReplayGainScanner::TrackResult quiet;
    std::string                    err;

    CHECK(scanner.addTrack(sineSpec(0.5), noCancel, &loud, &err) ==
          ReplayGainScanner::Status::Ok);
    CHECK(scanner.addTrack(sineSpec(0.25), noCancel, &quiet, &err) ==
          ReplayGainScanner::Status::Ok);

    ReplayGainScanner::AlbumResult album;
    CHECK(scanner.albumResult(&album) == true);
    CHECK(album.measurable == true);

    // The loud track is louder, so it carries the lower (more negative) gain; the
    // album sits between, and its peak is the loud track's 0.5.
    CHECK(album.gainDb > loud.gainDb);
    CHECK(album.gainDb < quiet.gainDb);
    CHECK(std::fabs(album.peak - 0.5) < 1e-3);
}

// Digital silence is unmeasurable: Ok status, measurable false, zero gain and
// peak, and it forms no album on its own.
void testSilenceUnmeasurable() {
    SyntheticFactory  factory;
    ReplayGainScanner scanner(factory);

    ReplayGainScanner::TrackResult r;
    std::string                    err;
    const auto st = scanner.addTrack("silence:44100:2:132300", noCancel, &r, &err);

    CHECK(st == ReplayGainScanner::Status::Ok);
    CHECK(r.measurable == false);
    CHECK(r.gainDb == 0.0);
    CHECK(r.peak == 0.0);

    ReplayGainScanner::AlbumResult album;
    CHECK(scanner.albumResult(&album) == false);  // no measurable track
}

// A silent track mixed into an album is excluded from the loudness combine, so the
// album gain matches scanning the lone real track on its own.
void testSilenceExcludedFromAlbum() {
    SyntheticFactory factory;

    // The real track's gain, measured alone.
    ReplayGainScanner              solo(factory);
    ReplayGainScanner::TrackResult soloTrack;
    std::string                    err;
    CHECK(solo.addTrack(sineSpec(0.5), noCancel, &soloTrack, &err) ==
          ReplayGainScanner::Status::Ok);

    // The same real track plus a silent one, combined as an album.
    ReplayGainScanner mixed(factory);
    ReplayGainScanner::TrackResult discard;
    CHECK(mixed.addTrack("silence:44100:2:132300", noCancel, &discard, &err) ==
          ReplayGainScanner::Status::Ok);
    CHECK(mixed.addTrack(sineSpec(0.5), noCancel, &discard, &err) ==
          ReplayGainScanner::Status::Ok);

    ReplayGainScanner::AlbumResult album;
    CHECK(mixed.albumResult(&album) == true);
    CHECK(album.measurable == true);
    CHECK(std::fabs(album.gainDb - soloTrack.gainDb) < 0.05);
}

// A cancel during decode returns Canceled and retains nothing; a later normal scan
// on the same instance still works and is retained.
void testCancelDiscardsTrack() {
    SyntheticFactory  factory;
    ReplayGainScanner scanner(factory);

    int        calls    = 0;
    const auto cancelAt = [&calls](double) -> bool {
        ++calls;
        return calls < 2;  // allow the first chunk, abort on the second
    };

    ReplayGainScanner::TrackResult r;
    std::string                    err;
    const auto st = scanner.addTrack(sineSpec(0.5), cancelAt, &r, &err);
    CHECK(st == ReplayGainScanner::Status::Canceled);

    // Nothing retained, so no album yet.
    ReplayGainScanner::AlbumResult album;
    CHECK(scanner.albumResult(&album) == false);

    // The scanner is still usable for a real scan afterward.
    ReplayGainScanner::TrackResult good;
    CHECK(scanner.addTrack(sineSpec(0.5), noCancel, &good, &err) ==
          ReplayGainScanner::Status::Ok);
    CHECK(good.measurable == true);
    CHECK(scanner.albumResult(&album) == true);
}

// reset clears retained tracks so a reused scanner starts a fresh album.
void testResetClearsBatch() {
    SyntheticFactory  factory;
    ReplayGainScanner scanner(factory);

    ReplayGainScanner::TrackResult r;
    std::string                    err;
    CHECK(scanner.addTrack(sineSpec(0.5), noCancel, &r, &err) ==
          ReplayGainScanner::Status::Ok);

    ReplayGainScanner::AlbumResult album;
    CHECK(scanner.albumResult(&album) == true);

    scanner.reset();
    CHECK(scanner.albumResult(&album) == false);  // empty again
}

// The weight of 1.41, in dB, that BS.1770 gives the surround speakers.
double surroundDb() { return 10.0 * std::log10(1.41); }

// The mono tone every weight is read against: one channel, counted once.
double monoToneLufs() {
    const ReplayGainScanner::TrackResult r = scanTone(unmasked(1), {kToneLevel});
    CHECK(r.measurable);
    return r.integratedLufs;
}

// Each layout's speakers carry their own BS.1770 weights, whatever their index.
void testSpeakerWeights() {
    using P           = ChannelPosition;
    const double mono = monoToneLufs();
    const auto   none = std::nullopt;

    // The LFE is left out, with or without a center channel before it.
    expectWeight("2.1", layoutOf({P::FrontLeft, P::FrontRight, P::Lfe}), P::Lfe,
                 none, mono);
    expectWeight("3.1",
                 layoutOf({P::FrontLeft, P::FrontRight, P::FrontCenter, P::Lfe}),
                 P::Lfe, none, mono);

    // A back center weighs 1.0, as the front does.
    expectWeight(
        "4.0",
        layoutOf({P::FrontLeft, P::FrontRight, P::FrontCenter, P::BackCenter}),
        P::BackCenter, 0.0, mono);

    // In 7.1 the side pair carries the surround weight, and the back pair behind
    // it weighs 1.0.
    expectWeight("7.1", unmasked(8), P::SideLeft, surroundDb(), mono);
    expectWeight("7.1", unmasked(8), P::BackLeft, 0.0, mono);

    // With no back pair, the side pair is the surround pair.
    expectWeight("5.1(side)",
                 layoutOf({P::FrontLeft, P::FrontRight, P::FrontCenter, P::Lfe,
                           P::SideLeft, P::SideRight}),
                 P::SideLeft, surroundDb(), mono);
}

// Every speaker a mask can name, in one stream: the LFE is left out, the side
// pair carries the surround weight, and every other speaker weighs 1.0, the back
// pair included since a side pair is present.
void testEverySpeakerWeight() {
    using P                 = ChannelPosition;
    const double      mono  = monoToneLufs();
    const AudioFormat every{.sampleRate  = kToneRate,
                            .channels    = rawform::audio::kMaxPositionedChannels,
                            .channelMask = rawform::audio::kNamedChannelMask};
    for (const ChannelPosition p : channelPositionsFor(every)) {
        std::optional<double> want = 0.0;
        if (p == P::Lfe) {
            want = std::nullopt;
        } else if (p == P::SideLeft || p == P::SideRight) {
            want = surroundDb();
        }
        expectWeight("18 speakers", every, p, want, mono);
    }
}

// The layouts libebur128's default map already weighs right measure exactly as
// on that map: mono to 5.1 in default order.
void testDefaultMapLayoutsExact() {
    for (std::uint16_t channels = 1; channels <= 6; ++channels) {
        expectSameAsByIndex(unmasked(channels));
    }
}

// A stream with no positions weighs every channel at 1.0, whatever its index:
// beyond 8 channels with no mask, beyond the 18 channels a mask can name, and
// with a mask that does not name every channel. That mask is ignored, so the
// channel it would call the LFE counts too. libebur128 measures at most 64
// channels, and the last of them counts as the first does.
void testUnpositionedWeights() {
    using P           = ChannelPosition;
    const double mono = monoToneLufs();
    for (const std::uint16_t channels :
         std::initializer_list<std::uint16_t>{10, 18, 24}) {
        const AudioFormat fmt   = unmasked(channels);
        const std::string label = std::to_string(channels) + " channels, no mask";
        for (std::size_t c = 0; c < channels; ++c) {
            expectWeightAt(label, fmt, c, 0.0, mono);
        }
    }

    const std::uint32_t mask51 = layoutOf({P::FrontLeft, P::FrontRight, P::FrontCenter,
                                           P::Lfe, P::BackLeft, P::BackRight})
                                     .channelMask;
    const AudioFormat partial{
        .sampleRate = kToneRate, .channels = 12, .channelMask = mask51};
    expectWeightAt("12 channels, 5.1 mask", partial, 3, 0.0, mono);

    expectWeightAt("64 channels, no mask", unmasked(64), 63, 0.0, mono);
}

}  // namespace

int main() {
    testOpenFailedReported();
    testSamplePeak();
    testLevelRelativeGain();
    testAbsoluteGainBand();
    testAlbumCombineBetween();
    testSilenceUnmeasurable();
    testSilenceExcludedFromAlbum();
    testCancelDiscardsTrack();
    testResetClearsBatch();
    testSpeakerWeights();
    testEverySpeakerWeight();
    testDefaultMapLayoutsExact();
    testUnpositionedWeights();

    if (g_failures == 0) {
        std::puts("ReplayGainScannerTest: all checks passed");
        return 0;
    }
    std::fprintf(stderr, "ReplayGainScannerTest: %d check(s) failed\n",
                 g_failures);
    return 1;
}
