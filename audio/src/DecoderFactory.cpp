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

// DecoderFactory.cpp
//
// The format dispatcher. It is the only file that knows about every concrete
// decoder at once; everything above it programs against IDecoderFactory and
// never sees a codec header.
//
// Dispatch policy, in full:
//
//   1. Sniff the leading bytes (primary signal). "fLaC" is FLAC; an MPEG
//      frame sync (0xFF Ex) is MP3; "RIFF"/"FORM"/".snd"/"caff" is a
//      libsndfile container; "OggS" is an Ogg container, and Ogg FLAC when its
//      first packet opens with the Ogg FLAC mapping header; the AC-3, DTS, ADTS,
//      and ASF sync words, and an ISO base media "ftyp" box at byte 4 (MP4,
//      M4A), are FFmpeg-only elementary streams or containers.
//      An "ID3" prefix is a tag, not a format: the sniff skips the ID3v2 tag
//      (its syncsafe size, plus the footer when flagged) and classifies the
//      bytes that follow it by the same rules, so an ID3-tagged ADTS or FLAC
//      routes as its content does; only a post-tag window that classifies as
//      nothing keeps the historical MP3 default. Anything else is unclassified.
//
//   2. The extension is a HINT, not a verdict: it reorders the candidate list so
//      the likely decoder is tried first, but it never decides alone.
//
//   3. A try-open cascade is the fallback: candidates are attempted in order and
//      the first that opens wins. This makes a wrong sniff self-correcting, for
//      instance an ID3-tagged file whose post-tag bytes classify as nothing
//      (sniffed MP3 by default) still opens as FLAC because FlacDecoder follows
//      Mpg123Decoder in the list.
//
//   4. The frozen-decoder rule is structural: when the file is FLAC or MP3,
//      libsndfile is removed from the candidate list entirely, so its own
//      optional FLAC/MP3 support can never shadow libFLAC or libmpg123. "FLAC or
//      MP3" is decided by content sniff always (Ogg FLAC included), and by a
//      .flac/.mp3/.mp2 extension UNLESS the content unmistakably says a sndfile
//      container or another Ogg stream (the two mislabel cases: a real WAV named
//      ".mp3" should still play through sndfile, because that is not libsndfile
//      decoding an MP3, and an Ogg Vorbis or Opus file named ".flac" is not FLAC
//      at all).
//
//   5. When nothing opens, return nullptr and report the most-likely decoder's
//      own error, so the user sees a relevant reason rather than the last
//      decoder's incidental one.
//
//   6. (Optional build.) FFmpeg is the terminal fallback, appended STRICTLY
//      LAST after all sniff/extension reordering, so the native reference
//      decoders are never shadowed and the common path never pays its open cost.
//      It is reached only when every native candidate has returned nullptr,
//      which is the long tail (AAC/M4A, AC3, DTS, Opus, ALAC, WMA, and so on).
//      It is never moved to front by the extension hint and never removed; it
//      simply catches the fall-through. The sniffed FFmpeg-only kinds (AC-3,
//      DTS, ADTS, ASF, ISO base media) get an EMPTY native list so FFmpeg is
//      reached directly; the unsniffed rest of the long tail (WavPack, APE,
//      Musepack, TTA) still meets the native decoders first. The whole FFmpeg
//      branch compiles out when RAWFORM_HAVE_FFMPEG is 0.
//
// An env-gated diagnostic (RAWFORM_DECODER_LOG set to anything) prints which
// decoder won for each opened path. It is silent by default and is the
// debug-log view of what SourceInfo.decoder (DecoderKind) records permanently:
// the deciding decoder's identity, most usefully a confirmation that FFmpeg
// never shadowed a native reference decoder (which the codec read-out alone
// cannot prove for FLAC/MP3, since FfmpegDecoder maps those families back onto
// the existing tags).

#include "DecoderFactory.h"

#include "decoders/FlacDecoder.h"
#include "decoders/Mpg123Decoder.h"
#include "decoders/SndfileDecoder.h"
#if RAWFORM_HAVE_FFMPEG
#include "decoders/FfmpegDecoder.h"
#endif

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>  // the ID3v2 syncsafe size
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace rawform::audio {

namespace {

// The decoders the cascade can try. Kept local to this file; the rest of the
// engine never names a concrete decoder. Ffmpeg is present only in an FFmpeg
// build and is always the terminal candidate (appended last below).
enum class Dec {
    Flac,
    Mp3,
    Sndfile,
#if RAWFORM_HAVE_FFMPEG
    Ffmpeg,
#endif
};

// What the leading bytes look like. Distinct from Dec because one sniff can map
// to several candidate decoders: "Sndfile" means "a container libsndfile reads".
// Ogg splits in two: "OggFlac" is FLAC in Ogg, which libFLAC opens through its
// Ogg entry point, and "Ogg" is any other Ogg stream (Vorbis, Opus), which routes
// only to libsndfile or FFmpeg, never to the FLAC or MP3 decoders.
enum class Sniff { Flac, OggFlac, Mp3, Ogg, Ac3, Dts, Wma, Adts, Mp4, Sndfile, Unknown };

// Enough for every signature below, the longest being Ogg FLAC's: a 27-byte page
// header, its segment table, then the 5-byte mapping header that opens the first
// packet.
constexpr std::size_t kSniffBytes = 64;

// Classify a window of leading bytes (the file head, or the first bytes after
// an ID3v2 tag). Pure: no I/O, so the ID3 re-sniff below can run it on a
// second window. Unknown means none of the signatures matched.
Sniff classifyBytes(const unsigned char* b, std::size_t n) {
    auto matchAt = [&](std::size_t off, const char* sig, std::size_t len) {
        if (n < off + len) {
            return false;
        }
        for (std::size_t i = 0; i < len; ++i) {
            if (b[off + i] != static_cast<unsigned char>(sig[i])) {
                return false;
            }
        }
        return true;
    };
    auto starts = [&](const char* sig, std::size_t len) {
        return matchAt(0, sig, len);
    };

    // Exact match on the first four bytes, for the binary sync words below.
    // Spelled as raw byte values rather than a string literal because the DTS
    // syncs contain embedded NULs and high bytes that are awkward (and easy to
    // get wrong) as escaped string constants.
    auto sync4 = [&](unsigned s0, unsigned s1, unsigned s2, unsigned s3) {
        return n >= 4 && b[0] == s0 && b[1] == s1 && b[2] == s2 && b[3] == s3;
    };

    if (starts("fLaC", 4)) {
        return Sniff::Flac;
    }
    // AC3 / E-AC3: the frame sync word 0x0B77, which a raw .ac3 leads with.
    if (n >= 2 && b[0] == 0x0B && b[1] == 0x77) {
        return Sniff::Ac3;
    }
    // DTS: the core sync word in its four byte orders (16- and 14-bit, big- and
    // little-endian), plus the DTS-HD extension-substream sync. Checked BEFORE the
    // MPEG-frame-sync test below so the 14-bit little-endian core (which begins
    // 0xFF 0x1F) can never be mistaken for an MPEG frame. Routing it here is also
    // what keeps a raw .dts away from Mpg123Decoder, whose permissive sync scan
    // otherwise false-positives on DTS payload bytes and opens the file as bogus
    // "MP3" (the same hazard the Ogg case guards against).
    if (sync4(0x7F, 0xFE, 0x80, 0x01) ||  // core, 16-bit big-endian
        sync4(0x1F, 0xFF, 0xE8, 0x00) ||  // core, 14-bit big-endian
        sync4(0xFE, 0x7F, 0x01, 0x80) ||  // core, 16-bit little-endian
        sync4(0xFF, 0x1F, 0x00, 0xE8) ||  // core, 14-bit little-endian
        sync4(0x64, 0x58, 0x20, 0x25)) {  // DTS-HD extension substream (EXSS)
        return Sniff::Dts;
    }
    // WMA / ASF: the 16-byte ASF_Header_Object GUID that opens every ASF file.
    // Routed to FFmpeg only, for the same reason as AC3/DTS: ASF is a structured
    // binary container the native decoders cannot read, and letting Mpg123Decoder
    // scan its payload risks the same MPEG frame-sync false positive.
    static const unsigned char kAsfGuid[16] = {
        0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
        0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
    if (n >= 16) {
        bool asf = true;
        for (int i = 0; i < 16; ++i) {
            if (b[i] != kAsfGuid[i]) {
                asf = false;
                break;
            }
        }
        if (asf) {
            return Sniff::Wma;
        }
    }
    // ADTS AAC: the 0xFFF syncword with the layer field 00, a reserved (invalid)
    // value in real MPEG audio, so this test and the MPEG frame-sync test below
    // are disjoint. Checked BEFORE the MPEG test because an ADTS header
    // also matches its looser (b[1] & 0xE0) == 0xE0 pattern and would otherwise
    // sniff as Mp3, handing a raw .aac to Mpg123Decoder, whose permissive resync
    // scan over AAC payload is the same false-positive hazard the DTS and Ogg
    // cases guard against.
    if (n >= 2 && b[0] == 0xFF && (b[1] & 0xF6) == 0xF0) {
        return Sniff::Adts;
    }
    if (n >= 2 && b[0] == 0xFF && (b[1] & 0xE0) == 0xE0) {
        return Sniff::Mp3;  // MPEG frame sync
    }
    if (starts("OggS", 4)) {
        // Ogg FLAC: the first packet opens with 0x7F "FLAC". Byte 26 of the page
        // header counts the segment-table bytes that follow it; the packet data
        // starts after them.
        if (n > 26) {
            const std::size_t packet = 27 + static_cast<std::size_t>(b[26]);
            if (n > packet && b[packet] == 0x7F && matchAt(packet + 1, "FLAC", 4)) {
                return Sniff::OggFlac;
            }
        }
        return Sniff::Ogg;  // any other Ogg stream (Vorbis, Opus); never MP3 or FLAC
    }
    if (starts("RIFF", 4) || starts("FORM", 4) || starts(".snd", 4) ||
        starts("caff", 4)) {
        return Sniff::Sndfile;
    }
    // ISO base media (MP4, M4A, M4B, 3GP, QuickTime with an ftyp box, HEIF): the
    // file opens with an ftyp box, a 4-byte size and then "ftyp". FFmpeg only,
    // for the same reason as AC3/DTS/ASF: libmpg123's resync scan can lock onto
    // a consistent false MPEG frame sync in the payload (a steady-tone AAC or
    // ALAC track does) and open the file as bogus "MP3". Every brand counts: no
    // native decoder reads any of them, and FFmpeg declines a brand it cannot
    // decode on its own. Tested last because it is the one signature that does
    // not start at byte 0; an ftyp box is far smaller than 16 MiB, so its size
    // puts 0x00 there, which no signature above starts with.
    if (matchAt(4, "ftyp", 4)) {
        return Sniff::Mp4;
    }
    return Sniff::Unknown;
}

// Reads the leading bytes and classifies them. A file that cannot be opened
// for reading sniffs as Unknown; the cascade then fails with each decoder's real
// open error, which is the right place for the diagnostic.
//
// An ID3v2 tag is skipped, not classified: the header is "ID3", two version
// bytes, a flags byte, and a 28-bit syncsafe size (four bytes, 7 bits each) of
// the tag body; bit 4 of the flags announces a 10-byte footer after the body.
// The bytes after the tag are classified by the same rules as an untagged
// head, so a tagged ADTS or FLAC routes as its content does instead of being
// handed to libmpg123 first, whose permissive resync would open it as bogus
// MP3. A post-tag window that classifies as nothing (or cannot be read, for a
// tag that claims more than the file holds) keeps the MP3 default an "ID3"
// prefix always had: that is what nearly every tagged file is, and the
// cascade's FLAC fallback still covers the rest.
Sniff sniffBytes(const std::string& path) {
    unsigned char b[kSniffBytes] = {0};
    std::size_t   n              = 0;
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return Sniff::Unknown;
    }
    f.read(reinterpret_cast<char*>(b), sizeof(b));
    n = static_cast<std::size_t>(f.gcount());

    if (n >= 10 && b[0] == 'I' && b[1] == 'D' && b[2] == '3') {
        std::uint32_t size = 0;
        for (int i = 6; i < 10; ++i) {
            size = (size << 7) | (b[i] & 0x7Fu);
        }
        const bool footer = (b[5] & 0x10u) != 0;
        const std::streamoff tagEnd = 10 + static_cast<std::streamoff>(size) +
                                      (footer ? 10 : 0);
        unsigned char after[kSniffBytes] = {0};
        f.clear();
        f.seekg(tagEnd, std::ios::beg);
        f.read(reinterpret_cast<char*>(after), sizeof(after));
        const auto  m    = static_cast<std::size_t>(f.gcount());  // 0 past EOF
        const Sniff past = classifyBytes(after, m);
        return past == Sniff::Unknown ? Sniff::Mp3 : past;
    }
    return classifyBytes(b, n);
}

// Lowercased file extension without the dot, or empty when there is none. Only
// the basename's last dot counts, so a directory like "my.music/song" with a
// dotless file name yields no extension.
std::string lowerExtension(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    const std::size_t dot   = path.find_last_of('.');
    if (dot == std::string::npos ||
        (slash != std::string::npos && dot < slash)) {
        return {};
    }
    std::string ext = path.substr(dot + 1);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext;
}

// Stable move-to-front: brings `d` to the head of `order` if present, preserving
// the relative order of everything else. Used to let the extension hint bias the
// cascade without discarding the sniff-derived ordering.
void moveToFront(std::vector<Dec>& order, Dec d) {
    const auto it = std::ranges::find(order, d);
    if (it != order.end()) {
        std::rotate(order.begin(), it, it + 1);
    }
}

// Human name of the concrete decoder behind a cascade slot, for the diagnostic.
// The switch is exhaustive over Dec in both builds (the Ffmpeg arm shares the
// enum's guard), so it stays -Wswitch clean.
const char* decoderName(Dec d) noexcept {
    switch (d) {
        case Dec::Flac:    return "FlacDecoder";
        case Dec::Mp3:     return "Mpg123Decoder";
        case Dec::Sndfile: return "SndfileDecoder";
#if RAWFORM_HAVE_FFMPEG
        case Dec::Ffmpeg:  return "FfmpegDecoder";
#endif
    }
    return "?";
}

// Optional routing diagnostic. Silent unless RAWFORM_DECODER_LOG is set in the
// environment, in which case it prints which decoder opened each path. This is
// the direct, unambiguous confirmation that a given file routed to the decoder
// it should have, in particular that a native format was NOT caught by the
// FFmpeg fallback. It runs only on the success path, only on a manual open, and
// never on the real-time thread, so the getenv probe per open is free.
void logDecoderChoice(const std::string& path, Dec d) {
    if (std::getenv("RAWFORM_DECODER_LOG") != nullptr) {
        std::fprintf(stderr, "[decoder] %s via %s\n", path.c_str(),
                     decoderName(d));
    }
}

}  // namespace

// ---------------------------------------------------------------------------
std::unique_ptr<IDecoder> DecoderFactory::open(const std::string& path,
                                               std::string*       error) {
    const Sniff       sniff = sniffBytes(path);
    const std::string ext   = lowerExtension(path);

    const bool extFlac = (ext == "flac");
    const bool extMp3  = (ext == "mp3" || ext == "mp2");

    // Base ordering from the sniff. Sndfile leads when the content is one of its
    // containers or is unclassified (it reads the widest range), otherwise the
    // sniffed codec leads.
    std::vector<Dec> order;
    switch (sniff) {
        case Sniff::Flac:    order = {Dec::Flac, Dec::Mp3, Dec::Sndfile}; break;
        case Sniff::Mp3:     order = {Dec::Mp3, Dec::Flac, Dec::Sndfile}; break;
        // FLAC in Ogg. libFLAC opens it through its Ogg entry point, and the
        // frozen-decoder rule below keeps libsndfile out, as for native FLAC.
        case Sniff::OggFlac: order = {Dec::Flac}; break;
        // Any other Ogg stream. The only valid native candidate is libsndfile
        // (the Vorbis/Opus it declines on an FFmpeg build fall through to
        // FFmpeg). The FLAC and MP3 decoders are deliberately excluded: such a
        // stream carries neither magic, and offering it to Mpg123Decoder risks a
        // frame-sync false positive (Opus packets can contain 0xFF 0xEx bytes
        // that libmpg123 mistakes for an MPEG frame, opening the file as bogus
        // "MP3"). So: Sndfile, then the terminal FFmpeg appended below, and
        // nothing else.
        case Sniff::Ogg:     order = {Dec::Sndfile}; break;
        // Raw AC3 / DTS / ADTS-AAC elementary stream, an ASF / WMA container, or
        // an ISO base media container (MP4, M4A, and the rest of the family).
        // No native decoder reads any of these, and offering them to
        // Mpg123Decoder triggers a frame-sync false positive (it opens as bogus
        // "MP3" and the cascade never reaches FFmpeg), the same hazard the Ogg
        // case guards against. So there are NO native candidates: the cascade
        // is empty here and only the terminal FFmpeg appended below runs. On a
        // native-only build it stays empty and the open fails cleanly, which is
        // correct: the engine cannot decode these without FFmpeg, and a clean
        // failure beats a wrongful "MP3" open playing garbage.
        case Sniff::Ac3:
        case Sniff::Dts:
        case Sniff::Wma:
        case Sniff::Adts:
        case Sniff::Mp4:     order = {}; break;
        case Sniff::Sndfile:
        case Sniff::Unknown: order = {Dec::Sndfile, Dec::Flac, Dec::Mp3}; break;
    }

    // Extension hint reorders only; it never removes a candidate on its own.
    if (extFlac) {
        moveToFront(order, Dec::Flac);
    } else if (extMp3) {
        moveToFront(order, Dec::Mp3);
    } else if (!ext.empty()) {
        moveToFront(order, Dec::Sndfile);  // wav/aiff/au/ogg/caf/... -> sndfile first
    }

    // Frozen-decoder rule. Exclude sndfile when the file is FLAC or MP3 by
    // content (Ogg FLAC included), or by a .flac/.mp3/.mp2 extension that the
    // content does not contradict. A non-FLAC Ogg sniff is a second
    // contradiction that keeps sndfile IN: an Ogg Vorbis or Opus file named
    // ".flac" is not FLAC, and on a build without FFmpeg libsndfile is the only
    // decoder that can play it.
    const bool contentFlacOrMp3 =
        (sniff == Sniff::Flac || sniff == Sniff::OggFlac || sniff == Sniff::Mp3);
    const bool extFlacOrMp3 = (extFlac || extMp3);
    const bool excludeSndfile =
        contentFlacOrMp3 ||
        (extFlacOrMp3 && sniff != Sniff::Sndfile && sniff != Sniff::Ogg);
    if (excludeSndfile) {
        std::erase(order, Dec::Sndfile);
    }

#if RAWFORM_HAVE_FFMPEG
    // Terminal fallback. Appended after every sniff/extension reorder and after
    // the frozen-decoder erase, so it is unconditionally last: the native
    // reference decoders are always tried first, and FFmpeg only catches what
    // they all decline. Never hinted to the front, never removed.
    order.push_back(Dec::Ffmpeg);
#endif

    // Try each candidate in order; the first that opens wins. Remember the first
    // (most likely) failure so a total miss reports a relevant reason.
    std::string primaryErr;
    for (std::size_t i = 0; i < order.size(); ++i) {
        std::string               e;
        std::unique_ptr<IDecoder> dec;
        switch (order[i]) {
            case Dec::Flac:    dec = FlacDecoder::open(path, &e);    break;
            case Dec::Mp3:     dec = Mpg123Decoder::open(path, &e);  break;
            case Dec::Sndfile: dec = SndfileDecoder::open(path, &e); break;
#if RAWFORM_HAVE_FFMPEG
            case Dec::Ffmpeg:  dec = FfmpegDecoder::open(path, &e);  break;
#endif
        }
        if (dec) {
            logDecoderChoice(path, order[i]);
            return dec;
        }
        if (i == 0) {
            primaryErr = std::move(e);
        }
    }

    if (error) {
        *error = "no decoder could open '" + path + "'";
        if (!primaryErr.empty()) {
            *error += ": " + primaryErr;
        }
    }
    return nullptr;
}

}  // namespace rawform::audio
