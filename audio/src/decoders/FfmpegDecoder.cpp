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

// FfmpegDecoder.cpp
//
// FFmpeg implementation of the IDecoder contract, the terminal fallback.
// Everything that touches a libav* header is confined to this translation unit:
// the format context, the codec context, the resampler, the reusable frame and
// packet, and the send/receive pump all live here, so the static library links
// the four FFmpeg targets privately while the header stays free of the
// dependency. The whole file is compiled only when RAWFORM_HAVE_FFMPEG == 1; the
// build leaves it out entirely otherwise (see CMakeLists.txt), so a native-only
// build never references a libav* symbol.
//
// Two design problems this file solves, both already familiar from the other
// decoders:
//
//   1. Push-shaped output bridged to a pull contract. avcodec_receive_frame
//      hands back one decoded AVFrame at a time, its length chosen by the codec,
//      while IDecoder::read() asks for exactly N frames. The bridge is the same
//      staging buffer FlacDecoder uses: read() drains what is staged, and when it
//      runs dry it pumps one more decoded frame, converts it to interleaved
//      float32, and appends it. The "fill fully, short only at EOS, 0 == EOS"
//      rule falls out of that loop unchanged.
//
//   2. Many native sample formats bridged to our one canonical format. FFmpeg
//      decoders emit planar or packed samples in s16/s32/fltp/dbl and so on.
//      libswresample converts each frame to PACKED float32. It is configured to
//      convert the sample format and the planar/packed arrangement only: the
//      output rate is pinned equal to the input rate (never resampled) and the
//      output layout is pinned equal to the input layout (never downmixed), so
//      the bit-perfect, native-rate, native-channel invariant holds exactly as
//      for sndfile, FLAC, and mpg123. With equal in/out rates and a packed-float
//      target, swresample runs one-to-one with zero internal delay, which keeps
//      the frame-count math exact and means there is no resampler tail to drain.
//      The source's speakers travel in AudioFormat::channelMask (sourceOrderOf
//      below), so a sink declares each channel where the source put it rather
//      than where the default order for the count would. The channels keep the
//      source's order, except that a custom order is moved to ascending speaker
//      order once converted: a copy of each sample to its speaker's place,
//      never a remix. A later frame that lists the declared speakers in another
//      order is moved to the declared order the same way.
//
// Seek mirrors FlacDecoder's shape: a raw seek lands at or before the target, we
// flush the decoder, then decode-and-discard forward to the exact target frame
// and front-trim the landing block so read() resumes at `frame`. Position is
// frame-accurate; it is NOT bit-exact for lossy codecs, because inter-frame
// filter state differs across the seek boundary (the same caveat libmpg123 has).
//
// Damage. A packet the codec refuses with AVERROR_INVALIDDATA is one corrupt
// packet, not a broken stream: it is dropped, counted in recoveredErrors(), and
// the pump moves to the next one, so a damaged file plays to its end with a
// dropout where the damage is. A decoded frame whose channel count disagrees
// with the stream's (a mid-stream parameter change the staging math cannot
// absorb) is dropped the same way, and so is one whose layout names other
// speakers at the same count, since a track's declared format cannot change
// while it plays. Anything else negative from the demuxer or the codec is a
// stream the pump cannot continue, which ends the track with the libav* message
// in lastError().

#include "decoders/FfmpegDecoder.h"

#include "ChannelPositions.h"
#include "LiveBitrateMeter.h"
#include "rawform/audio/Types.h"

// The exact-duration helper for index-less raw streams (raw AC3/DTS/ADTS) was
// lifted out of this file so the metadata probe and the decoder compute the same
// length and cannot drift. It is a PRIVATE engine header that pulls the libav*
// headers it needs itself; including it here is safe because this whole TU is
// already inside the RAWFORM_HAVE_FFMPEG guard.
#include "decoders/FfmpegDuration.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/mathematics.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace rawform::audio {

namespace {

// ---------------------------------------------------------------------------
// Process-wide log quieting. FFmpeg writes warnings and progress chatter to
// stderr by default ("Estimating duration from bitrate" and similar), which
// would scribble over the CLI status line and the test output. We drop the level
// to ERROR once, the same once-only process global pattern Mpg123Decoder uses for
// mpg123_init: genuine errors still surface, the noise does not. No registration
// call is needed on modern FFmpeg (av_register_all was removed in 4.0), so this
// is the only global the decoder touches.
void quietFfmpegLogOnce() {
    static std::once_flag once;
    std::call_once(once, [] { av_log_set_level(AV_LOG_ERROR); });
}

// Human-readable libav* error string for the open-path diagnostics.
std::string avErr(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(code, buf, sizeof(buf));
    return buf;
}

// Map an AVCodecID to our descriptive Codec tag. The named families are the ones
// the status line knows how to label; everything else is Other (it still plays,
// the label is just generic). FLAC and MP3 map back to the existing entries so a
// build that for some reason decodes one through FFmpeg still reports it
// truthfully rather than as Other; in a normal build the native cascade catches
// those long before FFmpeg is reached.
Codec mapCodec(AVCodecID id) {
    switch (id) {
        case AV_CODEC_ID_AAC:
        case AV_CODEC_ID_AAC_LATM:   return Codec::Aac;
        case AV_CODEC_ID_AC3:
        case AV_CODEC_ID_EAC3:       return Codec::Ac3;
        case AV_CODEC_ID_DTS:        return Codec::Dts;
        case AV_CODEC_ID_OPUS:       return Codec::Opus;
        case AV_CODEC_ID_VORBIS:     return Codec::Vorbis;
        case AV_CODEC_ID_ALAC:       return Codec::Alac;
        case AV_CODEC_ID_WMAV1:
        case AV_CODEC_ID_WMAV2:
        case AV_CODEC_ID_WMAPRO:
        case AV_CODEC_ID_WMALOSSLESS:
        case AV_CODEC_ID_WMAVOICE:   return Codec::Wma;
        case AV_CODEC_ID_FLAC:       return Codec::Flac;
        case AV_CODEC_ID_MP1:
        case AV_CODEC_ID_MP2:
        case AV_CODEC_ID_MP3:        return Codec::Mp3;
        default:                     return Codec::Other;
    }
}

// FFmpeg's speaker bits are the WAVEFORMATEXTENSIBLE bits AudioFormat::channelMask
// uses, so a native-order layout's mask carries over as it is.
static_assert(AV_CH_FRONT_LEFT == channelBit(ChannelPosition::FrontLeft));
static_assert(AV_CH_FRONT_RIGHT == channelBit(ChannelPosition::FrontRight));
static_assert(AV_CH_FRONT_CENTER == channelBit(ChannelPosition::FrontCenter));
static_assert(AV_CH_LOW_FREQUENCY == channelBit(ChannelPosition::Lfe));
static_assert(AV_CH_BACK_LEFT == channelBit(ChannelPosition::BackLeft));
static_assert(AV_CH_BACK_RIGHT == channelBit(ChannelPosition::BackRight));
static_assert(AV_CH_BACK_CENTER == channelBit(ChannelPosition::BackCenter));
static_assert(AV_CH_SIDE_LEFT == channelBit(ChannelPosition::SideLeft));
static_assert(AV_CH_SIDE_RIGHT == channelBit(ChannelPosition::SideRight));
static_assert(AV_CH_FRONT_LEFT_OF_CENTER ==
              channelBit(ChannelPosition::FrontLeftOfCenter));
static_assert(AV_CH_FRONT_RIGHT_OF_CENTER ==
              channelBit(ChannelPosition::FrontRightOfCenter));
static_assert(AV_CH_TOP_CENTER == channelBit(ChannelPosition::TopCenter));
static_assert(AV_CH_TOP_FRONT_LEFT == channelBit(ChannelPosition::TopFrontLeft));
static_assert(AV_CH_TOP_FRONT_CENTER == channelBit(ChannelPosition::TopFrontCenter));
static_assert(AV_CH_TOP_FRONT_RIGHT == channelBit(ChannelPosition::TopFrontRight));
static_assert(AV_CH_TOP_BACK_LEFT == channelBit(ChannelPosition::TopBackLeft));
static_assert(AV_CH_TOP_BACK_CENTER == channelBit(ChannelPosition::TopBackCenter));
static_assert(AV_CH_TOP_BACK_RIGHT == channelBit(ChannelPosition::TopBackRight));

// The source's speakers, for AudioFormat::channelMask, and the reorder that
// brings its channels to ascending bit order, the order a mask describes
// (ChannelPositions.h). In FFmpeg's native order the channels already come in
// ascending bit order and the resampler keeps it, so the layout's mask goes to
// sourceChannelMask, the rule every decoder shares: 0 when the speakers are the
// default order for the channel count (so such a track still joins a native
// decoder's stream gaplessly), and 0 for more channels than the table covers or
// a speaker it cannot name. A custom order names one speaker per channel in any
// order, as a CAF or MOV channel layout can; channelOrderFor takes the same
// rule and works out the reorder. An unspecified or ambisonic order gets no
// mask and no reorder, and keeps the default order's positions.
ChannelOrder sourceOrderOf(const AVChannelLayout& layout) {
    // The range test comes before the narrowing cast, not after it.
    if (layout.nb_channels < 0 || layout.nb_channels > kMaxPositionedChannels) {
        return {};
    }
    const auto count = static_cast<std::size_t>(layout.nb_channels);
    if (layout.order == AV_CHANNEL_ORDER_NATIVE) {
        return ChannelOrder{
            .mask = sourceChannelMask(layout.u.mask, static_cast<std::uint16_t>(count))};
    }
    if (layout.order == AV_CHANNEL_ORDER_CUSTOM && layout.u.map != nullptr) {
        // A channel id below 64 is its native bit's index; anything else
        // (unused, unknown, ambisonic) has no bit and leaves the layout unnamed.
        std::array<std::uint64_t, kMaxPositionedChannels> speakers{};
        for (std::size_t c = 0; c < count; ++c) {
            const int id = layout.u.map[c].id;
            speakers[c] = id >= 0 && id < 64 ? std::uint64_t{1} << id : 0;
        }
        return channelOrderFor(std::span<const std::uint64_t>(speakers.data(), count));
    }
    return {};
}

// Container bit depth for the status line, following the engine rule: a real
// depth for lossless codecs, 0 for lossy ones (there is no meaningful PCM
// container depth behind a lossy stream). We ask FFmpeg's own codec descriptor
// whether the codec is lossless and not lossy, then read the raw sample depth;
// this generalizes ALAC and WMA Lossless without enumerating them by hand, and
// returns 0 for every lossy family.
std::uint16_t losslessDepth(AVCodecID id, const AVCodecParameters* par) {
    const AVCodecDescriptor* desc = avcodec_descriptor_get(id);
    const bool lossless = desc != nullptr &&
                          (desc->props & AV_CODEC_PROP_LOSSLESS) != 0 &&
                          (desc->props & AV_CODEC_PROP_LOSSY) == 0;
    if (!lossless) {
        return 0;
    }
    int bits = par->bits_per_raw_sample;
    if (bits <= 0) {
        bits = par->bits_per_coded_sample;
    }
    return bits > 0 ? static_cast<std::uint16_t>(bits) : 0;
}

// The exact-duration demux scan (scanExactFrames) lives in
// decoders/FfmpegDuration.h as detail::scanExactFrames, shared with the
// metadata probe so both compute identical lengths for raw AC3/DTS. The call
// site below uses the detail:: name.

// The gapless counts Apple's encoder writes into an iTunSMPB tag in place of an
// edit list, in frames.
struct ItunSmpb {
    std::uint64_t delay   = 0;
    std::uint64_t padding = 0;
    std::uint64_t length  = 0;
};

// The tag holds whitespace-separated hex fields: one reserved, then the delay, the
// padding and the source length. Fields past those are not needed. Anything that
// is not a hex field in one of the first four places fails the whole tag, so a
// mangled tag never trims a file.
[[nodiscard]] std::optional<ItunSmpb> parseItunSmpb(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n";
    std::array<std::uint64_t, 4> fields{};
    for (std::uint64_t& field : fields) {
        const std::size_t start = text.find_first_not_of(kSpace);
        if (start == std::string_view::npos) {
            return std::nullopt;
        }
        text.remove_prefix(start);
        const char* const last = text.data() + text.size();
        const auto [end, ec]   = std::from_chars(text.data(), last, field, 16);
        if (ec != std::errc{} ||
            (end != last && kSpace.find(*end) == std::string_view::npos)) {
            return std::nullopt;
        }
        text.remove_prefix(static_cast<std::size_t>(end - text.data()));
    }
    return ItunSmpb{.delay = fields[1], .padding = fields[2], .length = fields[3]};
}

}  // namespace

// ---------------------------------------------------------------------------
// The pimpl. Owns every FFmpeg object (freed in its destructor so FfmpegDecoder's
// own destructor stays the defaulted one), the staging buffer that bridges the
// variable frame size to read(), the error observers, and the facts cached at
// open time. Position is not tracked here: the engine owns the playhead, and
// seek() lands by decoding forward from the demuxer's own timestamps.
struct FfmpegDecoder::Impl {
    // ---- FFmpeg objects -----------------------------------------------------
    AVFormatContext* fmtCtx      = nullptr;
    AVCodecContext*  codecCtx    = nullptr;
    SwrContext*      swr         = nullptr;
    AVFrame*         frame       = nullptr;  // reused across receive calls
    AVPacket*        pkt         = nullptr;  // reused across read calls
    int              streamIndex = -1;
    AVRational       timeBase{0, 1};         // the audio stream's time base

    // The audio stream's start_time in stream time-base units, 0 when the
    // container reports none (AV_NOPTS_VALUE). Offset-timestamped containers
    // (transport streams, edit-listed MP4s, some Ogg chains) begin every pts at
    // this value rather than 0, so seek() must ADD it when rescaling a sample
    // index into pts space and SUBTRACT it when rescaling a frame's pts back to
    // a sample index; without both, every seek on such a container lands early
    // by exactly this many samples and the frame-accuracy contract silently
    // breaks. Music-library files usually carry 0; the long tail is where it
    // bites. Cached at open; duration math is untouched (st->duration is a span,
    // not a position).
    std::int64_t     startTime = 0;

    // ---- facts cached once at open -----------------------------------------
    AudioFormat   audioFormat{};
    SourceInfo    src{};
    std::uint64_t total    = 0;     // frames, 0 == unknown (or estimate, lossy)
    unsigned      channels = 0;     // cached for the interleave math
    ChannelOrder  order{};          // a custom order's reorder, applied in staging
    bool          seekable_ = false;

    // capAtTotal: total is the container's exact statement of the length (see
    // open()), so read() delivers nothing past it. position: the frame the next
    // read() hands back, kept by read() and set by a successful seek().
    bool          capAtTotal = false;
    std::uint64_t position   = 0;

    // A frame's layout against the one open() declared, worked out once per
    // change of layout rather than per frame: seenLayout is the last layout met,
    // frameOrder the reorder its frames take, and dropFrames whether they name
    // other speakers than the declared ones.
    AVChannelLayout declaredLayout{};
    AVChannelLayout seenLayout{};
    ChannelOrder    frameOrder{};
    bool            dropFrames = false;

    // ---- decode/pull state --------------------------------------------------
    // staging holds interleaved float32 produced by the converter but not yet
    // handed to read(); stagePos is the read cursor in FLOATS from the front,
    // exactly the FlacDecoder layout.
    std::vector<float> staging;
    std::size_t        stagePos = 0;

    bool swrReady  = false;  // resampler configured from the first decoded frame
    bool eof       = false;  // decoder fully drained (receive returned EOF)
    bool draining  = false;  // the NULL flush packet has been sent

    // Error observers. lastError is set where the pump gives up on the stream
    // (and cleared by a successful seek, a fresh start); recovered counts the
    // packets and frames dropped while decoding continued.
    std::string   lastError;
    std::uint64_t recovered = 0;

    // Give up on the stream: record the reason (first one wins) and mark the
    // decoder drained so read() returns short from here on.
    void fail(const std::string& reason) {
        if (lastError.empty()) {
            lastError = reason;
        }
        eof = true;
    }

    // True when pkt still holds a packet the codec refused with
    // AVERROR(EAGAIN); supplyPacket re-sends it before reading further, so a
    // refused packet is never dropped. Cleared on acceptance, on hard send
    // failure, and on seek (a retained packet is stale after the flush).
    bool resend    = false;
    bool forcedEos = false;  // positioned exactly at the end by a prior seek

    // Live VBR bitrate. Fed in read() from the compressed bytes
    // accumulated per packet (see pendingBytes) paired with the decoded frame's
    // sample count; read back by currentBitrateKbps(). Engine-thread only, like
    // every other field here, so it needs no synchronization.
    LiveBitrateMeter meter;

    // Compressed bytes consumed since the last meter push. supplyPacket()
    // accumulates pkt->size here; read() pairs the total with the decoded frame's
    // sample count and pushes it, then clears it. Pairing bytes with the OUTPUT
    // sample count (always known) rather than pkt->duration makes the meter work
    // for codecs whose demuxer leaves packet durations unset (Vorbis, sometimes
    // Opus), which otherwise read 0.
    std::uint64_t pendingBytes = 0;

    // First-push guard for the meter. The decoder primes by buffering several
    // packets before it emits the first frame, so that frame's pendingBytes lumps
    // those packets together and reads as an inflated one-off spike. We discard
    // that first push after every reset (open and each seek) so the trailing
    // window fills with clean one-packet-per-frame samples instead, which removes
    // the visible startup swing on constant-rate streams (e.g. WMA). Set true once
    // the priming frame has been skipped.
    bool meterPrimed = false;

    // Re-seed the meter to the nominal and clear both the byte accumulator and the
    // priming guard. Used at open and at every seek so the live readout restarts
    // cleanly rather than blending across the discontinuity.
    void resetMeter() {
        meter.reset(src.bitrateKbps);
        pendingBytes = 0;
        meterPrimed  = false;
    }

    ~Impl() {
        if (swr)    { swr_free(&swr); }
        if (codecCtx) { avcodec_free_context(&codecCtx); }
        if (fmtCtx) { avformat_close_input(&fmtCtx); }
        if (frame)  { av_frame_free(&frame); }
        if (pkt)    { av_packet_free(&pkt); }
        av_channel_layout_uninit(&declaredLayout);
        av_channel_layout_uninit(&seenLayout);
    }

    void clearStaging() {
        staging.clear();
        stagePos = 0;
    }

    // Configure the resampler from the FIRST decoded frame, which is the
    // authoritative source of the actual sample format and layout (the codec
    // context holds what the stream analysis met last, while the frame is what
    // swr_convert will be fed, so we read its parameters to be exact). Output is
    // pinned to the input: same rate (no resample), same layout (no downmix),
    // packed float32 target. A frame that reports an unspecified channel order (some
    // raw AAC streams do) gets a default positional layout for its channel count,
    // which preserves the count without inventing a remix. Either way the
    // channels leave the resampler in the order they arrived; appendCurrentFrame
    // then moves a custom order's channels to the ascending order open()
    // described in audioFormat.channelMask.
    bool configureSwr() {
        // Zeroed, the unspecified layout: av_channel_layout_copy uninitializes
        // its destination first, which must therefore hold a valid layout.
        AVChannelLayout inLayout{};
        if (frame->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC ||
            frame->ch_layout.nb_channels == 0) {
            av_channel_layout_default(&inLayout, static_cast<int>(channels));
        } else {
            av_channel_layout_copy(&inLayout, &frame->ch_layout);
        }
        AVChannelLayout outLayout{};
        av_channel_layout_copy(&outLayout, &inLayout);  // never downmix

        const int rate = frame->sample_rate > 0
                             ? frame->sample_rate
                             : static_cast<int>(audioFormat.sampleRate);

        SwrContext* s = nullptr;
        const int rc  = swr_alloc_set_opts2(
            &s, &outLayout, AV_SAMPLE_FMT_FLT, rate,  // out: packed float, in rate
            &inLayout, static_cast<AVSampleFormat>(frame->format), rate,  // in
            0, nullptr);

        av_channel_layout_uninit(&inLayout);
        av_channel_layout_uninit(&outLayout);

        if (rc < 0 || s == nullptr) {
            return false;
        }
        if (swr_init(s) < 0) {
            swr_free(&s);
            return false;
        }
        swr      = s;
        swrReady = true;
        return true;
    }

    // Drive the send-packet / receive-frame state machine until ONE decoded
    // frame is available in `frame`, returning true. Returns false when the
    // stream is fully drained or an unrecoverable decode error occurs (both
    // surface to read() as a short read; lastError tells them apart). The
    // caller owns the frame on a true return and must unref it (directly, or
    // via appendCurrentFrame which leaves the unref to the caller).
    //
    // The loop receives first and only feeds a packet when the decoder reports
    // it is hungry (EAGAIN). Because a packet is sent only right after the
    // decoder said it had no output queued, a send-EAGAIN is nearly impossible
    // for audio codecs; supplyPacket still handles it by retaining the packet
    // for resend rather than unreffing it, so nothing is ever dropped. A
    // receive that reports invalid data (a codec that decodes on receive met a
    // corrupt packet) is counted and treated as hunger: the next packet goes
    // in; a wedged codec that refuses both ways is caught by supplyPacket's
    // double-refusal rule, so this cannot spin.
    bool receiveOneFrame() {
        if (eof) {
            return false;
        }
        for (;;) {
            const int r = avcodec_receive_frame(codecCtx, frame);
            if (r == 0) {
                return true;  // a frame is ready in `frame`
            }
            if (r == AVERROR_EOF) {
                eof = true;
                return false;
            }
            if (r == AVERROR_INVALIDDATA) {
                ++recovered;  // one bad packet's worth of output; feed the next
            } else if (r != AVERROR(EAGAIN)) {
                fail("decode failed: " + avErr(r));
                return false;
            }
            // The decoder needs input. Supply one packet, or enter drain.
            if (!supplyPacket()) {
                // Input exhausted and the flush packet has been sent; the next
                // receive will hand back the remaining frames and then EOF. Loop.
                if (eof) {
                    return false;
                }
            }
        }
    }

    // Read packets until one belongs to our stream and send it, skipping packets
    // from other streams (video, the attached-picture cover art, extra audio
    // tracks). On input EOF, send a single NULL packet to put the decoder in
    // drain mode and return false. Returns true once a packet was accepted (or
    // retained for resend, see below). The send return is checked: the
    // receive-first design in read() makes send-EAGAIN close to impossible for
    // audio codecs (the decoder is always drained before being fed), so the
    // EAGAIN arm is a correctness backstop rather than a hot path; a packet
    // refused as invalid data is dropped and counted (the next one may be
    // fine); any other negative return means a wedged or broken codec, which
    // ends the track with the reason recorded instead of looping against it.
    bool supplyPacket() {
        if (draining) {
            return false;  // flush packet already sent; nothing left to feed
        }
        for (;;) {
            if (!resend) {
                const int r = av_read_frame(fmtCtx, pkt);
                if (r < 0) {
                    if (r != AVERROR_EOF) {
                        // A demuxer failure short of the end: the remainder of
                        // the file is unreadable. Drain what the codec holds
                        // and record why the track ends here.
                        fail("demux failed: " + avErr(r));
                    }
                    avcodec_send_packet(codecCtx, nullptr);  // enter drain mode
                    draining = true;
                    return false;
                }
                if (pkt->stream_index != streamIndex) {
                    av_packet_unref(pkt);
                    continue;
                }
            }
            const int sent = avcodec_send_packet(codecCtx, pkt);
            if (sent == AVERROR(EAGAIN)) {
                if (resend) {
                    // A second consecutive refusal with an intervening receive
                    // that also came up empty (that is the only way read() calls
                    // here again) means both sides of the send/receive contract
                    // are refusing at once, which the API forbids. Treat the
                    // decoder as wedged rather than risk a livelock.
                    resend = false;
                    av_packet_unref(pkt);
                    avcodec_send_packet(codecCtx, nullptr);
                    draining = true;
                    return false;
                }
                // Decoder full: retain the packet (NOT unreffed) and re-send it
                // on the next call; the receive that follows drains a frame and
                // makes room. Nothing is dropped.
                resend = true;
                return true;
            }
            if (sent == AVERROR_INVALIDDATA) {
                // One corrupt packet. Drop it, count it, and read the next; the
                // codec context is intact and the stream goes on.
                ++recovered;
                resend = false;
                av_packet_unref(pkt);
                continue;
            }
            if (sent < 0) {
                // Hard send failure: the codec context is broken for this
                // stream. Flush what it may still hold and end the track with
                // the reason; read() drains the remainder and returns short,
                // and the engine reports and advances.
                fail("codec rejected the stream: " + avErr(sent));
                resend = false;
                av_packet_unref(pkt);
                avcodec_send_packet(codecCtx, nullptr);
                draining = true;
                return false;
            }
            // Accepted. Live VBR bitrate: accumulate this packet's compressed
            // size, AFTER acceptance so a packet that went around the retain
            // loop is counted exactly once. read() pairs the running total with
            // the decoded frame's sample count and pushes it to the meter, so the
            // figure does not depend on pkt->duration (which the Ogg/Vorbis
            // demuxer, and sometimes Opus, leaves at 0). Read before the unref
            // clears pkt's fields.
            resend = false;
            if (pkt->size > 0) {
                pendingBytes += static_cast<std::uint64_t>(pkt->size);
            }
            av_packet_unref(pkt);
            return true;
        }
    }

    // Declare layout as the stream's: the format open() reports, the reorder its
    // frames take, and the reference each frame's layout is held to. Should the
    // copy fail, the declared layout reads as unspecified and every frame plays
    // as it comes.
    void declareLayout(const AVChannelLayout& layout, std::uint32_t rate) {
        order      = sourceOrderOf(layout);
        frameOrder = order;
        if (av_channel_layout_copy(&declaredLayout, &layout) < 0) {
            av_channel_layout_uninit(&declaredLayout);
        }
        channels    = static_cast<unsigned>(layout.nb_channels);
        audioFormat = AudioFormat{.sampleRate  = rate,
                                  .channels    = static_cast<std::uint16_t>(channels),
                                  .channelMask = order.mask};
    }

    // What frames with this layout get, against the layout open() declared. The
    // declared reorder when the two match, or when either lists no speakers (an
    // unspecified order), since there is nothing to compare. The same speakers in
    // another order move to the declared order: the converter passes channels
    // through by index whatever its configured layout, so the move runs on its
    // output, a copy of each sample to its speaker's place. Other speakers, or more
    // channels than a ChannelOrder can move, cannot be declared mid-track, so their
    // frames are dropped and counted like a channel-count change.
    void judgeLayout(const AVChannelLayout& layout) {
        if (av_channel_layout_copy(&seenLayout, &layout) < 0) {
            av_channel_layout_uninit(&seenLayout);  // judged again on the next frame
        }
        frameOrder = order;
        dropFrames = false;
        if (layout.order == AV_CHANNEL_ORDER_UNSPEC ||
            declaredLayout.order == AV_CHANNEL_ORDER_UNSPEC ||
            av_channel_layout_compare(&layout, &declaredLayout) == 0) {
            return;
        }
        const auto count = static_cast<std::size_t>(layout.nb_channels);
        if (count > kMaxPositionedChannels) {
            dropFrames = true;
            return;
        }
        // Output channel i carries the declared speaker open() put there, so the
        // target is the declared layout with open()'s own reorder applied.
        std::array<AVChannel, kMaxPositionedChannels> source{};
        std::array<AVChannel, kMaxPositionedChannels> target{};
        for (std::size_t i = 0; i < count; ++i) {
            const auto declared = static_cast<unsigned>(order.reorder ? order.from[i] : i);
            source[i] = av_channel_layout_channel_from_index(&layout,
                                                             static_cast<unsigned>(i));
            target[i] = av_channel_layout_channel_from_index(&declaredLayout, declared);
        }
        const std::optional<ChannelOrder> moved =
            channelOrderBetween(std::span<const AVChannel>(source.data(), count),
                                std::span<const AVChannel>(target.data(), count));
        if (moved) {
            frameOrder = *moved;
        } else {
            dropFrames = true;
        }
    }

    // Convert the frame currently held in `frame` to packed float32 and append
    // it to staging. Returns false only on a conversion failure (the caller
    // ends the track). An empty frame appends nothing and is not an error, and
    // neither is a frame whose channel count disagrees with the stream's: the
    // staging math and the converter are sized for the stream's count, so such
    // a frame (a mid-stream parameter change, a dependent substream) is dropped
    // and counted rather than written past the staging buffer. A frame whose
    // layout names other speakers at the same count is dropped the same way
    // (judgeLayout). swr runs one-to-one here (equal in/out rate, packed-float
    // out), so the produced count equals nb_samples; we trim to the actual count
    // defensively. The staged frames then move to the order open() declared:
    // ascending speaker order for a custom-order source, and the declared
    // speakers' places for a frame that lists them in another order.
    bool appendCurrentFrame() {
        const int inSamples = frame->nb_samples;
        if (inSamples <= 0) {
            return true;
        }
        if (frame->ch_layout.nb_channels != static_cast<int>(channels)) {
            ++recovered;
            return true;
        }
        if (av_channel_layout_compare(&frame->ch_layout, &seenLayout) != 0) {
            judgeLayout(frame->ch_layout);
        }
        if (dropFrames) {
            ++recovered;
            return true;
        }
        if (!swrReady && !configureSwr()) {
            return false;
        }
        const std::size_t base = staging.size();
        staging.resize(base + static_cast<std::size_t>(inSamples) * channels);

        std::uint8_t* outPlanes[1] = {
            reinterpret_cast<std::uint8_t*>(staging.data() + base)};
        const int got = swr_convert(
            swr, outPlanes, inSamples,
            const_cast<const std::uint8_t**>(frame->extended_data), inSamples);
        if (got < 0) {
            staging.resize(base);
            return false;
        }
        staging.resize(base + static_cast<std::size_t>(got) * channels);
        reorderChannels(staging.data() + base, static_cast<std::size_t>(got),
                        frameOrder);
        return true;
    }
};

// ---------------------------------------------------------------------------
// Factory. Non-throwing: returns a fully-opened decoder or nullptr, never a
// half-open object. Opens the container, finds the best audio stream, opens its
// decoder, and caches every fact format()/sourceInfo()/totalFrames()/seekable()
// report, so all of them are valid before the first read(). It decodes the
// stream's first frame to learn the layout the stream starts with, which also
// configures the resampler from that frame; the frame waits in staging for the
// first read().
std::unique_ptr<IDecoder> FfmpegDecoder::open(const std::string& path,
                                              std::string* error) {
    quietFfmpegLogOnce();

    auto impl = std::make_unique<Impl>();

    int rc = avformat_open_input(&impl->fmtCtx, path.c_str(), nullptr, nullptr);
    if (rc < 0) {
        if (error) {
            *error = "ffmpeg could not open '" + path + "': " + avErr(rc);
        }
        return nullptr;  // fmtCtx left null by avformat_open_input on failure
    }

    rc = avformat_find_stream_info(impl->fmtCtx, nullptr);
    if (rc < 0) {
        if (error) {
            *error = "ffmpeg could not read stream info: " + avErr(rc);
        }
        return nullptr;
    }

    // Best audio stream, decoder chosen for us. AVMEDIA_TYPE_AUDIO skips video
    // and the attached-picture cover-art stream automatically.
    const AVCodec* codec = nullptr;
    const int      si =
        av_find_best_stream(impl->fmtCtx, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (si < 0 || codec == nullptr) {
        if (error) {
            *error = "ffmpeg found no decodable audio stream in '" + path + "'";
        }
        return nullptr;
    }
    impl->streamIndex      = si;
    AVStream* st           = impl->fmtCtx->streams[si];
    impl->timeBase         = st->time_base;
    // Pts origin for the seek math (see the Impl comment): 0 when unreported.
    impl->startTime =
        (st->start_time != AV_NOPTS_VALUE) ? st->start_time : 0;

    impl->codecCtx = avcodec_alloc_context3(codec);
    if (impl->codecCtx == nullptr) {
        if (error) {
            *error = "ffmpeg could not allocate a codec context";
        }
        return nullptr;
    }
    rc = avcodec_parameters_to_context(impl->codecCtx, st->codecpar);
    if (rc < 0) {
        if (error) {
            *error = "ffmpeg could not copy codec parameters: " + avErr(rc);
        }
        return nullptr;
    }
    rc = avcodec_open2(impl->codecCtx, codec, nullptr);
    if (rc < 0) {
        if (error) {
            *error = "ffmpeg could not open the decoder: " + avErr(rc);
        }
        return nullptr;
    }

    impl->frame = av_frame_alloc();
    impl->pkt   = av_packet_alloc();
    if (impl->frame == nullptr || impl->pkt == nullptr) {
        if (error) {
            *error = "ffmpeg could not allocate the frame/packet";
        }
        return nullptr;
    }

    // ---- native format -----------------------------------------------------
    const auto rate     = static_cast<std::uint32_t>(impl->codecCtx->sample_rate);
    const auto channels = static_cast<unsigned>(impl->codecCtx->ch_layout.nb_channels);
    if (rate == 0 || channels == 0) {
        if (error) {
            *error = "ffmpeg: audio stream reports no rate or channels";
        }
        return nullptr;
    }
    impl->declareLayout(impl->codecCtx->ch_layout, rate);

    // ---- length in frames --------------------------------------------------
    // Prefer the stream duration (in the stream time base); fall back to the
    // container duration (in AV_TIME_BASE). For a container with an authoritative
    // duration (.m4a, .ogg) this is exact. For an index-less raw stream (raw
    // ADTS-AAC, raw AC3/DTS) FFmpeg can only ESTIMATE it from the bitrate, which
    // is off by seconds (CBR comes out short, VBR long), so when that is the case
    // and the file is seekable we refine to an exact count with a demux-only scan
    // and rewind. For those streams read() and seek() still behave against the real
    // decoded EOF, so the refinement only improves the reported length and the seek
    // scale; an MP4 instead ends at its stated length (capAtTotal, below). An Ogg
    // Opus duration runs to the last granule, which counts the pre-skip that FFmpeg
    // trims from the first packet, so the total leaves the pre-skip out to match the
    // audio delivered and the seek scale. An MP4 from Apple's encoder has no edit
    // list: its stream duration counts the encoder delay and padding too, and its
    // iTunSMPB tag states the source length, which becomes the total. The tag is
    // taken only when its delay, padding and length add up to the stream duration:
    // that ignores a stale tag, and a file whose edit list already gives the source
    // length fails the sum, so nothing is trimmed twice. 0 means unknown.
    const AVInputFormat*   demuxer     = impl->fmtCtx->iformat;
    const std::string_view demuxerName = demuxer != nullptr && demuxer->name != nullptr
                                             ? std::string_view(demuxer->name)
                                             : std::string_view();
    std::uint64_t total      = 0;
    bool          fromStream = false;
    if (st->duration != AV_NOPTS_VALUE && st->duration > 0) {
        total = static_cast<std::uint64_t>(av_rescale_q(
            st->duration, st->time_base, AVRational{1, static_cast<int>(rate)}));
        fromStream = true;
    } else if (impl->fmtCtx->duration != AV_NOPTS_VALUE &&
               impl->fmtCtx->duration > 0) {
        const double seconds =
            static_cast<double>(impl->fmtCtx->duration) / AV_TIME_BASE;
        total = static_cast<std::uint64_t>(std::round(seconds * rate));
    }
    if (fromStream && demuxerName == "ogg" &&
        st->codecpar->codec_id == AV_CODEC_ID_OPUS && st->codecpar->initial_padding > 0) {
        const auto preSkip = static_cast<std::uint64_t>(st->codecpar->initial_padding);
        if (preSkip < total) {
            total -= preSkip;
        }
    }
    if (fromStream && demuxerName.starts_with("mov,")) {
        const AVDictionaryEntry* tag = av_dict_get(st->metadata, "iTunSMPB", nullptr, 0);
        if (tag == nullptr) {
            tag = av_dict_get(impl->fmtCtx->metadata, "iTunSMPB", nullptr, 0);
        }
        const std::optional<ItunSmpb> smpb = tag != nullptr && tag->value != nullptr
                                                 ? parseItunSmpb(tag->value)
                                                 : std::nullopt;
        // Subtracting, not adding, keeps the sum test free of overflow.
        if (smpb && smpb->length > 0 && smpb->delay <= total &&
            smpb->padding <= total - smpb->delay &&
            smpb->length == total - smpb->delay - smpb->padding) {
            total = smpb->length;
        }
    }

    // Seekability proxy (computed here because the refine below needs it): the I/O
    // context must be normally seekable AND we must have a usable duration to
    // rescale against. A container with no usable duration reports unseekable
    // rather than seeking coarsely; a per-call seek still returns false on its own
    // failure even when this is true.
    const bool pbSeekable = impl->fmtCtx->pb != nullptr &&
                            (impl->fmtCtx->pb->seekable & AVIO_SEEKABLE_NORMAL) != 0;
    impl->seekable_ = pbSeekable && total > 0;

    // Refine the estimate to an exact count for the bitrate-estimated raw case.
    if (impl->fmtCtx->duration_estimation_method == AVFMT_DURATION_FROM_BITRATE &&
        impl->seekable_) {
        const std::uint64_t exact = detail::scanExactFrames(impl->fmtCtx, si, rate);
        if (exact > 0) {
            total = exact;
        }
        // The scan ran the demuxer to EOF; rewind to the start so the first read()
        // begins at frame 0. A demuxer that cannot rewind (through either seek
        // entry point) would hand the first read() an EOF, so that is an open
        // failure, not a silently empty track. The codec is already open, so
        // flush it too.
        if (av_seek_frame(impl->fmtCtx, si, 0, AVSEEK_FLAG_BACKWARD) < 0 &&
            avformat_seek_file(impl->fmtCtx, si, INT64_MIN, 0, INT64_MAX, 0) < 0) {
            if (error) {
                *error = "ffmpeg could not rewind '" + path + "' after the duration scan";
            }
            return nullptr;
        }
        avcodec_flush_buffers(impl->codecCtx);
    }
    impl->total = total;

    // An MP4's total is the sample count its edit list states, or the source length
    // in Apple's iTunSMPB tag. FFmpeg trims the encoder delay at the start, from the
    // list or from the tag, but delivers the last codec frame whole, so a lossy
    // track runs on into the encoder's padding (up to a frame: 1024 samples for AAC)
    // and a gapless seam would play it as a short gap. Delivery stops at the stated
    // length there. Other containers keep the decoded end: their durations are
    // rounded (Matroska), estimated, or already trimmed by the demuxer (Ogg).
    const bool movDemuxer = demuxerName.starts_with("mov,");
    impl->capAtTotal = movDemuxer && fromStream && total > 0 &&
                       impl->fmtCtx->duration_estimation_method !=
                           AVFMT_DURATION_FROM_BITRATE;

    // ---- the layout the stream starts with ---------------------------------
    // The stream analysis decodes ahead and leaves the codec parameters at the
    // last layout it met, so a short stream whose layout changes would be
    // declared with its later part, and its start dropped as other speakers.
    // The first frame decides instead, whatever the file's length. It is staged,
    // so the first read() delivers it. A first frame with no channel order keeps
    // the analysis's layout; a stream that yields no frame keeps it too, and
    // read() reports why.
    if (impl->receiveOneFrame()) {
        const AVChannelLayout& first = impl->frame->ch_layout;
        if (first.order != AV_CHANNEL_ORDER_UNSPEC && first.nb_channels > 0) {
            impl->declareLayout(first, rate);
        }
        if (!impl->appendCurrentFrame()) {
            impl->fail("sample format conversion failed");
        }
        av_frame_unref(impl->frame);
    }

    // ---- descriptive facts -------------------------------------------------
    impl->src.codec         = mapCodec(codec->id);
    impl->src.decoder       = DecoderKind::Ffmpeg;
    impl->src.bitsPerSample = losslessDepth(codec->id, st->codecpar);
    std::int64_t br         = st->codecpar->bit_rate;
    if (br <= 0) {
        br = impl->fmtCtx->bit_rate;  // container average when the stream omits it
    }
    if (br <= 0 && impl->fmtCtx->pb != nullptr && total > 0) {
        // Last resort for raw streams that expose no bitrate at all (raw DTS is a
        // common one): the file-size over duration average, the same figure a tag
        // reader would compute. Uses the refined duration above, so it is accurate
        // for the very streams that needed the refinement.
        const std::int64_t sizeBytes = avio_size(impl->fmtCtx->pb);
        const double       seconds   =
            static_cast<double>(total) / static_cast<double>(rate);
        if (sizeBytes > 0 && seconds > 0.0) {
            br = static_cast<std::int64_t>(
                static_cast<double>(sizeBytes) * 8.0 / seconds);
        }
    }
    impl->src.bitrateKbps = br > 0 ? static_cast<std::uint32_t>(br / 1000) : 0;

    // Seed the live meter with the nominal so currentBitrateKbps() reads sensibly
    // before the first frame is measured, and arm the priming guard.
    impl->resetMeter();

    return std::unique_ptr<IDecoder>(new FfmpegDecoder(std::move(impl)));
}

FfmpegDecoder::FfmpegDecoder(std::unique_ptr<Impl> impl) noexcept
    : m_impl(std::move(impl)) {}

// Defaulted here, where Impl is complete, so ~Impl (which frees every FFmpeg
// object) is visible to the unique_ptr deleter.
FfmpegDecoder::~FfmpegDecoder() = default;

// ---------------------------------------------------------------------------
// Accessors: trivial reads of the facts cached at open time.
AudioFormat   FfmpegDecoder::format()      const { return m_impl->audioFormat; }
SourceInfo    FfmpegDecoder::sourceInfo()  const { return m_impl->src; }
std::uint64_t FfmpegDecoder::totalFrames() const { return m_impl->total; }
bool          FfmpegDecoder::seekable()    const { return m_impl->seekable_; }

// Live VBR bitrate: the meter's trailing-window average, fed from read().
std::uint32_t FfmpegDecoder::currentBitrateKbps() const {
    return m_impl->meter.value();
}

// Error observers: trivial reads of the state the pump keeps.
std::string   FfmpegDecoder::lastError()       const { return m_impl->lastError; }
std::uint64_t FfmpegDecoder::recoveredErrors() const noexcept {
    return m_impl->recovered;
}

// ---------------------------------------------------------------------------
// Decode. Drains the staging buffer first; when it runs dry, pumps one more
// decoded+converted frame and tries again. Honors "fill fully, short only at
// EOS, 0 == EOS": the loop ends only when the request is satisfied or the
// decoder reaches end of stream / an error with nothing left to hand back.
std::size_t FfmpegDecoder::read(float* dst, std::size_t frames) {
    if (m_impl->forcedEos) {
        return 0;  // positioned exactly at the end by a prior seek(totalFrames)
    }
    if (m_impl->capAtTotal) {
        // Past the stated length is encoder padding: the stream ends there, and a
        // request that reaches it comes back short, as at any other end.
        const std::uint64_t left = m_impl->position < m_impl->total
                                       ? m_impl->total - m_impl->position
                                       : 0;
        frames = static_cast<std::size_t>(std::min<std::uint64_t>(frames, left));
    }
    if (frames == 0) {
        return 0;
    }
    const std::size_t ch   = m_impl->channels;
    std::size_t       done = 0;

    while (done < frames) {
        // 1) Hand over whatever is already staged.
        if (m_impl->stagePos < m_impl->staging.size()) {
            const std::size_t availFloats = m_impl->staging.size() - m_impl->stagePos;
            const std::size_t availFrames = availFloats / ch;
            const std::size_t take        = std::min(frames - done, availFrames);
            const float* srcPtr = m_impl->staging.data() + m_impl->stagePos;
            float*       dstPtr = dst + done * ch;
            for (std::size_t i = 0; i < take * ch; ++i) {
                dstPtr[i] = srcPtr[i];
            }
            m_impl->stagePos += take * ch;
            done             += take;
            if (m_impl->stagePos >= m_impl->staging.size()) {
                m_impl->clearStaging();
            }
            continue;
        }

        // 2) Staging empty: decode one more frame, or stop at EOS.
        if (m_impl->eof) {
            break;
        }
        if (!m_impl->receiveOneFrame()) {
            break;  // EOF or error: receiveOneFrame set eof
        }
        const std::size_t before = m_impl->staging.size();
        const bool ok = m_impl->appendCurrentFrame();
        av_frame_unref(m_impl->frame);
        if (!ok) {
            m_impl->fail("sample format conversion failed");
            break;
        }
        // Pair the compressed bytes consumed for this frame (summed in
        // supplyPacket since the last push) with the audio it produced. The output
        // sample count is reliable for every codec, so this reads correctly even
        // when packet durations are absent. Pushing here (not in appendCurrentFrame)
        // keeps seek's decode-forward out of the meter; pendingBytes is cleared
        // across seeks so the first post-seek frame does not over-count.
        const std::size_t produced = (m_impl->staging.size() - before) / ch;
        if (produced > 0 && m_impl->pendingBytes > 0 &&
            m_impl->audioFormat.sampleRate > 0) {
            if (m_impl->meterPrimed) {
                const double seconds =
                    static_cast<double>(produced) / m_impl->audioFormat.sampleRate;
                m_impl->meter.push(
                    static_cast<double>(m_impl->pendingBytes) * 8.0, seconds);
            } else {
                // Discard this first frame after a reset: it carries the decoder's
                // priming packets lumped together and would spike the window.
                m_impl->meterPrimed = true;
            }
            m_impl->pendingBytes = 0;
        }
    }
    m_impl->position += done;
    return done;
}

// ---------------------------------------------------------------------------
// Seek to an absolute frame. A raw seek with the BACKWARD bias lands on a packet
// at or before the target; we flush the decoder, decode forward discarding whole
// frames that end before the target, then front-trim the landing frame so the
// next read() resumes exactly at `frame`. Frame-accurate, not bit-exact for
// lossy codecs (inter-frame filter state), the same caveat libmpg123 carries.
bool FfmpegDecoder::seek(std::uint64_t frame) {
    if (!m_impl->seekable_) {
        return false;
    }

    // Seek-to-end parity, mirroring FlacDecoder's forcedEos idiom. The contract
    // treats seek(totalFrames) as a valid "go to EOS"; strictly past the end is a
    // genuine failure. Because total is a container estimate for lossy formats,
    // this is the structural end position, not a bit-exact one.
    if (m_impl->total > 0 && frame >= m_impl->total) {
        m_impl->clearStaging();
        m_impl->resetMeter();  // at EOS, read the nominal; arm the priming guard
        if (frame == m_impl->total) {
            m_impl->forcedEos = true;
            m_impl->eof       = true;
            m_impl->position  = frame;
            return true;
        }
        m_impl->forcedEos = false;
        return false;
    }
    m_impl->forcedEos = false;
    // Every success below leaves the next read() at `frame`; a failure leaves the
    // position unspecified, as the contract allows.
    m_impl->position = frame;

    // Raw seek to the target timestamp: the target frame rescaled to the stream
    // time base, then offset by the stream's start_time so an offset-timestamped
    // container is addressed in its own pts space (see the Impl comment).
    // Biased to land at or before the target so we can decode forward to the
    // exact frame.
    const std::int64_t ts =
        m_impl->startTime +
        av_rescale_q(
            static_cast<std::int64_t>(frame),
            AVRational{1, static_cast<int>(m_impl->audioFormat.sampleRate)},
            m_impl->timeBase);
    if (av_seek_frame(m_impl->fmtCtx, m_impl->streamIndex, ts,
                      AVSEEK_FLAG_BACKWARD) < 0) {
        // Position is unspecified on a false return (the IDecoder contract allows
        // it); clear staging so a later seek starts clean.
        m_impl->clearStaging();
        return false;
    }

    avcodec_flush_buffers(m_impl->codecCtx);
    m_impl->clearStaging();
    m_impl->eof      = false;
    m_impl->draining = false;
    m_impl->lastError.clear();  // a successful seek is a fresh start for the stream
    // A packet retained for resend belongs to the pre-seek position; drop
    // it, or the first post-seek supply would feed stale compressed data into
    // the freshly flushed codec.
    if (m_impl->resend) {
        m_impl->resend = false;
        av_packet_unref(m_impl->pkt);
    }
    // Discard the pre-seek window so the live readout reflects the new position
    // rather than blending across the jump; also clears the byte accumulator and
    // re-arms the priming guard for the post-seek decode.
    m_impl->resetMeter();

    // Decode forward to the target. Each decoded frame carries a presentation
    // timestamp we rescale to an absolute sample index; a frame ending before the
    // target is discarded, the frame containing the target is converted and
    // front-trimmed. A frame with no usable timestamp is taken as the landing
    // frame at the requested position (the coarse fallback for streams that omit
    // timestamps); this is the lossy structural-accuracy case.
    for (;;) {
        if (!m_impl->receiveOneFrame()) {
            // Reached real EOF before the target: the estimate placed the target
            // past the true end. Position at the end and report success, the
            // structural seek-to-end behavior.
            m_impl->eof       = true;
            m_impl->forcedEos = true;
            return true;
        }

        const std::int64_t pts = m_impl->frame->best_effort_timestamp;
        const auto nb = static_cast<std::uint64_t>(m_impl->frame->nb_samples);

        std::uint64_t start;
        bool          haveStart = false;
        if (pts != AV_NOPTS_VALUE) {
            // Rebase the pts to sample-index space: subtract the stream's
            // start_time BEFORE rescaling, so an offset-timestamped container
            // compares in the same 0-based space as `frame`. The clamp
            // covers the pathological pts below start_time.
            const std::int64_t s = av_rescale_q(
                pts - m_impl->startTime, m_impl->timeBase,
                AVRational{1, static_cast<int>(m_impl->audioFormat.sampleRate)});
            start     = s < 0 ? 0 : static_cast<std::uint64_t>(s);
            haveStart = true;
        } else {
            start = frame;  // coarse: treat this frame as the landing frame
        }

        // Whole frame ends before the target: discard and keep decoding.
        if (haveStart && start + nb <= frame) {
            av_frame_unref(m_impl->frame);
            continue;
        }

        // This frame contains (or, for the no-timestamp case, is taken as) the
        // target. Convert it and front-trim to the requested sample.
        const bool ok = m_impl->appendCurrentFrame();
        av_frame_unref(m_impl->frame);
        if (!ok) {
            m_impl->fail("sample format conversion failed");
            return true;  // landed, but no audio could be produced; read() stops
        }
        const std::uint64_t skip = frame > start ? frame - start : 0;
        const std::size_t   skipFloats =
            static_cast<std::size_t>(skip) * m_impl->channels;
        m_impl->stagePos     = std::min(skipFloats, m_impl->staging.size());
        m_impl->pendingBytes = 0;  // decode-forward bytes are not a real read frame
        return true;
    }
}

}  // namespace rawform::audio
