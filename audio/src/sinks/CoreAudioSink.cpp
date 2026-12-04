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

// CoreAudioSink.cpp
//
// macOS AUHAL implementation of IAudioSink. This is the only translation unit
// that touches CoreAudio; CMake compiles it on Apple only, and the tripwire
// below makes that explicit if it is ever fed to a non-Apple compiler.
//
// Executing the rate decision. The portable RateManager decides and the Engine
// passes a RateDecision down; this file executes it and reports what actually
// happened:
//
//   - capabilities() reports what the TARGET device (the pinned one, else the
//     system default) can do: advertised nominal-rate ranges, current rate,
//     whether the rate is settable, and the device name for logging, read
//     fresh. The Engine calls it before every open() and reconfigure() to feed
//     the RateManager; a gapless stitch makes no call.
//
//   - open() switches the device nominal rate to decision.deviceRate iff
//     decision.switchDevice, then configures an interleaved float32 AUHAL at
//     the SOURCE rate on the input scope, so if the device ends up clocking a
//     different rate the AUHAL resamples to it. The input scope also carries
//     the stream's channel layout from the shared position table
//     (ChannelPositions.h) and the output scope a channel map, so a mono
//     stream reaches both device channels; the AUHAL does not downmix, so a
//     source with more channels than the device keeps only the first ones.
//
//   - reconfigure() is the track-to-track transition on an ALREADY-OPEN unit:
//     uninitialize, move the nominal rate iff the decision asks, set the
//     input-scope format for the new source, re-initialize, re-measure. No
//     dispose/new, no mid-session restore. It declines (false, nothing
//     touched) when the resolved device changed underneath, and returns false
//     on any CoreAudio failure; either way the Engine falls back to
//     close()+open(), and close() copes with a partly-retuned unit.
//
//   - measuredDeviceRateHz() reports the honest MEASURED rate from the AUHAL
//     output scope (the rate the unit actually clocks at). The engine takes it
//     as the authority on whether the device clocks the source rate,
//     overriding the decision's prediction, because a device can accept a
//     rate set, report success at every layer, then misclock with no
//     programmatic signal. open() and
//     reconfigure() log the device, the executed decision, and the measured
//     outcome so the result is visible rather than inferred. Right after one
//     of our own switches the scope can still report the device's previous
//     rate, which would read as a misclock that is not one: such a read is
//     held, re-read for a bounded time and then once across a re-initialize,
//     before it is committed and before the unit starts (measureOutputScope).
//
// The rate ledger. Leaving a device at a rate its hardware cannot faithfully
// clock corrupts all system audio, so a borrowed rate is a debt. The ledger
// (RateLedger.h: the rate at session open, the rate this sink last left the
// device at) starts at open(), accumulates across reconfigure() calls, and is
// repaid once by the final close(). The debt is always "does the device now
// sit anywhere other than the rate it opened at", so a switch that lands on a
// third rate is a debt too. It is published on change through
// ISinkEventListener::onRateDebtChanged so the owner can persist it, and
// repayStaleRateDebt() takes each debt an earlier run left persisted, before
// the sink is ever opened. An external nominal-rate change on the bound device
// (the user or another program asserting ownership) FORGIVES the debt: the
// asserted rate becomes the new baseline, and the measurement follows. Our own
// sets are told apart from external ones by the rate a notification reads, not
// by when it arrives (the ledger's header has the rule): during one of our
// sets every notification is ours, and afterwards a notification reading the
// rate we left the device at is ours however late it comes. The per-open
// listener is installed before the open's own switch so that switch is
// classified like every later one.
//
// A restore that misses (the device was unplugged, refused the set, or
// settled on another rate) keeps the debt instead of claiming success: it
// moves to the unpaid list of the ledger's RateDebtBook, stays published, and
// is repaid when the device is back. A later open of that device carries it
// as the session's original, adding no rate transition; settleRateDebts()
// restores the unpaid debts of devices that are back and idle, by the
// crash-recovery rule; and the next launch repays whatever is still persisted,
// or takes it into the unpaid list again while its device is away. The engine
// calls settleRateDebts() where a session ends and on a device-list change
// that no reopen will follow. close() repays its own device only: a close can
// be the first half of a reopen onto a device with an unpaid debt, and
// restoring that device there would cost the two transitions (the restore,
// then the open's switch) that carrying the debt avoids.
//
// Devices and events. The sink resolves its target device through a pin set by
// selectDevice(), or the system default when no pin is set. Two system-wide
// property listeners live for the sink's whole life and report default-device
// and device-list changes to the engine; the rest are installed per open() on
// the bound device: the nominal-rate watch above, the liveness watch
// (kAudioDevicePropertyDeviceIsAlive going false is the device unplugged or
// lost across a sleep), the IO overload watch (a stderr breadcrumb; the
// audible side shows up in the engine's underrun report), and the alteration
// watches of the next paragraph. A dead device is reported as an output
// failure, which ends the session, ONLY when it was pinned: the user chose
// it, and nothing else is the right place to play. A device the sink was
// bound to by following the system default is a different matter: the system
// is about to name a new default (unplugging headphones makes the speakers the
// default), that change arrives through the system listener, and the engine's
// reaction to it is the reopen at position that moves playback over. Ending
// the session first would strand the player in Stopped before that reopen can
// happen, so the liveness watch stays quiet for a default-followed device and
// lets the default change do the moving. Should no default change follow (the
// last device in the system went away), the engine's output stall watchdog
// ends the session. All listener callbacks arrive on CoreAudio's own threads
// and never touch the render path; every call they make into the engine's
// event channel runs under the state mutex, so detaching the listener
// (setEventListener(nullptr)) fences a call in flight, which is what lets the
// engine destroy this sink safely at shutdown.
//
// What alters the samples past the engine (outputAlterations and
// realizedDepthBits, for the engine's bit-perfect claim). SystemGain is the
// bound device's own gain stage, on its output scope: the virtual main volume
// (what the menu bar slider shows, present whenever the device has a volume
// control) below full, its balance (present only on a device with a volume
// control per channel) off center, or the mute on. The HAL does not say
// whether a device applies its volume to the samples or in its analog stage,
// so any volume below full counts: the claim is conservative on a device that
// turns its analog output down, and a device with no such control counts
// nothing. The realized depth is the physical format of the device's first
// output stream, the one the stereo pair lands on; a device with more output
// streams is judged by that one. The getters read the HAL live rather than a
// copy the listeners keep: the engine reads only at its transitions and on a
// nudge, so a live read is a few property reads off the RT path, while a copy
// written from a notification thread could keep a format from before a
// reconfigure's own rate switch with no later nudge to correct it. The
// alteration watches (the volume, the balance and the mute where the device
// has them, and the stream's physical format) only nudge. They are installed
// at the end of open(), after the open's own rate switch, so that switch fires
// no format nudge and the stream watched is the one the switch left; the
// engine drops a nudge that races a close.
//
// stop() calls AudioOutputUnitStop, which is synchronous: after it returns the
// HAL IO thread will not invoke the callback again. THAT is the
// real-time-thread join the IAudioSink lifetime invariant depends on; only
// after it is it safe to reconfigure the unit or destroy the IPullSource.

#include "sinks/CoreAudioSink.h"

#ifndef __APPLE__
#error "CoreAudioSink.cpp is macOS-only; CMake should compile it under if(APPLE) only."
#endif

#include "AppleChannelLayouts.h"
#include "ChannelPositions.h"
#include "rawform/audio/IAudioSink.h"
#include "rawform/audio/RateManager.h"
#include "rawform/audio/Types.h"
#include "sinks/RateLedger.h"
#include "sinks/SinkLog.h"

#include <AudioToolbox/AudioToolbox.h>
#include <AudioUnit/AudioUnit.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <atomic>
#include <chrono>
#include <cmath>  // IWYU pragma: keep (std::fabs, std::lround, etc.)
#include <algorithm>  // std::min, the bound on a layout's descriptions
#include <condition_variable>
#include <cstddef>  // offsetof for the variable-length channel layout
#include <cstdint>  // IWYU pragma: keep (std::uintN_t)
#include <cstdio>
#include <cstring>  // IWYU pragma: keep (std::memset in renderCallback)
#include <mutex>
#include <optional>  // the session's debt, when it owes one
#include <string>
#include <thread>  // std::this_thread::sleep_for, the measurement's re-read pause
#include <utility>  // std::move
#include <vector>

// kAudioObjectPropertyElementMain is the modern (macOS 12+) name for the
// element that older SDKs called kAudioObjectPropertyElementMaster. Supply the
// modern name only when building against a pre-12 SDK that lacks it, gated on
// the SDK version rather than on #ifndef: on SDKs that DO have it the name is
// an enum CONSTANT, not a preprocessor macro, so an #ifndef would always be
// true and would alias the modern name back onto the deprecated one on every
// build. The two constants share the same value, so the fallback is a spelling
// difference with no behavioral change.
#include <AvailabilityMacros.h>
#if !defined(MAC_OS_VERSION_12_0) \
    || (MAC_OS_X_VERSION_MAX_ALLOWED < MAC_OS_VERSION_12_0)
#ifndef kAudioObjectPropertyElementMain
#define kAudioObjectPropertyElementMain kAudioObjectPropertyElementMaster
#endif
#endif

namespace rawform::audio {

// ---------------------------------------------------------------------------
// Implementation state. Namespace-scope (not nested) so the free render
// callback can reach it through its refcon. source is non-owning; the lifetime
// invariant guarantees the source outlives every callback.
struct CoreAudioSinkImpl {
    AudioUnit     unit         = nullptr;
    AudioDeviceID device       = kAudioObjectUnknown;
    IPullSource*  source       = nullptr;  // non-owning
    std::size_t   channels     = 0;
    AudioFormat   working{};               // the SOURCE format we pull at
    // deviceRate is ATOMIC because of the event machinery: the nominal-rate
    // property listener updates it from CoreAudio's notification thread when
    // the world changes the rate underneath us, while measuredDeviceRateHz()
    // reads it lock-free on the engine thread.
    std::atomic<double> deviceRate{0.0}; // AUHAL output-scope rate, measured
    bool          opened       = false;
    bool          started      = false;
    ILogOutput*   logOut       = nullptr; // non-owning line logger

    // The pinned output device by persistent UID; empty = follow the
    // system default. Set by selectDevice() and read by every device
    // resolution below. Engine-thread only, like all non-RT state here.
    std::string   targetDeviceUid;

    // The device whose restore failed in the latest close(), so the settle
    // that follows that close does not retry it at once. Engine-thread only.
    std::string   restoreJustFailedUid;

    // ----- output alterations (engine-thread only) -------------------------
    // The per-open watches on what alters the samples past the engine (file
    // header), installed at the end of open() and removed at the top of
    // close(). Their listener proc reads none of this; it only nudges.
    bool          volumeListener  = false;  // the device's virtual main volume
    bool          balanceListener = false;  // its virtual main balance
    bool          muteListener    = false;  // its output mute
    bool          formatListener  = false;  // its first output stream's format
    AudioStreamID formatStream    = kAudioObjectUnknown;  // the stream watched
    // What the getters last reported in this open, so each logs its fact once
    // per open and again only when the fact it reports changes.
    std::optional<OutputAlterations> reportedGain;
    std::optional<std::uint16_t>     reportedDepth;

    // ----- sink event machinery ---------------------------------------------
    // stateMtx guards what BOTH the engine thread and CoreAudio's notification
    // threads touch: the restore ledger (including whether one of our own
    // rate sets is in progress), the working format the forgiveness callback
    // compares against, the installed event listener, and the unpaid debts with
    // what was last published about them. Every guarded section is short and
    // allocation-light; the RT render path never touches any of it.
    std::mutex          stateMtx;
    RateLedger          ledger;                      // the session's rate debt
    RateDebtBook        debts;                       // unpaid debts, publication state
    ISinkEventListener* events             = nullptr;
    bool                systemListeners    = false;  // ctor-installed pair
    bool                deviceListener     = false;  // per-open nominal-rate listener
    bool                aliveListener      = false;  // per-open liveness listener
    bool                overloadListener   = false;  // per-open IO overload listener
    bool                failureReported    = false;  // one onOutputFailed per open
    bool                followingDefault   = false;  // this open resolved the default
    std::string         deviceUidStr;                // bound device UID, for debt events
    std::string         deviceNameStr;               // bound device name, for failures
};

namespace {

// The logger-aware OSStatus check, used from the instance methods (open/start/
// stop/close paths) so device-failure breadcrumbs reach the application
// console too. The logger-less overload below stays for the free device-query
// helpers, which have no instance context; those breadcrumbs remain
// stderr-only, and any failure that matters to playback surfaces through the
// instance paths (or the engine's own onError) regardless.
bool osOk(OSStatus status, const char* what, ILogOutput* out) {
    if (status != noErr) {
        sinkLog(out, "CoreAudioSink: %s failed (OSStatus %ld)", what,
                static_cast<long>(status));
        return false;
    }
    return true;
}

bool osOk(OSStatus status, const char* what) {
    return osOk(status, what, nullptr);
}

bool ratesEqual(double a, double b) noexcept {
    return std::fabs(a - b) < 1.0;  // sample rates are integers in practice
}

// Resolve the current default output device, or kAudioObjectUnknown on failure.
AudioDeviceID defaultOutputDevice() {
    AudioObjectPropertyAddress addr{kAudioHardwarePropertyDefaultOutputDevice,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    AudioDeviceID dev  = kAudioObjectUnknown;
    UInt32        size = sizeof(dev);
    const OSStatus s =
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr,
                                   &size, &dev);
    if (s != noErr) {
        osOk(s, "get DefaultOutputDevice");
        return kAudioObjectUnknown;
    }
    return dev;
}

// Read a device's current nominal sample rate, or 0.0 on failure.
double deviceNominalRate(AudioDeviceID dev) {
    AudioObjectPropertyAddress addr{kAudioDevicePropertyNominalSampleRate,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    Float64 rate = 0.0;
    UInt32  size = sizeof(rate);
    if (AudioObjectGetPropertyData(dev, &addr, 0, nullptr, &size, &rate) != noErr) {
        return 0.0;
    }
    return static_cast<double>(rate);
}

// Whether the device's nominal sample rate is settable at all. A device that is
// not settable cannot be switched (some aggregate and locked devices), which the
// policy needs to know so it does not plan a switch that cannot happen.
bool deviceRateSettable(AudioDeviceID dev) {
    AudioObjectPropertyAddress addr{kAudioDevicePropertyNominalSampleRate,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    Boolean settable = false;
    if (AudioObjectIsPropertySettable(dev, &addr, &settable) != noErr) {
        return false;
    }
    return settable == true;
}

// Read the AUHAL's stream-format sample rate for a given scope. The output scope
// of element 0 is the device side: the rate the unit will actually clock at.
double auhalScopeRate(AudioUnit unit, AudioUnitScope scope) {
    AudioStreamBasicDescription fmt{};
    UInt32 size = sizeof(fmt);
    if (AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat, scope, 0, &fmt,
                             &size) != noErr) {
        return 0.0;
    }
    return fmt.mSampleRate;
}

// The AUHAL's channel count for a given scope; the output scope of element 0
// is the device side. 0 on failure.
UInt32 auhalScopeChannels(AudioUnit unit, AudioUnitScope scope) {
    AudioStreamBasicDescription fmt{};
    UInt32 size = sizeof(fmt);
    if (AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat, scope, 0, &fmt,
                             &size) != noErr) {
        return 0;
    }
    return fmt.mChannelsPerFrame;
}

// The input-scope stream format for a source: interleaved, packed float32 (the
// engine's canonical format) at the SOURCE rate; the AUHAL resamples to the
// device clock when they differ. Used by open() and reconfigure(), so the two
// can never describe the stream differently.
AudioStreamBasicDescription buildAsbd(const AudioFormat& sourceFormat) {
    AudioStreamBasicDescription asbd{};
    asbd.mSampleRate       = static_cast<Float64>(sourceFormat.sampleRate);
    asbd.mFormatID         = kAudioFormatLinearPCM;
    asbd.mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    asbd.mFramesPerPacket  = 1;
    asbd.mChannelsPerFrame = sourceFormat.channels;
    asbd.mBitsPerChannel   = 32;
    asbd.mBytesPerFrame    = sourceFormat.channels * static_cast<UInt32>(sizeof(float));
    asbd.mBytesPerPacket   = asbd.mBytesPerFrame;
    return asbd;
}

// AppleChannelLayouts.h spells CoreAudio's labels without the CoreAudio headers,
// so the decoders read them on every platform; the sink holds that table to the
// SDK's values, since the labels it declares and reads come from it.
static_assert(kAppleLabelLeft == kAudioChannelLabel_Left);
static_assert(kAppleLabelRight == kAudioChannelLabel_Right);
static_assert(kAppleLabelCenter == kAudioChannelLabel_Center);
static_assert(kAppleLabelLFEScreen == kAudioChannelLabel_LFEScreen);
static_assert(kAppleLabelLeftSurround == kAudioChannelLabel_LeftSurround);
static_assert(kAppleLabelRightSurround == kAudioChannelLabel_RightSurround);
static_assert(kAppleLabelLeftCenter == kAudioChannelLabel_LeftCenter);
static_assert(kAppleLabelRightCenter == kAudioChannelLabel_RightCenter);
static_assert(kAppleLabelCenterSurround == kAudioChannelLabel_CenterSurround);
static_assert(kAppleLabelLeftSurroundDirect == kAudioChannelLabel_LeftSurroundDirect);
static_assert(kAppleLabelRightSurroundDirect == kAudioChannelLabel_RightSurroundDirect);
static_assert(kAppleLabelTopCenterSurround == kAudioChannelLabel_TopCenterSurround);
static_assert(kAppleLabelVerticalHeightLeft == kAudioChannelLabel_VerticalHeightLeft);
static_assert(kAppleLabelVerticalHeightCenter == kAudioChannelLabel_VerticalHeightCenter);
static_assert(kAppleLabelVerticalHeightRight == kAudioChannelLabel_VerticalHeightRight);
static_assert(kAppleLabelTopBackLeft == kAudioChannelLabel_TopBackLeft);
static_assert(kAppleLabelTopBackCenter == kAudioChannelLabel_TopBackCenter);
static_assert(kAppleLabelTopBackRight == kAudioChannelLabel_TopBackRight);
static_assert(kAppleLabelRearSurroundLeft == kAudioChannelLabel_RearSurroundLeft);
static_assert(kAppleLabelRearSurroundRight == kAudioChannelLabel_RearSurroundRight);
static_assert(kAppleLabelMono == kAudioChannelLabel_Mono);
static_assert(kAppleLabelLeftTopRear == kAudioChannelLabel_LeftTopRear);
static_assert(kAppleLabelCenterTopRear == kAudioChannelLabel_CenterTopRear);
static_assert(kAppleLabelRightTopRear == kAudioChannelLabel_RightTopRear);
static_assert(kAppleLabelLeftSideSurround == kAudioChannelLabel_LeftSideSurround);
static_assert(kAppleLabelRightSideSurround == kAudioChannelLabel_RightSideSurround);
static_assert(kAppleLabelUnknown == kAudioChannelLabel_Unknown);

// The labels of a variable-length AudioChannelLayout, bounded by the bytes the
// storage actually holds.
std::vector<AudioChannelLabel> descriptionLabels(const std::vector<unsigned char>& storage) {
    constexpr std::size_t header = offsetof(AudioChannelLayout, mChannelDescriptions);
    if (storage.size() < header) {
        return {};
    }
    const auto* layout = reinterpret_cast<const AudioChannelLayout*>(storage.data());
    const std::size_t room  = (storage.size() - header) / sizeof(AudioChannelDescription);
    const std::size_t count = std::min<std::size_t>(layout->mNumberChannelDescriptions, room);
    std::vector<AudioChannelLabel> labels(count);
    for (std::size_t i = 0; i < count; ++i) {
        labels[i] = layout->mChannelDescriptions[i].mChannelLabel;
    }
    return labels;
}

// A layout AudioToolbox builds from a tag or a bitmap, which name their speakers
// only implicitly; empty on failure.
std::vector<unsigned char> expandedLayout(AudioFormatPropertyID property,
                                          UInt32                specifier) {
    UInt32 size = 0;
    if (AudioFormatGetPropertyInfo(property, sizeof(specifier), &specifier, &size) !=
        noErr) {
        return {};
    }
    std::vector<unsigned char> storage(size, 0);
    if (AudioFormatGetProperty(property, sizeof(specifier), &specifier, &size,
                               storage.data()) != noErr) {
        return {};
    }
    storage.resize(size);
    return storage;
}

// What the device's speaker configuration (its preferred channel layout, which
// Audio MIDI Setup's Configure Speakers edits) names on each of its first
// `channels` output channels, as table positions read for the `source` it is about
// to play (appleDevicePositions): Apple's 7.1 names its side pair LeftSurround and
// RightSurround, the labels a 5.1 gives its only surround pair, so which speakers
// those outputs are depends on the source. A channel it leaves unnamed or names
// outside the table is nullopt, and so is every channel when the device reports no
// configuration.
std::vector<std::optional<ChannelPosition>> deviceSpeakers(
    AudioDeviceID dev, UInt32 channels, const ChannelPositionList& source) {
    std::vector<std::optional<ChannelPosition>> speakers(channels);
    const AudioObjectPropertyAddress addr{kAudioDevicePropertyPreferredChannelLayout,
                                          kAudioObjectPropertyScopeOutput,
                                          kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &addr, 0, nullptr, &size) != noErr ||
        size < offsetof(AudioChannelLayout, mChannelDescriptions)) {
        return speakers;
    }
    std::vector<unsigned char> storage(size, 0);
    if (AudioObjectGetPropertyData(dev, &addr, 0, nullptr, &size, storage.data()) !=
        noErr) {
        return speakers;
    }
    storage.resize(size);
    const auto* layout = reinterpret_cast<const AudioChannelLayout*>(storage.data());
    const AudioChannelLayoutTag tag = layout->mChannelLayoutTag;
    if (tag == kAudioChannelLayoutTag_UseChannelBitmap) {
        storage = expandedLayout(kAudioFormatProperty_ChannelLayoutForBitmap,
                                 layout->mChannelBitmap);
    } else if (tag != kAudioChannelLayoutTag_UseChannelDescriptions) {
        storage = expandedLayout(kAudioFormatProperty_ChannelLayoutForTag, tag);
    }
    // The whole label list, so a pair the configuration names past `channels`
    // still decides how the pairs within it read.
    const std::vector<AudioChannelLabel> labels = descriptionLabels(storage);
    appleDevicePositions(labels, source, speakers);
    return speakers;
}

// Describe the stream's channels to the unit, on an UNINITIALIZED unit whose
// input-scope format is already set: an input-scope AudioChannelLayout naming
// each channel's speaker position from the format (ChannelPositions.h: its
// speaker mask, or the default order for its channel count), and an output-scope
// channel map (device channel -> input channel, -1 for silence). The AUHAL routes
// by the map, not by the declared layout, so for three or more positioned
// channels the map comes from the device's speaker configuration (routeToDevice):
// each speaker goes to the device channel configured for it, a source's only
// surround pair takes the configuration's other surround pair when it names that
// one alone, and any other speaker the configuration does not name keeps its own
// channel number while that channel is free. Mono goes to the first two device
// channels so it reaches both speakers.
// Stereo keeps the identity, and so does a stream the table cannot position (more
// than 8 channels with no speakers named, or more than 18), which also gets no
// layout. The AUHAL does not downmix, so a source with more channels than the
// device loses the ones it cannot place; the layout still tells the truth about
// what they are. Either property failing is a breadcrumb, never a failed open:
// the stream then plays without the layout or the map.
void applyChannelLayout(AudioUnit unit, AudioDeviceID dev,
                        const AudioFormat& sourceFormat, ILogOutput* out) {
    const ChannelPositionList positions = channelPositionsFor(sourceFormat);
    if (!positions.empty()) {
        const std::size_t bytes =
            offsetof(AudioChannelLayout, mChannelDescriptions) +
            positions.size() * sizeof(AudioChannelDescription);
        std::vector<unsigned char> storage(bytes, 0);
        auto* layout = reinterpret_cast<AudioChannelLayout*>(storage.data());
        layout->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
        layout->mNumberChannelDescriptions = static_cast<UInt32>(positions.size());
        for (std::size_t i = 0; i < positions.size(); ++i) {
            layout->mChannelDescriptions[i].mChannelLabel = appleLabelFor(positions[i]);
            layout->mChannelDescriptions[i].mChannelFlags = kAudioChannelFlags_AllOff;
        }
        osOk(AudioUnitSetProperty(unit, kAudioUnitProperty_AudioChannelLayout,
                                  kAudioUnitScope_Input, 0, layout,
                                  static_cast<UInt32>(bytes)),
             "set AudioChannelLayout (input scope)", out);
    }

    const UInt32 deviceChannels = auhalScopeChannels(unit, kAudioUnitScope_Output);
    if (deviceChannels == 0) {
        return;
    }
    std::vector<SInt32> map(deviceChannels, -1);
    if (positions.size() >= 3) {
        routeToDevice(positions, deviceSpeakers(dev, deviceChannels, positions), map);
    } else {
        for (UInt32 d = 0; d < deviceChannels; ++d) {
            if (sourceFormat.channels == 1) {
                map[d] = d < 2 ? 0 : -1;
            } else if (d < sourceFormat.channels) {
                map[d] = static_cast<SInt32>(d);
            }
        }
    }

    // One line when the routing moves a channel, so a run shows where each went.
    std::string routing;
    bool        moved = false;
    for (UInt32 d = 0; d < deviceChannels; ++d) {
        const bool identity = d < sourceFormat.channels
                                  ? map[d] == static_cast<SInt32>(d)
                                  : map[d] == -1;
        moved = moved || (positions.size() >= 3 && !identity);
        if (map[d] >= 0) {
            routing += " " + std::to_string(d + 1) + "<-" + std::to_string(map[d] + 1);
        }
    }
    if (moved) {
        sinkLog(out, "CoreAudioSink: routed by the device's speaker configuration "
                     "(output<-source):%s",
                routing.c_str());
    }

    osOk(AudioUnitSetProperty(unit, kAudioOutputUnitProperty_ChannelMap,
                              kAudioUnitScope_Output, 0, map.data(),
                              static_cast<UInt32>(map.size() * sizeof(SInt32))),
         "set ChannelMap (output scope)", out);
}

// Fetch the device's advertised nominal sample-rate ranges. Empty on failure.
std::vector<AudioValueRange> availableRates(AudioDeviceID dev) {
    AudioObjectPropertyAddress addr{kAudioDevicePropertyAvailableNominalSampleRates,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &addr, 0, nullptr, &size) != noErr ||
        size == 0) {
        return {};
    }
    std::vector<AudioValueRange> ranges(size / sizeof(AudioValueRange));
    if (AudioObjectGetPropertyData(dev, &addr, 0, nullptr, &size, ranges.data()) !=
        noErr) {
        return {};
    }
    return ranges;
}

// The device's persistent identity: the UID string survives reboots and
// re-enumeration, which is exactly what AudioDeviceInfo::id promises and what
// any remembered selection above the engine must be keyed by. Empty on
// failure; callers skip devices they cannot identify.
std::string deviceUid(AudioDeviceID dev) {
    AudioObjectPropertyAddress addr{kAudioDevicePropertyDeviceUID,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    CFStringRef cf   = nullptr;
    UInt32      size = sizeof(cf);  // the property's payload is the ref itself
    if (AudioObjectGetPropertyData(dev, &addr, 0, nullptr, &size, &cf) != noErr ||
        cf == nullptr) {
        return {};
    }
    char buf[256] = {0};
    const bool converted =
        CFStringGetCString(cf, buf, sizeof(buf), kCFStringEncodingUTF8);
    CFRelease(cf);
    return converted ? std::string(buf) : std::string();
}

// Every device with at least one OUTPUT stream: the hardware list
// behind enumerateDevices() and the UID resolution. Input-only devices
// (microphones) are filtered out by the output-scope stream check.
std::vector<AudioDeviceID> outputDeviceIds() {
    AudioObjectPropertyAddress addr{kAudioHardwarePropertyDevices,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0,
                                       nullptr, &size) != noErr ||
        size == 0) {
        return {};
    }
    std::vector<AudioDeviceID> all(size / sizeof(AudioDeviceID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr,
                                   &size, all.data()) != noErr) {
        return {};
    }
    std::vector<AudioDeviceID> out;
    for (const AudioDeviceID dev : all) {
        AudioObjectPropertyAddress streams{kAudioDevicePropertyStreams,
                                           kAudioObjectPropertyScopeOutput,
                                           kAudioObjectPropertyElementMain};
        UInt32 streamsSize = 0;
        if (AudioObjectGetPropertyDataSize(dev, &streams, 0, nullptr,
                                           &streamsSize) == noErr &&
            streamsSize > 0) {
            out.push_back(dev);
        }
    }
    return out;
}

// UID -> live device id, or kAudioObjectUnknown when nothing currently
// enumerates under that UID (unplugged, or a stale remembered selection).
AudioDeviceID deviceByUid(const std::string& uid) {
    for (const AudioDeviceID dev : outputDeviceIds()) {
        if (deviceUid(dev) == uid) {
            return dev;
        }
    }
    return kAudioObjectUnknown;
}

// The one resolution rule, shared by capabilities(), open(), and
// reconfigure()'s device pinning: an empty pin follows the system default; a
// non-empty pin resolves by UID or, honestly, fails.
AudioDeviceID resolveTargetDevice(const std::string& targetUid) {
    if (targetUid.empty()) {
        return defaultOutputDevice();
    }
    return deviceByUid(targetUid);
}

// The device's human-readable name, for unambiguous logging across devices.
std::string deviceName(AudioDeviceID dev) {
    AudioObjectPropertyAddress addr{kAudioObjectPropertyName,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    CFStringRef cf   = nullptr;
    UInt32      size = sizeof(cf);  // the property's payload is the ref itself
    if (AudioObjectGetPropertyData(dev, &addr, 0, nullptr, &size, &cf) != noErr ||
        cf == nullptr) {
        return "unknown device";
    }
    char buf[256] = {0};
    const bool converted =
        CFStringGetCString(cf, buf, sizeof(buf), kCFStringEncodingUTF8);
    CFRelease(cf);
    return converted ? std::string(buf) : std::string("unknown device");
}

// The device controls that can alter the samples past the engine, all on the
// output scope's main element (file header): the virtual main volume, its
// balance, and the mute. The format watch's address is on the stream object.
constexpr AudioObjectPropertyAddress kVolumeAddr{
    kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
    kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
constexpr AudioObjectPropertyAddress kBalanceAddr{
    kAudioHardwareServiceDeviceProperty_VirtualMainBalance,
    kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
constexpr AudioObjectPropertyAddress kMuteAddr{
    kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput,
    kAudioObjectPropertyElementMain};
constexpr AudioObjectPropertyAddress kPhysicalFormatAddr{
    kAudioStreamPropertyPhysicalFormat, kAudioObjectPropertyScopeGlobal,
    kAudioObjectPropertyElementMain};

// One fixed-size property, or nullopt when the object lacks it or the read
// fails: a control the sink cannot read is one it cannot claim.
template <typename T>
std::optional<T> readProperty(AudioObjectID obj, const AudioObjectPropertyAddress& addr) {
    if (!AudioObjectHasProperty(obj, &addr)) {
        return std::nullopt;
    }
    T      value{};
    UInt32 size = sizeof(value);
    if (AudioObjectGetPropertyData(obj, &addr, 0, nullptr, &size, &value) != noErr ||
        size != sizeof(value)) {
        return std::nullopt;
    }
    return value;
}

// The device's gain controls as the HAL reports them now; each is empty when
// the device has no such control or it fails to read.
struct DeviceGain {
    std::optional<Float32> volume;
    std::optional<Float32> balance;
    std::optional<UInt32>  mute;
};

DeviceGain readDeviceGain(AudioDeviceID dev) {
    return DeviceGain{.volume  = readProperty<Float32>(dev, kVolumeAddr),
                      .balance = readProperty<Float32>(dev, kBalanceAddr),
                      .mute    = readProperty<UInt32>(dev, kMuteAddr)};
}

// SystemGain while a control the device has moves the samples off unity. The
// comparisons are exact, so a rounding error can only claim an alteration that
// is not there, never hide one.
OutputAlterations gainAlterations(const DeviceGain& gain) {
    const bool altered = (gain.volume && *gain.volume < 1.0F) ||
                         (gain.balance && *gain.balance != 0.5F) ||
                         (gain.mute && *gain.mute != 0);
    return altered ? toMask(OutputAlteration::SystemGain) : OutputAlterations{0};
}

// The getter's line for a gain fact: each control the device has, by its value
// or as unreadable, and whether they alter the samples. The claim treats a
// control that fails to read like an absent one; the line tells them apart,
// asking the device about a missing value only here, when the fact changed.
void logDeviceGain(ILogOutput* out, AudioDeviceID dev, const DeviceGain& gain,
                   OutputAlterations mask) {
    const char* verdict    = (mask != 0) ? "alters the samples" : "samples untouched";
    const bool  hasVolume  = gain.volume || AudioObjectHasProperty(dev, &kVolumeAddr);
    const bool  hasBalance = gain.balance || AudioObjectHasProperty(dev, &kBalanceAddr);
    const bool  hasMute    = gain.mute || AudioObjectHasProperty(dev, &kMuteAddr);
    if (!hasVolume && !hasBalance && !hasMute) {
        sinkLog(out, "CoreAudioSink: no system volume or mute control: %s", verdict);
        return;
    }
    std::string controls;
    const auto  add = [&controls](const std::string& part) {
        if (!controls.empty()) {
            controls += ", ";
        }
        controls += part;
    };
    char buf[48];
    if (gain.volume) {
        std::snprintf(buf, sizeof(buf), "system volume %.2f",
                      static_cast<double>(*gain.volume));
        add(buf);
    } else {
        add(hasVolume ? "system volume unreadable" : "no system volume");
    }
    if (gain.balance) {
        std::snprintf(buf, sizeof(buf), "balance %.2f",
                      static_cast<double>(*gain.balance));
        add(buf);
    } else if (hasBalance) {
        add("balance unreadable");
    }
    if (gain.mute) {
        add(*gain.mute != 0 ? "muted" : "unmuted");
    } else if (hasMute) {
        add("mute unreadable");
    }
    sinkLog(out, "CoreAudioSink: %s: %s", controls.c_str(), verdict);
}

// The device's first output stream: the one the stereo pair lands on, and the
// one the realized depth is read from. kAudioObjectUnknown when the device has
// none or the read fails.
AudioStreamID firstOutputStream(AudioDeviceID dev) {
    AudioObjectPropertyAddress addr{kAudioDevicePropertyStreams,
                                    kAudioObjectPropertyScopeOutput,
                                    kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &addr, 0, nullptr, &size) != noErr ||
        size < sizeof(AudioStreamID)) {
        return kAudioObjectUnknown;
    }
    std::vector<AudioStreamID> streams(size / sizeof(AudioStreamID));
    if (AudioObjectGetPropertyData(dev, &addr, 0, nullptr, &size, streams.data()) !=
            noErr ||
        size < sizeof(AudioStreamID)) {
        return kAudioObjectUnknown;
    }
    return streams.front();
}

// The physical format of the device's first output stream, or nullopt when it
// cannot be read.
std::optional<AudioStreamBasicDescription> outputPhysicalFormat(AudioDeviceID dev) {
    const AudioStreamID stream = firstOutputStream(dev);
    if (stream == kAudioObjectUnknown) {
        return std::nullopt;
    }
    return readProperty<AudioStreamBasicDescription>(stream, kPhysicalFormatAddr);
}

// The realized depth of a physical format: a float format counts as 32 at any
// width (IAudioSink's rule), an integer one as its bits per channel, and
// anything that is not linear PCM as unknown.
std::uint16_t depthOfPhysicalFormat(const AudioStreamBasicDescription& format) {
    if (format.mFormatID != kAudioFormatLinearPCM) {
        return 0;
    }
    if ((format.mFormatFlags & kAudioFormatFlagIsFloat) != 0) {
        return 32;
    }
    return static_cast<std::uint16_t>(format.mBitsPerChannel);
}

// The getter's line for a depth fact.
void logPhysicalFormat(ILogOutput* out,
                       const std::optional<AudioStreamBasicDescription>& format) {
    if (!format) {
        sinkLog(out, "CoreAudioSink: physical format unreadable (depth unknown)");
    } else if (format->mFormatID != kAudioFormatLinearPCM) {
        sinkLog(out, "CoreAudioSink: physical format not linear PCM (depth unknown)");
    } else {
        sinkLog(out, "CoreAudioSink: physical format %u-bit %s",
                static_cast<unsigned>(format->mBitsPerChannel),
                (format->mFormatFlags & kAudioFormatFlagIsFloat) != 0 ? "float"
                                                                      : "integer");
    }
}

// One-shot rendezvous so we can wait for nominal-rate change notifications.
struct RateChangeWaiter {
    std::mutex              mtx;
    std::condition_variable cv;
    bool                    changed = false;
};

OSStatus onNominalRateChanged(AudioObjectID /*obj*/, UInt32 /*nAddrs*/,
                              const AudioObjectPropertyAddress* /*addrs*/,
                              void* ctx) {
    auto* w = static_cast<RateChangeWaiter*>(ctx);
    {
        std::lock_guard<std::mutex> lock(w->mtx);
        w->changed = true;
    }
    w->cv.notify_all();
    return noErr;
}

// Drive the device to targetRate and wait until the readback actually reaches it,
// bounded by a 2 s ceiling. Writes the rate the device ended up at to *achieved.
// Returns true only when the device genuinely reached targetRate. Runs on the
// engine thread (open, reconfigure, close, the settle) and, before injection, in
// repayStaleRateDebt(); never on the RT thread.
bool setDeviceNominalRate(AudioDeviceID dev, double targetRate, double* achieved) {
    AudioObjectPropertyAddress addr{kAudioDevicePropertyNominalSampleRate,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};

    const double current = deviceNominalRate(dev);
    if (current == 0.0) {
        *achieved = 0.0;
        return false;
    }
    if (ratesEqual(current, targetRate)) {
        *achieved = current;
        return true;
    }

    RateChangeWaiter waiter;
    AudioObjectAddPropertyListener(dev, &addr, &onNominalRateChanged, &waiter);

    const auto target = static_cast<Float64>(targetRate);
    if (!osOk(AudioObjectSetPropertyData(dev, &addr, 0, nullptr, sizeof(target),
                                         &target),
              "set NominalSampleRate")) {
        AudioObjectRemovePropertyListener(dev, &addr, &onNominalRateChanged, &waiter);
        *achieved = current;
        return false;
    }

    {
        std::unique_lock<std::mutex> lock(waiter.mtx);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        for (;;) {
            if (ratesEqual(deviceNominalRate(dev), targetRate)) {
                break;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                break;
            }
            waiter.changed = false;
            waiter.cv.wait_until(lock, deadline, [&waiter] { return waiter.changed; });
        }
    }

    AudioObjectRemovePropertyListener(dev, &addr, &onNominalRateChanged, &waiter);

    const double settled = deviceNominalRate(dev);
    *achieved = (settled != 0.0 ? settled : current);
    return ratesEqual(*achieved, targetRate);
}

// The output-scope rate after AudioUnitInitialize, for open() and
// reconfigure(). After a switch that call executed, the unit can still report
// the rate the device ran at before; ScopeSettle (RateLedger.h) says how long
// such a read is held and when the unit is re-initialized. switched and
// deviceRate describe that switch: whether one ran, and the nominal rate it
// left the device at. The unit is initialized and not started on entry, so
// the engine thread waits here with nothing pulling. Writes the committed rate
// to *measured; false only when the re-initialize failed, which leaves the
// unit uninitialized. A read that had to be held is logged with how it ended,
// the one record of how far a unit lags its device.
bool measureOutputScope(AudioUnit unit, bool switched, double deviceRate,
                        ILogOutput* out, double* measured) {
    const double  first         = auhalScopeRate(unit, kAudioUnitScope_Output);
    double        rate          = first;
    std::uint32_t waitedMs      = 0;
    bool          reinitialized = false;
    for (;;) {
        const ScopeSettle::Step step =
            ScopeSettle::next(switched, rate, deviceRate, waitedMs, reinitialized);
        if (step == ScopeSettle::Step::Commit) {
            break;
        }
        if (step == ScopeSettle::Step::Wait) {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(ScopeSettle::kPollMs));
            waitedMs += ScopeSettle::kPollMs;
        } else {
            reinitialized = true;
            AudioUnitUninitialize(unit);
            if (!osOk(AudioUnitInitialize(unit), "AudioUnitInitialize (re-measure)",
                      out)) {
                *measured = 0.0;
                return false;
            }
        }
        rate = auhalScopeRate(unit, kAudioUnitScope_Output);
    }
    *measured = rate;
    if (waitedMs == 0 && !reinitialized) {
        return true;  // the first read stood
    }
    if (!ratesEqual(rate, deviceRate)) {
        sinkLog(out,
                "CoreAudioSink: output scope read %.0f Hz after the switch to %.0f "
                "Hz; still %.0f Hz after %u ms and a re-initialize",
                first, deviceRate, rate, waitedMs);
    } else if (reinitialized) {
        sinkLog(out,
                "CoreAudioSink: output scope read %.0f Hz after the switch to %.0f "
                "Hz; %.0f Hz after a re-initialize",
                first, deviceRate, rate);
    } else {
        sinkLog(out,
                "CoreAudioSink: output scope read %.0f Hz after the switch to %.0f "
                "Hz; %.0f Hz after %u ms",
                first, deviceRate, rate, waitedMs);
    }
    return true;
}

// The AUHAL render callback: the consumer / real-time thread. Pulls from the
// non-owning source into the single interleaved buffer and zero-pads any
// shortfall. Must not throw, lock, or allocate; it does none of those.
OSStatus renderCallback(void* inRefCon, AudioUnitRenderActionFlags* /*flags*/,
                        const AudioTimeStamp* /*ts*/, UInt32 /*bus*/,
                        UInt32 inNumberFrames, AudioBufferList* ioData) noexcept {
    auto* impl = static_cast<CoreAudioSinkImpl*>(inRefCon);

    if (ioData == nullptr || ioData->mNumberBuffers == 0) {
        return noErr;
    }
    auto* out = static_cast<float*>(ioData->mBuffers[0].mData);
    if (out == nullptr) {
        return noErr;
    }

    const auto frames = static_cast<std::size_t>(inNumberFrames);
    const std::size_t ch = impl->channels;

    std::size_t got = 0;
    if (impl->source != nullptr) {
        got = impl->source->pull(out, frames);
    }
    if (got < frames) {
        std::memset(out + got * ch, 0, (frames - got) * ch * sizeof(float));
    }
    return noErr;
}

}  // namespace

// ---------------------------------------------------------------------------
namespace {

// Property-listener procs and the debt publication helper. The procs
// run on CoreAudio's internal notification threads: everything they touch is
// stateMtx-guarded or atomic, the event-listener calls are enqueues by
// contract and are made WITH stateMtx held (the listener only posts to the
// engine's command queue, and the engine never calls into this sink while
// holding that queue's mutex, so the order stateMtx -> engine mutex is the
// only one that exists; holding it across the call is what makes
// setEventListener(nullptr) a fence against a call in flight), and
// diagnostics go to stderr ONLY (the ILogOutput funnel is an engine-thread
// facility; the engine's own reaction prints the console line).

OSStatus onSystemObjectEvent(AudioObjectID /*objectId*/, UInt32 nAddrs,
                             const AudioObjectPropertyAddress* addrs,
                             void* clientData) {
    auto* impl = static_cast<CoreAudioSinkImpl*>(clientData);
    bool  defChanged  = false;
    bool  listChanged = false;
    for (UInt32 i = 0; i < nAddrs; ++i) {
        if (addrs[i].mSelector == kAudioHardwarePropertyDefaultOutputDevice) {
            defChanged = true;
        } else if (addrs[i].mSelector == kAudioHardwarePropertyDevices) {
            listChanged = true;
        }
    }
    std::lock_guard<std::mutex> lock(impl->stateMtx);
    if (impl->events != nullptr) {
        if (defChanged) {
            impl->events->onDefaultDeviceChanged();
        }
        if (listChanged) {
            impl->events->onDeviceListChanged();
        }
    }
    return noErr;
}

// The liveness watch on the bound device: kAudioDevicePropertyDeviceIsAlive
// reading false means the hardware is gone (unplugged, or not back after a
// sleep). The render callback simply stops being invoked in that case, which
// the engine cannot tell from a healthy pause; this is the event that tells
// it. Reported once per open, for a PINNED device only; the engine ends the
// session and keeps the pin. A default-followed device that dies is left to
// the default-device change that follows it (file header): the engine's
// reopen at position on that event is what moves playback to the new default,
// and an output failure landing first would stop the player before it could.
OSStatus onDeviceAliveEvent(AudioObjectID objectId, UInt32 /*nAddrs*/,
                            const AudioObjectPropertyAddress* /*addrs*/,
                            void* clientData) {
    auto* impl = static_cast<CoreAudioSinkImpl*>(clientData);
    AudioObjectPropertyAddress addr{kAudioDevicePropertyDeviceIsAlive,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    UInt32 alive = 1;
    UInt32 size  = sizeof(alive);
    const OSStatus s = AudioObjectGetPropertyData(
        static_cast<AudioDeviceID>(objectId), &addr, 0, nullptr, &size, &alive);
    // A read failure on a device that was alive a moment ago is the same news.
    if (s == noErr && alive != 0) {
        return noErr;
    }
    std::lock_guard<std::mutex> lock(impl->stateMtx);
    if (impl->failureReported) {
        return noErr;
    }
    if (impl->followingDefault) {
        std::fprintf(stderr,
                     "CoreAudioSink: output device '%s' disconnected while "
                     "following the system default; waiting for the new default\n",
                     impl->deviceNameStr.c_str());
        return noErr;
    }
    impl->failureReported = true;
    const std::string reason =
        "output device '" + impl->deviceNameStr + "' disconnected";
    std::fprintf(stderr, "CoreAudioSink: output failed: %s\n", reason.c_str());
    if (impl->events != nullptr) {
        impl->events->onOutputFailed(reason);
    }
    return noErr;
}

// The IO overload watch: the HAL missed an IO cycle deadline on the bound
// device (the device-side counterpart of an engine underrun). Breadcrumb
// only; nothing to decide here, and the audible consequence is counted by the
// engine's own underrun report.
OSStatus onDeviceOverloadEvent(AudioObjectID /*objectId*/, UInt32 /*nAddrs*/,
                               const AudioObjectPropertyAddress* /*addrs*/,
                               void* /*clientData*/) {
    std::fprintf(stderr,
                 "CoreAudioSink: IO processor overload (device missed a cycle)\n");
    return noErr;
}

// The alteration watches: the bound device's volume, balance or mute moved,
// or its output stream's physical format changed. A nudge and nothing else:
// the engine re-reads the facts on its own thread, where the getters read the
// HAL live and log what changed, so a slider drag's stream of notifications
// costs no read and prints nothing here.
OSStatus onDeviceAlterationEvent(AudioObjectID /*objectId*/, UInt32 /*nAddrs*/,
                                 const AudioObjectPropertyAddress* /*addrs*/,
                                 void* clientData) {
    auto* impl = static_cast<CoreAudioSinkImpl*>(clientData);
    std::lock_guard<std::mutex> lock(impl->stateMtx);
    if (impl->events != nullptr) {
        impl->events->onOutputAlterationsChanged();
    }
    return noErr;
}

// Install the alteration watches on the bound device: each control only when
// the device has it, and the format watch on the first output stream. Engine
// thread, at the end of open() (file header for why there). A listener that
// does not install leaves the sink deaf to that one fact's moves, which the
// getters still read at every transition; it is logged, never a failed open.
void installAlterationListeners(CoreAudioSinkImpl& impl, AudioDeviceID dev) {
    const auto watch = [&impl](AudioObjectID                     obj,
                               const AudioObjectPropertyAddress& addr,
                               const char* what, bool& installed) {
        installed = (AudioObjectAddPropertyListener(obj, &addr, onDeviceAlterationEvent,
                                                    &impl) == noErr);
        if (!installed) {
            sinkLog(impl.logOut, "CoreAudioSink: %s listener not installed", what);
        }
    };
    if (AudioObjectHasProperty(dev, &kVolumeAddr)) {
        watch(dev, kVolumeAddr, "system volume", impl.volumeListener);
    }
    if (AudioObjectHasProperty(dev, &kBalanceAddr)) {
        watch(dev, kBalanceAddr, "balance", impl.balanceListener);
    }
    if (AudioObjectHasProperty(dev, &kMuteAddr)) {
        watch(dev, kMuteAddr, "mute", impl.muteListener);
    }
    const AudioStreamID stream = firstOutputStream(dev);
    if (stream != kAudioObjectUnknown) {
        watch(stream, kPhysicalFormatAddr, "physical format", impl.formatListener);
        impl.formatStream = impl.formatListener ? stream : kAudioObjectUnknown;
    }
}

// Remove whatever installAlterationListeners installed. Engine thread, at the
// top of close().
void removeAlterationListeners(CoreAudioSinkImpl& impl) {
    const auto unwatch = [&impl](AudioObjectID                     obj,
                                 const AudioObjectPropertyAddress& addr,
                                 bool&                             installed) {
        if (installed) {
            AudioObjectRemovePropertyListener(obj, &addr, onDeviceAlterationEvent, &impl);
            installed = false;
        }
    };
    unwatch(impl.device, kVolumeAddr, impl.volumeListener);
    unwatch(impl.device, kBalanceAddr, impl.balanceListener);
    unwatch(impl.device, kMuteAddr, impl.muteListener);
    unwatch(impl.formatStream, kPhysicalFormatAddr, impl.formatListener);
    impl.formatStream = kAudioObjectUnknown;
}

// The session's own debt as the persistence feed carries it: present only
// while the session owes one on a device with a UID. Called under stateMtx.
std::optional<RateDebtBook::Entry> sessionDebt(const CoreAudioSinkImpl& impl) {
    if (!impl.ledger.owes() || impl.device == kAudioObjectUnknown ||
        impl.deviceUidStr.empty()) {
        return std::nullopt;
    }
    // The NOMINAL rate we left the device at, not the AUHAL measurement: the
    // crash-recovery repay compares this against the nominal rate, and a
    // measurement that misread the device would make a real debt look moot.
    return RateDebtBook::Entry{
        .deviceId   = impl.deviceUidStr,
        .originalHz = static_cast<std::uint32_t>(std::lround(impl.ledger.originalRate())),
        .borrowedHz = static_cast<std::uint32_t>(std::lround(impl.ledger.knownRate())),
    };
}

// Publish every per-device change since the last publication: the session's
// debt and the unpaid ones. Called under stateMtx, from the engine thread and
// from the forgiveness callback alike, so the events leave in the order the
// ledger changed and a detached listener fences them.
void publishDebtLocked(CoreAudioSinkImpl& impl) {
    const std::vector<RateDebtBook::Entry> changes = impl.debts.publish(sessionDebt(impl));
    if (impl.events == nullptr) {
        return;
    }
    for (const RateDebtBook::Entry& e : changes) {
        impl.events->onRateDebtChanged(e.deviceId, e.originalHz, e.borrowedHz);
    }
}

// The forgiveness site: a nominal-rate change on the bound device that WE
// did not initiate is the user (or another program) asserting ownership. The
// asserted rate becomes the session baseline: the debt is gone, the final
// close restores nothing, and the measurement follows so the engine's
// republication tells the truth. Whether the change is ours is the ledger's
// call, made from the rate the device reads: our set's own notification can be
// delivered after setDeviceNominalRate returned (its wait ends on the readback,
// not on the notification), or twice, and a judgment by timing would forgive
// the debt and adopt our own borrowed rate as the one to restore. The read is
// made under stateMtx so it cannot interleave with the bookkeeping of a set
// that starts or ends meanwhile; open() reads the HAL under the same lock.
OSStatus onDeviceRateEvent(AudioObjectID objectId, UInt32 /*nAddrs*/,
                           const AudioObjectPropertyAddress* /*addrs*/,
                           void* clientData) {
    auto* impl = static_cast<CoreAudioSinkImpl*>(clientData);
    std::lock_guard<std::mutex> lock(impl->stateMtx);
    const double newRate =
        deviceNominalRate(static_cast<AudioDeviceID>(objectId));
    if (impl->ledger.notice(newRate) == RateLedger::Notice::Own) {
        return noErr;  // our own set landing, late or repeated; no event
    }
    impl->deviceRate.store(newRate, std::memory_order_relaxed);
    std::fprintf(stderr,
                 "CoreAudioSink: external device rate change to %.0f Hz "
                 "(rate debt forgiven)\n",
                 newRate);
    if (impl->events != nullptr) {
        impl->events->onExternalRateChanged(
            static_cast<std::uint32_t>(std::lround(newRate)));
    }
    publishDebtLocked(*impl);  // the forgiven device's clear
    return noErr;
}

// publishDebtLocked for the engine-thread paths. Takes and releases stateMtx.
void publishDebt(CoreAudioSinkImpl* impl) {
    std::lock_guard<std::mutex> lock(impl->stateMtx);
    publishDebtLocked(*impl);
}

// Repay what earlier closes could not, for each device that is back, except
// skipUid (the device this sink is bound to, or the one whose restore has just
// failed). The rule is the crash-recovery one: a device still at the borrowed
// rate is restored, one moved since is dropped as moot (someone else chose
// that rate), an absent one waits. Engine thread; each restore blocks, so
// stateMtx is held only around the bookkeeping. Once the sink is injected,
// the engine thread is the only one that changes the unpaid list, so the copy
// taken here stays current.
void settleUnpaid(CoreAudioSinkImpl* impl, const std::string& skipUid) {
    std::vector<RateDebtBook::Entry> unpaid;
    {
        std::lock_guard<std::mutex> lock(impl->stateMtx);
        unpaid = impl->debts.unpaid();
    }
    bool changed = false;
    for (const RateDebtBook::Entry& debt : unpaid) {
        if (debt.deviceId == skipUid) {
            continue;
        }
        const AudioDeviceID dev     = deviceByUid(debt.deviceId);
        const double        current =
            (dev != kAudioObjectUnknown) ? deviceNominalRate(dev) : 0.0;
        std::optional<RateDebtBook::Entry> stillOwed;  // nullopt: the debt is gone
        switch (RateDebtBook::settlement(debt, current)) {
            case RateDebtBook::Settlement::Keep:
                continue;  // absent: nothing to do yet
            case RateDebtBook::Settlement::Moot:
                sinkLog(impl->logOut,
                        "CoreAudioSink: unpaid rate debt on '%s' is moot (device at "
                        "%.0f Hz, not the borrowed %u Hz); dropped",
                        debt.deviceId.c_str(), current, debt.borrowedHz);
                break;
            case RateDebtBook::Settlement::Restore: {
                double     restored = 0.0;
                const bool reached  = setDeviceNominalRate(
                    dev, static_cast<double>(debt.originalHz), &restored);
                if (reached) {
                    sinkLog(impl->logOut,
                            "CoreAudioSink: repaid unpaid rate debt on '%s': %u -> "
                            "%.0f Hz",
                            debt.deviceId.c_str(), debt.borrowedHz, restored);
                } else {
                    sinkLog(impl->logOut,
                            "CoreAudioSink: repay of unpaid rate debt on '%s' to %u Hz "
                            "FAILED (device at %.0f Hz); the debt is kept",
                            debt.deviceId.c_str(), debt.originalHz, restored);
                    if (restored <= 0.0 ||
                        RateLedger::ratesEqual(restored,
                                               static_cast<double>(debt.borrowedHz))) {
                        continue;  // unchanged: still owed as recorded
                    }
                    // It landed on a third rate: that is where a repay must find it.
                    stillOwed = debt;
                    stillOwed->borrowedHz =
                        static_cast<std::uint32_t>(std::lround(restored));
                }
                break;
            }
        }
        std::lock_guard<std::mutex> lock(impl->stateMtx);
        (void)impl->debts.takeUnpaid(debt.deviceId);
        if (stillOwed) {
            impl->debts.keepUnpaid(*stillOwed);
        }
        changed = true;
    }
    if (changed) {
        publishDebt(impl);
    }
}

}  // namespace

CoreAudioSink::CoreAudioSink()
    : m_impl(std::make_unique<CoreAudioSinkImpl>()) {
    // System-wide ears, alive for the sink's whole life so pickers can
    // refresh even while Stopped. Registration failure is logged and degrades
    // to deafness to external changes, never fatal.
    AudioObjectPropertyAddress defAddr{kAudioHardwarePropertyDefaultOutputDevice,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    AudioObjectPropertyAddress listAddr{kAudioHardwarePropertyDevices,
                                        kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
    const OSStatus s1 = AudioObjectAddPropertyListener(
        kAudioObjectSystemObject, &defAddr, onSystemObjectEvent, m_impl.get());
    const OSStatus s2 = AudioObjectAddPropertyListener(
        kAudioObjectSystemObject, &listAddr, onSystemObjectEvent, m_impl.get());
    m_impl->systemListeners = (s1 == noErr && s2 == noErr);
    if (!m_impl->systemListeners) {
        std::fprintf(stderr,
                     "CoreAudioSink: system property listeners not installed "
                     "(%d/%d); device events disabled\n",
                     static_cast<int>(s1), static_cast<int>(s2));
    }
}

CoreAudioSink::~CoreAudioSink() {
    close();
    if (m_impl->systemListeners) {
        AudioObjectPropertyAddress defAddr{
            kAudioHardwarePropertyDefaultOutputDevice,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectPropertyAddress listAddr{kAudioHardwarePropertyDevices,
                                            kAudioObjectPropertyScopeGlobal,
                                            kAudioObjectPropertyElementMain};
        AudioObjectRemovePropertyListener(kAudioObjectSystemObject, &defAddr,
                                          onSystemObjectEvent, m_impl.get());
        AudioObjectRemovePropertyListener(kAudioObjectSystemObject, &listAddr,
                                          onSystemObjectEvent, m_impl.get());
        m_impl->systemListeners = false;
    }
}

// ---------------------------------------------------------------------------
// Read the target output device's capabilities (the pinned device, else the
// system default), fresh. Pure query: it touches no AUHAL and changes no
// device state, so it is safe to call before open() and at every rate
// decision. A failure to resolve the device yields an empty, non-switchable
// capability set, which the RateManager reads as "cannot switch, resample at
// the (unknown) current rate", the safe interpretation.
SinkCapabilities CoreAudioSink::capabilities() const {
    SinkCapabilities caps;

    const AudioDeviceID dev = resolveTargetDevice(m_impl->targetDeviceUid);
    if (dev == kAudioObjectUnknown) {
        caps.deviceName    = m_impl->targetDeviceUid.empty()
                                 ? "no default output device"
                                 : "selected output device not found";
        caps.currentRate   = 0;
        caps.canSwitchRate = false;
        return caps;
    }

    caps.deviceName    = deviceName(dev);
    caps.currentRate   = static_cast<std::uint32_t>(deviceNominalRate(dev));
    caps.canSwitchRate = deviceRateSettable(dev);

    const std::vector<AudioValueRange> ranges = availableRates(dev);
    caps.rates.reserve(ranges.size());
    for (const AudioValueRange& r : ranges) {
        caps.rates.push_back(
            RateRange{static_cast<std::uint32_t>(r.mMinimum),
                      static_cast<std::uint32_t>(r.mMaximum)});
    }
    return caps;
}

// ---------------------------------------------------------------------------
// The hardware list, UID-keyed. isDefault marks the CURRENT system
// default so a picker can label it; devices that fail to produce a UID are
// skipped rather than listed unaddressably.
std::vector<AudioDeviceInfo> CoreAudioSink::enumerateDevices() const {
    std::vector<AudioDeviceInfo> out;
    const AudioDeviceID          def = defaultOutputDevice();
    for (const AudioDeviceID dev : outputDeviceIds()) {
        AudioDeviceInfo info;
        info.id = deviceUid(dev);
        if (info.id.empty()) {
            continue;
        }
        info.name      = deviceName(dev);
        info.isDefault = (dev == def);
        out.push_back(std::move(info));
    }
    return out;
}

// Pin by UID (empty = follow the system default). A pin that does not
// currently resolve is REFUSED rather than stored: the engine surfaces the
// refusal as an error and the previous resolution stays in force, which is
// what a picker offering only live devices expects. Selection never touches
// the open unit; the engine drives the reopen boundary.
bool CoreAudioSink::selectDevice(const std::string& deviceId) {
    if (deviceId.empty()) {
        m_impl->targetDeviceUid.clear();
        return true;
    }
    if (deviceByUid(deviceId) == kAudioObjectUnknown) {
        sinkLog(m_impl->logOut,
                "CoreAudioSink: selectDevice: no output device with UID '%s'",
                deviceId.c_str());
        return false;
    }
    m_impl->targetDeviceUid = deviceId;
    return true;
}

bool CoreAudioSink::open(const AudioFormat& sourceFormat,
                         const RateDecision& decision, IPullSource* source) {
    if (!sourceFormat.isValid() || source == nullptr) {
        sinkLog(m_impl->logOut, "CoreAudioSink: open() called with an invalid "
                                "format or null source");
        return false;
    }
    if (m_impl->opened) {
        close();
    }

    m_impl->source   = source;
    m_impl->channels = static_cast<std::size_t>(sourceFormat.channels);
    {
        std::lock_guard<std::mutex> lock(m_impl->stateMtx);  // forgiveness reads working
        m_impl->working = sourceFormat;
    }

    // 1. Resolve the output device (the pinned device, or the system default),
    // remember its rate for restore.
    const AudioDeviceID dev = resolveTargetDevice(m_impl->targetDeviceUid);
    if (dev == kAudioObjectUnknown) {
        sinkLog(m_impl->logOut,
                m_impl->targetDeviceUid.empty()
                    ? "CoreAudioSink: no default output device"
                    : "CoreAudioSink: selected output device not found");
        m_impl->source = nullptr;
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_impl->stateMtx);
        m_impl->device          = dev;
        m_impl->ledger.beginSession(deviceNominalRate(dev));
        m_impl->deviceUidStr    = deviceUid(dev);   // the debt events' persistent key
        m_impl->deviceNameStr   = deviceName(dev);  // the failure event's label
        m_impl->failureReported = false;            // a fresh open, a fresh budget
        m_impl->followingDefault = m_impl->targetDeviceUid.empty();
    }

    // 2. Create the AUHAL and bind it to the device.
    AudioComponentDescription desc{};
    desc.componentType         = kAudioUnitType_Output;
    desc.componentSubType      = kAudioUnitSubType_HALOutput;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;

    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (comp == nullptr) {
        sinkLog(m_impl->logOut, "CoreAudioSink: no AUHAL output component");
        m_impl->source = nullptr;
        return false;
    }
    if (!osOk(AudioComponentInstanceNew(comp, &m_impl->unit),
              "AudioComponentInstanceNew", m_impl->logOut)) {
        m_impl->source = nullptr;
        return false;
    }
    if (!osOk(AudioUnitSetProperty(m_impl->unit, kAudioOutputUnitProperty_CurrentDevice,
                                   kAudioUnitScope_Global, 0, &dev, sizeof(dev)),
              "set CurrentDevice", m_impl->logOut)) {
        close();
        return false;
    }

    // An earlier session on this device may have closed without repaying
    // (unplugged mid-play, a refused restore). If the device still sits at
    // that debt's borrowed rate, its original becomes this session's, so the
    // session owes it without a transition of its own and its close repays
    // it; if the device moved since, the debt is moot. Taken here, past every
    // failure that returns without close(), so a carried debt always reaches
    // a close.
    {
        bool                               carried = false;
        std::optional<RateDebtBook::Entry> unpaid;
        double                             nowRate = 0.0;
        {
            std::lock_guard<std::mutex> lock(m_impl->stateMtx);
            unpaid = m_impl->debts.takeUnpaid(m_impl->deviceUidStr);
            if (unpaid) {
                carried = m_impl->ledger.carry(static_cast<double>(unpaid->originalHz),
                                               static_cast<double>(unpaid->borrowedHz));
                nowRate = m_impl->ledger.knownRate();
            }
        }
        if (unpaid && carried) {
            sinkLog(m_impl->logOut,
                    "CoreAudioSink: carrying the unpaid rate debt on %s (restore to "
                    "%u Hz at close)",
                    m_impl->deviceNameStr.c_str(), unpaid->originalHz);
        } else if (unpaid) {
            sinkLog(m_impl->logOut,
                    "CoreAudioSink: unpaid rate debt on %s is moot (device at %.0f Hz, "
                    "not the borrowed %u Hz); dropped",
                    m_impl->deviceNameStr.c_str(), nowRate, unpaid->borrowedHz);
        }
    }

    // 3. Start listening on the bound device BEFORE touching its rate:
    // nominal-rate changes (external assertions from here to close; our own
    // sets are recognized by the ledger), liveness (the output failure event),
    // and IO overloads (breadcrumb). Installed first so the notification our
    // own switch produces is classified by the ledger like every later one,
    // rather than arriving at a listener installed after the fact with no
    // context. A listener that fails to install is logged and
    // leaves the sink deaf to that one event, never a failed open; close()
    // removes whatever was installed, on every failure path below too.
    {
        AudioObjectPropertyAddress rateAddr{
            kAudioDevicePropertyNominalSampleRate,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        m_impl->deviceListener =
            (AudioObjectAddPropertyListener(dev, &rateAddr, onDeviceRateEvent,
                                            m_impl.get()) == noErr);
        AudioObjectPropertyAddress aliveAddr{
            kAudioDevicePropertyDeviceIsAlive,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        m_impl->aliveListener =
            (AudioObjectAddPropertyListener(dev, &aliveAddr, onDeviceAliveEvent,
                                            m_impl.get()) == noErr);
        AudioObjectPropertyAddress overloadAddr{
            kAudioDeviceProcessorOverload,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        m_impl->overloadListener =
            (AudioObjectAddPropertyListener(dev, &overloadAddr, onDeviceOverloadEvent,
                                            m_impl.get()) == noErr);
        if (!m_impl->deviceListener || !m_impl->aliveListener ||
            !m_impl->overloadListener) {
            sinkLog(m_impl->logOut,
                    "CoreAudioSink: device listeners not all installed (rate %d, "
                    "alive %d, overload %d)",
                    m_impl->deviceListener ? 1 : 0, m_impl->aliveListener ? 1 : 0,
                    m_impl->overloadListener ? 1 : 0);
        }
    }

    // 4. Execute the rate decision. The policy already decided; here we only act.
    // Switch the device nominal rate to the chosen rate iff the decision asks,
    // with the ledger told our own set is in progress for the listener above,
    // then hand the ledger the rate the device ended up at. The debt follows
    // the one rule the ledger has: does the device now sit off the rate it had
    // when the session opened (a switch that lands on a third rate is a debt
    // too, even though it did not reach its target). No advertised-list gate
    // here: that reasoning is the RateManager's and is already folded into
    // decision.switchDevice / decision.deviceRate.
    double switchedTo = 0.0;  // where our switch left the device, for step 6
    if (decision.switchDevice) {
        {
            std::lock_guard<std::mutex> lock(m_impl->stateMtx);
            m_impl->ledger.beginOwnChange();
        }
        double achieved = 0.0;
        const bool reached =
            setDeviceNominalRate(dev, static_cast<double>(decision.deviceRate),
                                 &achieved);
        const double nowRate =
            (achieved > 0.0) ? achieved : deviceNominalRate(dev);
        {
            std::lock_guard<std::mutex> lock(m_impl->stateMtx);
            m_impl->ledger.endOwnChange(nowRate);
        }
        switchedTo = nowRate;
        sinkLog(m_impl->logOut,
                "CoreAudioSink: switch -> %u Hz %s (device now %.0f Hz)",
                decision.deviceRate, reached ? "reached" : "NOT reached",
                nowRate);
    } else {
        sinkLog(m_impl->logOut,
                "CoreAudioSink: no device switch (target %u Hz, %s)",
                decision.deviceRate,
                decision.resampleNeeded ? "resample expected"
                                        : "already at rate");
    }

    // 5. The source format on the input scope (buildAsbd), then the channel
    // layout and map that describe its channels to the unit.
    const AudioStreamBasicDescription asbd = buildAsbd(sourceFormat);
    if (!osOk(AudioUnitSetProperty(m_impl->unit, kAudioUnitProperty_StreamFormat,
                                   kAudioUnitScope_Input, 0, &asbd, sizeof(asbd)),
              "set StreamFormat", m_impl->logOut)) {
        close();
        return false;
    }
    applyChannelLayout(m_impl->unit, dev, sourceFormat, m_impl->logOut);

    AURenderCallbackStruct cb{};
    cb.inputProc       = &renderCallback;
    cb.inputProcRefCon = m_impl.get();
    if (!osOk(AudioUnitSetProperty(m_impl->unit, kAudioUnitProperty_SetRenderCallback,
                                   kAudioUnitScope_Input, 0, &cb, sizeof(cb)),
              "set RenderCallback", m_impl->logOut)) {
        close();
        return false;
    }
    if (!osOk(AudioUnitInitialize(m_impl->unit), "AudioUnitInitialize",
              m_impl->logOut)) {
        close();
        return false;
    }

    // 6. Honest device rate from the AUHAL output scope; decides MEASURED
    // bit-perfect, which can disagree with the decision's prediction if a
    // device accepted a switch but did not truly clock it. Read AFTER
    // AudioUnitInitialize: a read before it can still report the pre-switch
    // rate. After our own switch even this read can lag the device for a
    // moment, so measureOutputScope holds one that disagrees with the switch
    // until the unit has followed, and the measurement is committed, and the
    // unit started, only then.
    double auhalDeviceRate = 0.0;
    if (!measureOutputScope(m_impl->unit, decision.switchDevice, switchedTo,
                            m_impl->logOut, &auhalDeviceRate)) {
        close();
        return false;
    }
    m_impl->deviceRate.store(auhalDeviceRate, std::memory_order_relaxed);
    const bool openBitPerfect =
        ratesEqual(auhalDeviceRate, sourceFormat.sampleRate);

    sinkLog(m_impl->logOut,
            "CoreAudioSink: source %u Hz, device %.0f Hz -> %s",
            sourceFormat.sampleRate, auhalDeviceRate,
            openBitPerfect ? "bit-perfect" : "resampled by device");

    // 7. The alteration watches, after the rate switch (file header), and a
    // fresh record of what the getters reported, so the engine's first read
    // of this open logs the device's facts.
    installAlterationListeners(*m_impl, dev);
    m_impl->reportedGain.reset();
    m_impl->reportedDepth.reset();

    m_impl->opened = true;
    publishDebt(m_impl.get());  // the ledger shape this open produced
    return true;
}

// ---------------------------------------------------------------------------
// The in-place transition. The engine calls this with the unit open and parked
// (AudioOutputUnitStop returned). A close-then-open boundary would cost two
// nominal-rate transitions (restore the session's original rate, then switch
// to the new track's rate), the second of them potentially cross-family, which
// is precisely the churn implicated in the AppleMCA2-T8112 kernel panic. This
// does ONE transition on the existing unit and touches the driver as little as
// possible: uninitialize, move the nominal rate iff the decision asks, set the
// input-scope format for the new source, re-initialize, re-measure. No
// dispose/new, no mid-session restore; the session ledger (the rate from the
// first open) accumulates and the final close() repays it once.
bool CoreAudioSink::reconfigure(const AudioFormat& sourceFormat,
                                const RateDecision& decision) {
    if (!m_impl->opened || m_impl->unit == nullptr || !sourceFormat.isValid()) {
        return false;
    }

    // Device pinning: retune only the SAME device this unit is bound to. The
    // resolved device is the pinned device when one is set, else the system default;
    // either way, a mid-session change of the resolution must take the
    // close+open road, so the old device gets its rate restored and the new
    // one a genuinely fresh open. Declining here touches nothing, the
    // clean-refusal half of the contract.
    const AudioDeviceID dev = resolveTargetDevice(m_impl->targetDeviceUid);
    if (dev == kAudioObjectUnknown || dev != m_impl->device) {
        sinkLog(m_impl->logOut,
                "CoreAudioSink: reconfigure declined (resolved output device "
                "changed); close+open fallback will re-resolve");
        return false;
    }

    // 1. Quiesce the unit so the rate and format changes land on an
    // uninitialized AU. Past this point a failure returns false in a degraded
    // state, which the contract permits: the engine's fallback close() copes
    // (uninitialize again is harmless, dispose and the rate restore proceed).
    if (!osOk(AudioUnitUninitialize(m_impl->unit),
              "AudioUnitUninitialize (reconfigure)", m_impl->logOut)) {
        return false;
    }

    // 2. Execute the rate decision on the live device binding. The ledger
    // keeps the SESSION's first-open rate as the original, and the debt is
    // "does the device now sit anywhere other than that original", so a
    // transition landing back ON the original rate repays the debt by itself
    // and the final close then correctly restores nothing.
    double switchedTo = 0.0;  // where our switch left the device, for step 5
    if (decision.switchDevice) {
        // Tell the ledger BEFORE the set, so the persistent nominal-rate
        // listener takes a notification delivered during the set as our own
        // rather than forgiving the ledger for it; the rate the set leaves
        // covers the notifications delivered after it.
        {
            std::lock_guard<std::mutex> lock(m_impl->stateMtx);
            m_impl->ledger.beginOwnChange();
        }
        double achieved = 0.0;
        const bool reached =
            setDeviceNominalRate(dev, static_cast<double>(decision.deviceRate),
                                 &achieved);
        const double nowRate =
            (achieved > 0.0) ? achieved : deviceNominalRate(dev);
        {
            std::lock_guard<std::mutex> lock(m_impl->stateMtx);
            m_impl->ledger.endOwnChange(nowRate);
        }
        switchedTo = nowRate;
        sinkLog(m_impl->logOut,
                "CoreAudioSink: reconfigure: switch -> %u Hz %s (device now "
                "%.0f Hz)",
                decision.deviceRate, reached ? "reached" : "NOT reached",
                nowRate);
    } else {
        sinkLog(m_impl->logOut,
                "CoreAudioSink: reconfigure: no device switch (target %u Hz, "
                "%s)",
                decision.deviceRate,
                decision.resampleNeeded ? "resample expected"
                                        : "already at rate");
    }

    // 3. Input-scope stream format for the NEW source (buildAsbd, the same
    // shape as open()'s) and its channel layout and map. The render callback
    // and its refcon are untouched: same impl, same (engine-reconfigured) ring
    // source behind it, so no SetRenderCallback round trip.
    const AudioStreamBasicDescription asbd = buildAsbd(sourceFormat);
    if (!osOk(AudioUnitSetProperty(m_impl->unit, kAudioUnitProperty_StreamFormat,
                                   kAudioUnitScope_Input, 0, &asbd, sizeof(asbd)),
              "set StreamFormat (reconfigure)", m_impl->logOut)) {
        return false;
    }
    applyChannelLayout(m_impl->unit, dev, sourceFormat, m_impl->logOut);

    // 4. Re-initialize; only now commit the working format and channel count
    // (the render callback's memset math), so a failed retune leaves them
    // describing the last configuration that actually ran. RT is parked, so
    // the write is race-free.
    if (!osOk(AudioUnitInitialize(m_impl->unit),
              "AudioUnitInitialize (reconfigure)", m_impl->logOut)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_impl->stateMtx);  // forgiveness reads working
        m_impl->working = sourceFormat;
    }
    m_impl->channels = static_cast<std::size_t>(sourceFormat.channels);

    // 5. Honest measurement, the same discipline as open()'s: read after the
    // initialize, and after our own switch held by measureOutputScope until
    // the unit has followed the device. A re-initialize that fails there
    // leaves the unit uninitialized, which the close+open fallback copes with.
    double auhalDeviceRate = 0.0;
    if (!measureOutputScope(m_impl->unit, decision.switchDevice, switchedTo,
                            m_impl->logOut, &auhalDeviceRate)) {
        return false;
    }
    m_impl->deviceRate.store(auhalDeviceRate, std::memory_order_relaxed);
    const bool retunedBitPerfect =
        ratesEqual(auhalDeviceRate, sourceFormat.sampleRate);

    sinkLog(m_impl->logOut,
            "CoreAudioSink: source %u Hz, device %.0f Hz -> %s",
            sourceFormat.sampleRate, auhalDeviceRate,
            retunedBitPerfect ? "bit-perfect" : "resampled by device");

    publishDebt(m_impl.get()); // the ledger shape after this boundary
    return true;
}

// ---------------------------------------------------------------------------
bool CoreAudioSink::start() {
    if (!m_impl->opened) {
        return false;
    }
    if (m_impl->started) {
        return true;
    }
    if (!osOk(AudioOutputUnitStart(m_impl->unit), "AudioOutputUnitStart",
              m_impl->logOut)) {
        return false;  // open and parked; the engine ends the session
    }
    m_impl->started = true;
    return true;
}

void CoreAudioSink::stop() {
    if (m_impl->started) {
        osOk(AudioOutputUnitStop(m_impl->unit), "AudioOutputUnitStop",
             m_impl->logOut);
        m_impl->started = false;
    }
}

void CoreAudioSink::close() {
    // Stop listening to the device BEFORE the restore below, so the
    // restore's own notification never needs suppressing (and a race between
    // an external change and this close resolves as "closing anyway"). The
    // liveness, overload and alteration listeners go at the same time, so a
    // device dying during its own close reports nothing.
    removeAlterationListeners(*m_impl);
    if (m_impl->deviceListener) {
        AudioObjectPropertyAddress rateAddr{
            kAudioDevicePropertyNominalSampleRate,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectRemovePropertyListener(m_impl->device, &rateAddr,
                                          onDeviceRateEvent, m_impl.get());
        m_impl->deviceListener = false;
    }
    if (m_impl->aliveListener) {
        AudioObjectPropertyAddress aliveAddr{
            kAudioDevicePropertyDeviceIsAlive,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectRemovePropertyListener(m_impl->device, &aliveAddr,
                                          onDeviceAliveEvent, m_impl.get());
        m_impl->aliveListener = false;
    }
    if (m_impl->overloadListener) {
        AudioObjectPropertyAddress overloadAddr{
            kAudioDeviceProcessorOverload,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectRemovePropertyListener(m_impl->device, &overloadAddr,
                                          onDeviceOverloadEvent, m_impl.get());
        m_impl->overloadListener = false;
    }
    if (m_impl->unit != nullptr) {
        if (m_impl->started) {
            AudioOutputUnitStop(m_impl->unit);
            m_impl->started = false;
        }
        AudioUnitUninitialize(m_impl->unit);
        AudioComponentInstanceDispose(m_impl->unit);
        m_impl->unit = nullptr;
    }

    // Restore the device's original nominal rate if WE changed it. Leaving a
    // device at a rate its hardware does not faithfully clock corrupts all
    // system audio, so this is mandatory, not etiquette. A restore that does
    // not reach the original (the device is gone, refused the set, or settled
    // elsewhere) is not reported as done: the debt moves to the unpaid list,
    // stays published, and is repaid when the device is back. A device with
    // no persistent id cannot be kept that way, and the log says so.
    const bool    wasOpened     = m_impl->opened;
    bool          restoreNeeded = false;
    bool          restoreFailed = false;
    double        restoreTo     = 0.0;
    double        borrowed      = 0.0;
    AudioDeviceID restoreDev    = kAudioObjectUnknown;
    std::string   closedUid;
    {
        std::lock_guard<std::mutex> lock(m_impl->stateMtx);
        restoreNeeded = m_impl->ledger.owes() &&
                        m_impl->device != kAudioObjectUnknown;
        restoreTo  = m_impl->ledger.originalRate();
        borrowed   = m_impl->ledger.knownRate();
        restoreDev = m_impl->device;
        closedUid  = m_impl->deviceUidStr;
    }
    if (restoreNeeded) {
        // The restore's wait blocks; the mutex is NOT held across it.
        double     restored = 0.0;
        const bool reached  = setDeviceNominalRate(restoreDev, restoreTo, &restored);
        if (reached) {
            sinkLog(m_impl->logOut, "CoreAudioSink: restored device rate to %.0f Hz",
                    restored);
        } else if (closedUid.empty()) {
            // The unpaid list is keyed by the persistent id, the one name that
            // still means this device after it has gone and come back.
            sinkLog(m_impl->logOut,
                    "CoreAudioSink: restore of device rate to %.0f Hz FAILED (%s); "
                    "the device has no persistent id, so the debt is not kept",
                    restoreTo, m_impl->deviceNameStr.c_str());
        } else {
            sinkLog(m_impl->logOut,
                    "CoreAudioSink: restore of device rate to %.0f Hz FAILED (%s); "
                    "the debt is kept",
                    restoreTo, m_impl->deviceNameStr.c_str());
        }
        std::lock_guard<std::mutex> lock(m_impl->stateMtx);
        if (!reached) {
            // A later repay must find the device where it sits now: where the
            // failed restore landed, or, when nothing could be read (gone), the
            // rate this session left it at.
            const double now = (restored > 0.0) ? restored : borrowed;
            m_impl->debts.keepUnpaid(RateDebtBook::Entry{
                .deviceId   = closedUid,
                .originalHz = static_cast<std::uint32_t>(std::lround(restoreTo)),
                .borrowedHz = static_cast<std::uint32_t>(std::lround(now)),
            });
        }
        m_impl->ledger.settle();  // the session's own claim ends either way
        restoreFailed = !reached;
    }
    publishDebt(m_impl.get()); // a repaid debt's clear; a kept one publishes nothing

    // Other devices' unpaid debts are not settled here: the engine asks for
    // that where a session ends (settleRateDebts()), because a close may be
    // the first half of a reopen onto one of those devices, and that open
    // carries the debt without a restore followed by a new switch. What this
    // close leaves for that settle is the device not to retry at once: the
    // one whose restore just failed. A session that closed without a failure
    // ends the hold on an earlier one; a close that had no session leaves it.
    if (restoreFailed) {
        m_impl->restoreJustFailedUid = closedUid;
    } else if (wasOpened) {
        m_impl->restoreJustFailedUid.clear();
    }

    m_impl->opened = false;
    m_impl->source = nullptr;
}

// ---------------------------------------------------------------------------
AudioFormat CoreAudioSink::currentFormat() const {
    return m_impl->working;
}

// ---------------------------------------------------------------------------
// The crash-recovery restore. Runs pre-injection with no logger
// installed, so diagnostics go to stderr; the owner narrates to its own
// console. Conservative by design: a device that anyone has since moved is
// left exactly as found. A device that is away, or whose restore missed, keeps
// its debt: it joins the unpaid list as already published, because the
// owner's record holds it, so the carry and settle paths repay it and the
// owner hears only what changes from here.
StaleDebtOutcome CoreAudioSink::repayStaleRateDebt(const std::string& deviceId,
                                                   std::uint32_t originalRateHz,
                                                   std::uint32_t borrowedRateHz) {
    if (deviceId.empty() || originalRateHz == 0 || borrowedRateHz == 0) {
        return StaleDebtOutcome::Discarded;
    }
    RateDebtBook::Entry debt{.deviceId   = deviceId,
                             .originalHz = originalRateHz,
                             .borrowedHz = borrowedRateHz};
    const AudioDeviceID dev     = deviceByUid(deviceId);
    const double        current =
        (dev != kAudioObjectUnknown) ? deviceNominalRate(dev) : 0.0;
    switch (RateDebtBook::settlement(debt, current)) {
        case RateDebtBook::Settlement::Keep: {
            std::fprintf(stderr,
                         "CoreAudioSink: stale rate ledger names %s ('%s'); its "
                         "debt is kept until it returns\n",
                         dev == kAudioObjectUnknown
                             ? "an absent device"
                             : "a device whose rate cannot be read",
                         deviceId.c_str());
            std::lock_guard<std::mutex> lock(m_impl->stateMtx);
            m_impl->debts.adoptPersisted(debt);
            return StaleDebtOutcome::Kept;
        }
        case RateDebtBook::Settlement::Moot:
            std::fprintf(stderr,
                         "CoreAudioSink: stale rate ledger for '%s' is moot "
                         "(device at %.0f Hz, not the borrowed %u); leaving it\n",
                         deviceId.c_str(), current, borrowedRateHz);
            return StaleDebtOutcome::Discarded;
        case RateDebtBook::Settlement::Restore:
            break;
    }
    double restored = 0.0;
    if (setDeviceNominalRate(dev, static_cast<double>(originalRateHz), &restored)) {
        std::fprintf(stderr,
                     "CoreAudioSink: repaid stale rate debt on '%s': %u -> %.0f Hz "
                     "(restored)\n",
                     deviceId.c_str(), borrowedRateHz, restored);
        return StaleDebtOutcome::Repaid;
    }
    std::fprintf(stderr,
                 "CoreAudioSink: repay of stale rate debt on '%s' to %u Hz FAILED "
                 "(device at %.0f Hz); the debt is kept\n",
                 deviceId.c_str(), originalRateHz, restored);
    std::lock_guard<std::mutex> lock(m_impl->stateMtx);
    m_impl->debts.adoptPersisted(debt);
    if (restored > 0.0 && !ratesEqual(restored, static_cast<double>(borrowedRateHz))) {
        // It landed on a third rate: that is where a repay must find it. The
        // published record keeps the rate the owner holds, so the next
        // publication corrects the owner.
        debt.borrowedHz = static_cast<std::uint32_t>(std::lround(restored));
        m_impl->debts.keepUnpaid(debt);
    }
    return StaleDebtOutcome::Kept;
}

// The bound device is skipped: its debt, if it had one, was carried into the
// session open on it, and that session's close repays it. With no session
// open, the device skipped is the one whose restore the latest close just saw
// fail, once: retrying it a moment later would only block again.
void CoreAudioSink::settleRateDebts() {
    std::string skip = std::move(m_impl->restoreJustFailedUid);
    m_impl->restoreJustFailedUid.clear();
    if (m_impl->opened) {
        std::lock_guard<std::mutex> lock(m_impl->stateMtx);
        skip = m_impl->deviceUidStr;
    }
    settleUnpaid(m_impl.get(), skip);
}

void CoreAudioSink::setEventListener(ISinkEventListener* listener) {
    std::lock_guard<std::mutex> lock(m_impl->stateMtx);
    m_impl->events = listener;
}

// ---------------------------------------------------------------------------
// The sink-console seams. setLogOutput just parks the non-owning pointer;
// the Engine installs itself at injection and outlives this sink, so no
// lifetime dance is needed here. measuredDeviceRateHz exposes the AUHAL
// output-scope measurement the open-time log line judges, rounded to the
// nearest Hz (the scope reports a double; nominal rates are integers in
// practice, and the RateManager side of the comparison is integral), gated on
// opened so a closed sink honestly reports "no measurement" rather than a
// stale rate.
void CoreAudioSink::setLogOutput(ILogOutput* out) {
    m_impl->logOut = out;
}

std::uint32_t CoreAudioSink::measuredDeviceRateHz() const {
    const double rate = m_impl->deviceRate.load(std::memory_order_relaxed);
    if (!m_impl->opened || rate <= 0.0) {
        return 0;
    }
    return static_cast<std::uint32_t>(std::round(rate));
}

// ---------------------------------------------------------------------------
// What alters the samples past the engine, read live from the bound device
// (file header). Engine thread, like every reader of these: the engine calls
// them after each open() and reconfigure() and on each alteration nudge, which
// is also what makes the log lines safe here, and the reported-fact record
// they keep is engine-thread state. A closed sink reports nothing.
OutputAlterations CoreAudioSink::outputAlterations() const {
    if (!m_impl->opened) {
        return 0;
    }
    const DeviceGain        gain = readDeviceGain(m_impl->device);
    const OutputAlterations mask = gainAlterations(gain);
    if (m_impl->reportedGain != mask) {
        m_impl->reportedGain = mask;
        logDeviceGain(m_impl->logOut, m_impl->device, gain, mask);
    }
    return mask;
}

std::uint16_t CoreAudioSink::realizedDepthBits() const {
    if (!m_impl->opened) {
        return 0;
    }
    const std::optional<AudioStreamBasicDescription> format =
        outputPhysicalFormat(m_impl->device);
    const std::uint16_t depth =
        format ? depthOfPhysicalFormat(*format) : std::uint16_t{0};
    if (m_impl->reportedDepth != depth) {
        m_impl->reportedDepth = depth;
        logPhysicalFormat(m_impl->logOut, format);
    }
    return depth;
}

}  // namespace rawform::audio
