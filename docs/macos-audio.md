# rawform on macOS: CoreAudio audio

rawform's macOS audio backend is a CoreAudio client (an AUHAL output unit
bound to one device). This note explains what it does with the output
device, what bit-perfect means on this backend, and what the crash ledger
is for. It is the macOS counterpart of `linux-audio.md`; the two backends
reach the same goal by different means, and the differences are the point
of this page.

## Bit-perfect playback and the device's nominal rate

When bit-perfect output is enabled (Settings > Playback, the default),
rawform sets the output device's nominal sample rate to each track's rate
when the device supports it, with the nearest supported rate in the same
family as the fallback (a 192 kHz track plays at 96 kHz on a device that
tops out at 96 kHz). This is the same switch Audio MIDI Setup makes, and it
is device-wide: while a track plays at a switched rate, every other
application's audio is resampled by CoreAudio to that rate. There is no
per-stream rate on this backend, so there is nothing to scope the switch
to rawform alone.

The switch happens once per track boundary that needs it; a track at the
device's current rate causes no transition. The device is given its own
rate back when playback stops (Stop, or the end of the last track) and when
rawform quits. With bit-perfect off, rawform never touches the device rate
and every track is resampled to whatever the device is set to; turning the
policy off while a switched rate is in force restores the device at the
next track.

The player bar reports the measured outcome, not the request: "(Bit
Perfect)" when the device clocks the track's rate (read back from the unit
after initialization, because a device can accept a rate set and still
settle elsewhere), "(Resampled to N Hz)" when it does not. On this backend
the claim also covers rawform's own gain (unity), the output device's
volume, and its bit depth:

- The device's volume counts when it is below full, when its balance is off
  center (on a device with a volume control per channel), or when it is
  muted; the player bar then reads "(Volume Adjusted by System)". CoreAudio
  does not say whether a device applies its volume to the samples or turns
  down its analog output, so any volume below full counts, and the claim is
  conservative on a device that does the latter. Such a device reads
  "(Volume Adjusted by System)" whenever its volume is below full, although
  the stream it receives is untouched. A device with no volume control
  counts nothing. To keep the samples untouched for certain, leave the
  system volume at full and set the listening level on the DAC or the
  amplifier.
- The depth is the physical format of the device's output stream, the one
  Audio MIDI Setup shows. A float format, which the built-in speakers use,
  carries any source's depth; a device set to an integer format with fewer
  bits than the track reads "(24-bit source, 16-bit output)". A source above
  24 bits is reported as "(32-bit source, 24-bit output)", the float32
  pipeline's limit.

Either change, made while a track plays, shows in the player bar within a
moment.

## Output devices

The Settings > Playback device picker lists every output-capable device by
its unique identifier.

- "Follow system default" (the default choice) tracks the system's output
  selection. When the default changes (a device is plugged in or unplugged,
  or picked in System Settings), playback moves to the new default at the
  listening position; unplugging headphones mid-track continues on the
  speakers from the same spot.
- Picking a concrete device pins rawform's audio to it, even if the system
  default later moves. The pin is remembered across launches; a pinned
  device that is not connected at startup is shown as "(not connected)",
  and rawform plays on the default until it returns. A pinned device that
  disappears while playing ends the session with "output failed: output
  device '...' disconnected" in the console, and the pin is kept so the
  choice stays visible.

Channel layouts: mono reaches both speakers. A source with three or more
channels follows the device's speaker configuration (Audio MIDI Setup,
Configure Speakers): each channel plays on the output configured for its
speaker, so a 4.0 track's back center reaches the back center speaker, not
the LFE. Apple's 7.1 configuration calls its side speakers Ls and Rs and its
rear speakers Rls and Rrs: a 7.1 track plays its side pair on Ls and Rs and
its rear pair on Rls and Rrs, and a 5.1 track plays its surround pair on Ls
and Rs, the sides. The 7.1.4 configuration's top rear speakers (Ltr and Rtr)
play a track's top back pair. A track whose only surround pair the
configuration does not name plays it on the configuration's other surround
pair: a 5.1 track with side surrounds plays them on a 5.1 configuration's Ls
and Rs. A speaker the configuration does not name keeps its channel number.
A source with more channels than the device (a 5.1 track on a stereo device)
plays only what the device has outputs for, the front pair on a stereo
device; the AUHAL does not downmix, and rawform does not add a mixer stage on
this backend.

## Crash recovery: `rate_ledger.yaml`

Because the rate switch is device-wide and is repaid only when the device
closes, a session that dies holding a switched rate would leave the device
at that rate for every other application. rawform therefore writes
`rate_ledger.yaml` (in the config directory, next to `playback.yaml`) the
moment a session borrows a rate, recording each device, its original rate
and the borrowed one, and removes a device's entry when its debt is repaid;
the file goes with the last entry. The file exists only while a rate change
is in force, so on a healthy machine it is rarely seen.

A device unplugged while rawform holds its rate cannot be restored at that
moment. The console says the restore failed and the debt is kept, and the
entry stays in the ledger. What happens when the device comes back depends
on where playback is. If playback moves onto it (it becomes the default
again while rawform follows the system default, or you select it), that
session takes the debt over without touching the rate, and its close
restores the original. Otherwise rawform restores the device once it is
idle: right away if playback is stopped, or paused on a device you selected
yourself; when playback next stops if a track is playing, or is paused
while following the system default. The same applies to a device that
refuses the restore.

On the next launch, a ledger left behind (by a crash, or by a device that
was still unplugged at quit) is read before the first open. For each
device still at the borrowed rate, the original is set back, and the
console says so. A device that has since moved is left alone and its entry
is dropped. A device that is not connected keeps its entry: the file stays,
and the device is restored when it comes back, in that run or a later one,
by the rules above. An entry for a device that never returns stays in the
file and changes nothing; deleting `rate_ledger.yaml` while rawform is
closed drops it. A rate changed by another application while rawform held
it is treated as that application's choice and is not undone.
Linux never writes this file; the PipeWire backend's
rate force lifts with the stream.

## Diagnostics

- Audio MIDI Setup shows the device's current nominal rate, which is the
  ground truth for what the switch did.
- rawform's log console (the `>` prompt on the status line under the
  playlist opens it) narrates every rate decision, switch, confirmation and
  device event, and reports output failures, underruns and decode damage as
  they happen.
- `rawform_audio_cli rates` (built by `make core`) prints what the output
  device advertises, exactly as the rate policy sees it, and with a file
  argument the decision the policy would make for that file; it changes no
  device state.
