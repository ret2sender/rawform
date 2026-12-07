# Changelog

All notable changes to rawform are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and the project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Fixed

- Ogg FLAC files with no length in their header, as ffmpeg writes them, now
  report their duration, so the player shows their length and the seek bar
  works.
- AAC in MP4 and M4A files ends at the length the file states, without the
  encoder's padding, so gapless playback between such tracks no longer has a
  short gap.
- Ogg Opus files report their exact length, which no longer counts the few
  milliseconds the encoder adds at the start.
- AAC files from Apple's encoder now report their real length and end without
  the encoder's padding, so gapless playback between such tracks no longer has
  a short gap.

[Unreleased]: https://github.com/ret2sender/rawform/compare/v1.5.0...HEAD

## [1.5.0] - 2026-12-04

The speaker layout release: multichannel files are declared with the
speakers they name, up to 7.1.4 and 18 channels, whether WAV, CAF, AIFF,
FLAC or decoded by FFmpeg, so each channel reaches its own speaker; on
macOS, output follows the device's speaker configuration. ReplayGain weighs
each channel by its speaker. The player bar's bit-perfect claim now covers
the output device's volume and bit depth on macOS, and rawform's own volume
in the system mixer on Linux. The macOS disk image is built from pinned
sources for macOS 15, at the Qt minor version and the library versions the
Flatpak uses.

### Added

- Layouts with front-of-center and height speakers are declared with their
  real positions: 7.1 (wide), 5.1.2, 7.1.4 and the like, from WAV
  (WAVE_FORMAT_EXTENSIBLE), RF64, CAF, AIFF, FLAC and FFmpeg-decoded files
  that name their speakers.
- Files of 9 to 18 channels that name every speaker (a 12-channel 7.1.4 WAV,
  for example) are declared with their positions instead of as unpositioned
  channels.
- On Linux, the `rawform.perf` log category reports each heap trim (after a
  scan, and after a tool window closes) with the resident set before and
  after it.
- `scripts/macos-loopback-layouts.py`: a developer check of the macOS speaker
  layouts through a virtual 16-channel device (BlackHole 16ch), no speakers
  needed.
- `scripts/build-macos-deps.sh` builds the macOS disk image's libraries from
  the pinned sources, and `make DEPS_PREFIX=<prefix> dmg` builds the image
  against them; the README's Packaging section gives the commands a release
  runs.

### Changed

- The title bar and About window logos are vector graphics, sharp at any
  display scale.
- Moving between two tracks with the same sample rate and channel count but
  different speaker layouts reopens the output instead of joining the tracks
  gaplessly.
- The macOS disk image is built against the official Qt release named in
  `packaging/QT_VERSION.txt` (6.11.3), the same minor version the Flatpak's
  KDE runtime carries, instead of whatever Homebrew offered on the day of the
  build.
- The macOS disk image's other libraries are built from source for macOS 15,
  at the versions in `packaging/LIBRARY_VERSIONS.txt` (the sources the
  Flatpak builds), and a release fails if any file in the image needs a newer
  macOS. FFmpeg among them decodes only and carries no video codec libraries,
  LAME or OpenSSL, so the image is about 8 MB smaller (68.6 MB to 60.7 MB).
- The Flatpak manifest pins each git source to its commit as well as its
  release tag.
- Local builds prefer an installed `~/Qt` tree of the release's Qt minor
  version, compare versions numerically (6.11 now ranks above 6.9), and print
  a note when the Qt they find is a different minor version.
- An explicit `QT_PREFIX` that holds no Qt now stops the build with an error
  instead of silently falling back to another Qt.
- The engine CLI's usage text names `device` as an alias of `rates`, and the
  `--no-gapless` flag of `play` and `interactive`.
- The engine CLI's `Output:` line reports the device's rate and what alters
  the samples on the way to it (resampling from the source rate, a system
  volume or mute, a reduced bit depth), for each track in `play` and
  `interactive`, and again when it changes during a track.
- `docs/macos-audio.md` describes how multichannel output follows the
  device's speaker configuration.

### Fixed

- On Linux, lowering rawform's own volume in the system mixer is reported as
  a volume adjustment instead of bit-perfect.
- On macOS, the player bar no longer reads "(Bit Perfect)" while the output
  device's volume is below full, its balance is off center or it is muted,
  or while the device is set to fewer bits than the track.
- Ogg FLAC files play through libFLAC, the reference FLAC decoder, including
  in builds without FFmpeg, where they did not play at all.
- MP4 and M4A files go straight to FFmpeg, so one holding a steady tone, such
  as a test signal, no longer opens as MP3 and plays noise. A build without
  FFmpeg reports that it cannot open them.
- Multichannel files decoded through FFmpeg are declared to the audio system
  with their real speaker layout. In 4.0, 2.1, quad with side surrounds, and
  AC3 or DTS 5.1, no channel goes to the wrong speaker any more (the center or
  the rear center to the rear speakers, the LFE to the center, the side
  surrounds to the rear).
- Multichannel WAV (WAVE_FORMAT_EXTENSIBLE and RF64), CAF, AIFF and FLAC
  files that name a speaker layout other than the default for their channel
  count are declared with their real layout, so each channel reaches its own
  speaker (a 4.0 file's center and rear center no longer go to the rear pair).
- CAF and AIFF files whose channel layout is stored as a channel bitmap or as
  per-channel descriptions are declared with their real layout.
- CAF and AIFF files that describe their channels with Apple's rear surround,
  side surround or top rear speaker labels are declared with those speakers: a
  7.1 described the way Apple describes it no longer plays its side and rear
  pairs swapped, and a 7.1.4 is declared with its height speakers.
- CAF and AIFF files whose channel layout is named by a layout tag libsndfile
  does not know (Apple's 7.1 layouts, 7.1 with front-of-center speakers, Dolby
  Atmos 5.1.4 and 7.1.4, the WAVE and Ogg 6.1 layouts, and the like) are
  declared with their real layout.
- Files whose channels are stored in a non-standard order (CAF and AIFF
  layouts such as center, left, right, and custom orders read by FFmpeg) are
  reordered losslessly to standard speaker order.
- In builds without FFmpeg, multichannel Ogg Vorbis and Opus files play each
  channel from the right speaker, and Opus files with channel mapping family
  255 (or an ambisonic family) keep their channels in stream order, as FFmpeg
  builds play them.
- A stream decoded by FFmpeg whose speaker layout changes partway through no
  longer plays the new speakers at the old positions: the same speakers in
  another order are moved back into place, and frames naming other speakers
  are skipped and reported as decode damage.
- A file decoded by FFmpeg is declared with the speaker layout it starts with,
  so a short file whose layout changes partway through plays its opening
  instead of only the part after the change.
- macOS: multichannel output follows the device's speaker configuration
  (Audio MIDI Setup, Configure Speakers), so each channel plays on the output
  configured for its speaker; a 4.0 track's rear center no longer plays on the
  LFE output.
- macOS: with Apple's 7.1 or 7.1.4 speaker configuration (Audio MIDI Setup,
  Configure Speakers), a 7.1 track no longer plays its side and rear pairs
  swapped, and a 7.1.4 track's top rear speakers play on their own outputs. A
  track whose only surround pair the configuration does not name plays it on
  the configuration's other surround pair, not on other outputs or none.
- ReplayGain scans weigh each channel of a multichannel file by its speaker,
  as BS.1770 does: the LFE no longer counts, and side, height and
  front-of-center speakers do. A file of more than 8 channels that does not
  name its speakers counts every channel alike, instead of only five of
  them. Rescanning a multichannel file may change its values, as may
  rescanning a file whose channels are now reordered; tags already written
  stay until the file is scanned again.
- macOS: the window styling stops watching the window and the title-bar
  double-click preference once the window closes or the application quits,
  and applies a preference change on the main thread.
- The README's logging note, the keyboard shortcuts page (the Custom
  Playlist Columns window, the row drag gestures) and the third-party notices
  (Qt Network) describe the application as it is.

[1.5.0]: https://github.com/ret2sender/rawform/releases/tag/v1.5.0

## [1.4.0] - 2026-11-17

The audit release: four passes over the 1.3.0 tree (the audio engine, the
interface, performance, and the project's own metadata and documentation),
their findings fixed. Output failures and decode damage are reported instead
of swallowed, the bit-perfect claim covers the whole output path, the window
chrome is keyboard-reachable, large playlists edit in milliseconds, startup
builds less before the first frame, and the README describes the application
that ships. Beyond the audit, files open in rawform from file managers and
launchers, and a second launch hands its files to the running window.

### Added

- Output failures end the listening session instead of leaving the player in
  Playing: a selected device that disappears, a stream that errors, a lost
  PipeWire connection, or a device that silently stops consuming (a 10 s
  watchdog, `RAWFORM_OUTPUT_STALL_MS`, 0 disables) stops playback with an
  error line in the console. When following the system default, a device
  that disappears hands playback to the new default at the listening
  position, as before.
- Decode damage is reported: a damaged FLAC or FFmpeg-decoded track keeps
  playing, and the number of recovered errors (and frames lost, for exact
  sources) is reported when the track ends; a track that ends early is
  reported as truncated; a decoder failure names its reason.
- Underruns are reported as they happen ("underrun: N frames of silence
  inserted") and summed in the CLI's completion line.
- The output claim now covers the whole path: "(Volume Adjusted by
  PipeWire)" / "(Volume Adjusted by System)" when a software volume or mute
  outside rawform is on the samples, "(N-bit source, M-bit output)" when the
  device is fed fewer bits than the source carries; "(Bit Perfect)" means
  none of that applies. The claim follows the system mixer live.
- Multichannel and mono tracks declare their speaker positions to the
  output: on PipeWire a 5.1 track downmixes to a stereo device with its
  center and surrounds, and mono reaches both speakers on both platforms.
- An ID3v2-tagged file is routed by the bytes after the tag, so a tagged AAC
  or FLAC goes to the right decoder.
- Keyboard reach for the window chrome: dialog buttons, the segmented
  selectors, the Properties tabs and the Settings navigation are Tab stops
  with arrow-key movement; Enter runs OK in Settings, Properties and Rename
  Files; Ctrl+Tab / Ctrl+Shift+Tab cycle playlist tabs; the seek bar, the
  volume bar and the mute readout take keyboard focus. Controls carry
  accessibility roles and names (buttons, radio groups, page tabs, sliders).
- File > Quit (Ctrl+Q) on Linux and Windows.
- Open audio files in rawform from a file manager or a launcher (Open With,
  a drop on the launcher icon), and from Finder and the Dock on macOS.
- A second launch hands its files to the running window instead of starting
  another player.
- Settings > Spectrum view > Refresh rate: 60 Hz (the default) or 30 Hz,
  which halves the frames the window draws while a track plays; the bars
  settle at the same speed at both. Stored as `refresh_hz` in
  `spectrum.yaml`.
- Ten unit tests: nine UI (the Properties apply sequencer, the playlist
  model's bulk edits, the worker-result release helper, the position-tick
  gate, read-only file opens, the preset store, the single-instance guard,
  the spectrum bars' render-thread handoff, the rate ledger file) and one
  engine (the CoreAudio rate ledger), bringing the tree to twenty-four test
  binaries: ten engine, fourteen UI.
- `docs/macos-audio.md`: what the CoreAudio backend does to the device's
  sample rate, when it is restored, and what the crash ledger is for. The
  README now links it, `docs/linux-audio.md` and `docs/KEYBOARD_SHORTCUTS.md`.

### Changed

- Turning the bit-perfect rate policy off now gives the device its own rate
  back at the next track; the Settings text describes this on both
  platforms.
- Changing the output device while playing resumes at the listening
  position without playing the start of the track first; a paused player
  stays paused.
- Seeking during the last moments of a track in a gapless sequence now
  announces the track that actually plays.
- Startup does less work before the first frame: the QML front end is
  loaded through a plain engine without the file-selector probing of every
  resource path (about 130 million fewer instructions, a fifth of the
  instructions to the first frame), and the Settings, Find and About
  windows, the Custom Columns manager, the file dialogs, the playlist's
  context menus and the frosted popup backdrops are created the first time
  they are opened (about a sixth fewer instructions spent creating the user
  interface at launch, measured).
- On Linux, connecting to the PipeWire daemon no longer waits on it before
  the window appears (about 40 ms, measured, and up to 4 s when the daemon
  is slow to answer); the first play waits instead, where it already did.
- Deleting many scattered rows from a large playlist, or dragging a large
  block, completes in milliseconds instead of seconds (a many-run removal is
  applied in one pass; a block move is one rotation).
- Clicking or arrowing through a playlist no longer rewrites its live
  playlist file after every pause; the focus row is saved with the next
  edit, when you switch tabs, and at quit.
- Checking a large playlist against disk (at load, and Reload info from
  file(s)) applies its results in short batches, so the window keeps
  rendering during the pass.
- The Find dialog builds its search index on a worker thread; typing the
  first letter over a large playlist no longer stalls the window.
- Scanning reads each FLAC once instead of three times, and reads a few
  tens of kilobytes of an MP3 to find its first frame instead of half a
  megabyte (about nine times fewer bytes over an MP3 library, measured).
- Album covers that are JPEGs with dimensions divisible by four decode
  straight to the size the art pane needs, without a resampling pass.
- The spectrum display pauses while the window is minimized, hidden or
  fully covered, and resumes when it is shown again; it no longer analyzes
  audio for a window nobody can see.
- The spectrum bars are drawn as one item instead of twenty, with uniform
  widths and an antialiased top edge; the spectrum's FFT runs as a
  real-input transform (half the arithmetic per tick).
- An open menu no longer re-renders and re-blurs what is behind it on every
  frame while a track plays; the frosted backdrop is a still of the moment
  the menu opened.
- The playlist draws its playing marker and current-row outline once per
  row instead of in every cell.
- The playlist's Modified and Created columns show ISO dates
  (yyyy-MM-dd HH:mm:ss), the same form as the Properties Details tab.
- Lengths over an hour read h:mm:ss in the playlist and in Properties.
- The app no longer links Qt Widgets.
- The build requires CMake 3.28 instead of 4.2; CI uses the distribution's
  CMake instead of a PyPI download.
- The macOS bundle declares its minimum system version (macOS 15), the
  Music category, a copyright string, and folder-access prompts that say
  what rawform wants with the folder; the release image is built on a
  pinned macOS 15 runner so the bundled libraries honor that floor.
- The desktop entry takes file arguments (`Exec=rawform %F`), declares the
  audio types rawform plays, and gains launcher keywords and startup
  notification.
- Flatpak: the sandbox can read the per-user GVFS tree (`xdg-run/gvfs`), so
  a file dropped from an `smb://` or `sftp://` location in GNOME or KDE
  opens; both release builds now require FFmpeg at configure time instead
  of probing for it, so a detection miss fails the build rather than
  shipping a native-only release.
- The release workflow runs only when started by hand, with the tag as its
  input, and checks that tag against `ui/VERSION.txt` before building (a
  `-rc` suffix is allowed for dry runs); pushing a tag starts nothing.
- README: Usage now covers Add files / Add folder, Reload info and missing
  tracks, the Properties tabs and tools as they are, Rename Files, the
  spectrum options, the log console, every Settings page (Playback,
  ReplayGain, Spectrum view, Tagging / MP3 and what its defaults write),
  the Flatpak-shipped `rawform_audio_cli`, the `rawform.perf` logging
  category and the environment knobs; Supported formats lists `spx` and
  places Ogg Vorbis and Opus with the FFmpeg decoders, where the shipped
  builds decode them. `REUSE.toml` records the license of every asset
  without a header of its own.
- `docs/KEYBOARD_SHORTCUTS.md` lists the new keyboard keys and the Find
  dialog's keys; `docs/linux-audio.md` covers the whole output claim and the
  Flatpak form of the CLI; `THIRD-PARTY-NOTICES.md` quotes the FFmpeg
  build's `--disable-ffnvcodec` flag. The screenshot in the README and the
  metainfo shows the current window.
- `LICENSES/` carries the GPL-2.0-or-later, GPL-3.0-or-later,
  LGPL-3.0-or-later and OFL-1.1 texts the license metadata cites, which a
  fresh clone lacked.
- `make check-deps` warns on Linux when `libpipewire-0.3` is missing; the
  build still succeeds, with no audio output.

### Fixed

- The macOS build no longer crashes at startup when run without the Cocoa
  platform plugin, for example with `QT_QPA_PLATFORM=offscreen`.
- A preset that could not be saved in the Rename Files or Find dialog no
  longer reports success when Save is clicked again; the preset is not listed
  until its file is written.
- Scanning a library, reading properties and loading embedded art no longer
  open audio files for writing. Each read made a write-open that sync clients
  and media servers could take for a change, and two opens per file on a
  read-only mount.
- The rate decision after a declined in-place device reconfigure was made
  against the device's pre-restore rate and could open without the needed
  switch.
- Several formal data races and shutdown-order hazards found under
  ThreadSanitizer (engine shutdown destroying the command queue before the
  sink; the visualization tap; the PipeWire io position pointer; the
  engine-to-GUI callback handoff; the ring swap against the device thread's
  last pull).
- CoreAudio: a rate switch that lands on a rate other than its target is
  now recorded as a debt and restored at close; the device listeners are
  installed before the open's own switch so it is never mistaken for an
  external change.
- CoreAudio: a playlist mixing sample rates no longer leaves the output
  device at one of the tracks' rates after playback stops or rawform quits.
  A late notification of rawform's own rate switch could be taken for
  another program's change, and the device's original rate was forgotten.
- CoreAudio: quitting while a track plays no longer leaves
  `rate_ledger.yaml` behind after the device rate was restored, so the next
  launch no longer acts on a stale ledger. The ledger now keeps one entry per
  device.
- CoreAudio: a device unplugged while rawform held its sample rate gets its
  original rate back when it returns, instead of keeping the borrowed one.
  The failed restore is now reported as failed (it read "restored device
  rate to 0 Hz") and its debt is kept until the device is back, across
  quits and launches when the device stays away that long.
- CoreAudio: a track is no longer shown as resampled right after a rate
  switch while the device runs at the track's rate. The audio unit could
  still report the device's previous rate at that moment; rawform now waits
  for it to follow the switch before it measures and starts playback.
- CoreAudio: plugging a device back in while rawform follows the system
  default no longer restores its sample rate only to switch it again a
  moment later. Playback moves onto the device at the rate it already has,
  and its original rate comes back when the session ends.
- The macOS "Audio MIDI Setup" wording no longer appears on Linux.
- The main window opens centered on the primary screen and never larger
  than its available area; a saved position is kept as is, and resizing no
  longer moves the window on X11, Windows and macOS.
- A preset, custom-column or column-layout write that fails is reported
  (status line or console) instead of a silent "saved"; an unreadable
  playlist file titles its tab "Unreadable playlist" with a warning in the
  console.
- Editing a track in Properties after Stop no longer logs "Stopped
  playback" for a track that was not playing.
- Touchpad scrolling over the volume bar moves it a few steps instead of to
  an end; a horizontal scroll leaves it alone.
- The Custom Columns Align picker uses the app's own combo box (it painted
  light under a light system theme).
- Speex (.spx) files can be added through Add files and the drop targets.
- The playlist row menu's "Rename to" entry ends in an ellipsis, like every
  other entry that opens a dialog.
- Restoring a session whose active playlist file had vanished no longer
  activates the wrong tab.
- After a Playback Queue entry started and left the queue, the current-row
  outline could sit on the wrong row (or on no row) until the next click.
- Two copies sharing one configuration directory no longer overwrite each
  other's live playlists.
- The metainfo dated the 1.0.0 release 2026-09-02; the tag is dated
  2026-09-12, as this file already said.
- The 1.0.0 entry below described Properties tools, a pane and a shortcut
  that never existed; it now describes the release it documents.

### Removed

- The dead rate-gate fields (`needsDeviceReconfigure`, `keepSink`) and the
  `rates` command's `reconfigure:` line.

[1.4.0]: https://github.com/ret2sender/rawform/releases/tag/v1.4.0

## [1.3.0] - 2026-10-05

The playback queue: a cross-playlist "play these next" list, shown as a tab
of its own.

### Added

- Playback Queue. Right-click tracks in any playlist for Add to Playback
  Queue (Q), which appends them, or Play Next (Shift+Q), which puts them at
  the front; both entries are in the Playback menu too. Queued tracks play
  before the playing playlist's next row, each leaving the queue the moment
  it starts, and when the queue runs dry playback continues after the last
  queued track in the playlist it was queued from (the foobar2000 rule), so
  a queue can hop between playlists and land playback where its last entry
  came from. Next plays the queue head first; Previous and Stop leave the
  queue alone; double-clicking (or Enter on) a track in a normal playlist
  clears it. A queued entry whose source row or tab is gone still plays,
  recovering its continuation by file path where it can.
- Playback > Show Playback Queue (Ctrl+Shift+Q) opens the queue as a tab,
  used like any playlist: drag to reorder, Delete (or Remove from Playback
  Queue) to drop entries, double-click an entry to play it now and skip the
  ones above it, Find, Properties, and the rest. The tab is marked by a teal
  underline, full width whether or not it is the active tab (dimmer when
  not), with the entry count after its title. Closing the tab hides it with
  its contents intact; its position in the strip is remembered across
  launches, its contents are not.
- View > Save Column Layout, with the queue tab active, becomes Save
  Playback Queue Column Layout and writes the queue's own preset
  (`queue_columns.rwftp`), which seeds the tab at launch; the new-tab
  default is untouched.
- Playback > Clear Playback Queue.
- Shortcut hints in the playlist's right-click menu: Add to Playback Queue
  (Q), Play Next (Shift+Q), Remove from Playback Queue (Del) and Properties
  (Alt+Enter) show their keys like the menu bar's entries do.
- A unit test for the queue's origin bookkeeping (`rawform_queue_test`),
  bringing the tree to fourteen test binaries: nine engine, five UI.

### Changed

- Closing the playing tab no longer ends playback after the current track
  when the Playback Queue still holds entries; the queue plays through.
- The UI tests are selected by a ctest label (`ctest -L ui`) instead of a
  name list, in CI and in the README recipe, so a new test is run the
  moment it is registered.

### Fixed

- CI ran three of the UI tests, not all of them: the workflow named the
  tests it ran, and `playlist_search_filter` (added in 1.2.0) was never
  added to the list. The label selection above closes that gap for good.

[1.3.0]: https://github.com/ret2sender/rawform/releases/tag/v1.3.0

## [1.2.1] - 2026-10-03

One change: the memory a tool window used is returned to the system when it
closes.

### Changed

- Trim the heap after a tool window closes (HeapTrim singleton, glibc only).

[1.2.1]: https://github.com/ret2sender/rawform/releases/tag/v1.2.1

## [1.2.0] - 2026-10-02

A search release: Edit > Find filters the active playlist in place as you
type, with saved Filter presets, and the reveal shortcuts move to make room
for it. Four fixes found on the way ride along, among them a crash on exit.

### Added

- Edit > Find (Ctrl+F): a live search over the active playlist. The String
  box is what to find (whitespace-separated terms, all required, matched as
  case- and accent-insensitive substrings); the Filter box is where to look
  (':'-separated column titles, custom column names, field ids or %token%
  patterns; empty searches the visible columns), with invalid entries
  underlined; Filter expressions save as named presets. The playlist hides
  every row that does not match while the dialog is open (closing it brings
  the rows back), and Enter / Shift+Enter step the current row through the
  hits. Row reorder by drag is unavailable while a search is in force; a
  drop appends.

### Changed

- The playlist reveal shortcuts moved to make room for Find: Ctrl+T reveals
  the playing track (was Ctrl+F) and Ctrl+Shift+T centers the selection
  (was Ctrl+Shift+F).
- The editable preset combo box (Rename Files) opens its dropdown from the
  arrow again; the text editor had been laid over the indicator and swallowed
  the click.
- The metadata pane aggregates once per selection gesture instead of twice.
  A click (and the select-on-finish after a scan) is a selection change and a
  current-row change, and each ran a full pass over the selected tracks; the
  two are now coalesced into one. About 50 ms saved per click on a 15k-row
  playlist.
- A closed Find dialog no longer rebuilds its search index as tracks are
  added to the playlist; the work is deferred until the dialog is shown.
- The tool dialogs' footer buttons and the themed text-edit context menu are
  shared components (ToolDialogButton, ThemedEditMenu) instead of per-window
  copies.

### Fixed

- Quitting after any menu had been opened could crash on the way out, on both
  platforms. The frosted popup backdrop kept one window reference too many on
  the main window's content (a one-sided count in Qt's ShaderEffectSource when
  the source is assigned before the effect has a window), so the content was
  torn down after the window's event delivery had already gone. The backdrop
  now attaches its source only once it is in a window itself.
- Properties: the OK label went invisible while an Apply was in flight (the
  disabled button kept the on-accent text color over the gray face).
- A playlist saved with Save As while Find was filtering recorded its focus
  row and scroll position as visible-row numbers; reopening it landed on the
  wrong tracks. Both are recorded as tracks now, as the live playlist files
  already did for the focus row.
- Switching away from a tab while Find was filtering it parked the scroll
  position as a visible-row number, so switching back under a different
  filter (or none) landed elsewhere; the parked position is now the track,
  and restoring under a filter lands on the first visible track at or after
  it.

[1.2.0]: https://github.com/ret2sender/rawform/releases/tag/v1.2.0

## [1.1.0] - 2026-09-26

A keyboard and polish release: transport and playlist commands get menu
entries and shortcuts, seeking works from the keyboard, the tool windows
behave more consistently, and two long-session memory problems on Linux are
fixed.

### Added

- Playback menu with Play / Pause (Space), Stop (Ctrl+`), Previous (Ctrl+<)
  and Next (Ctrl+>), wired to the same controller calls as the player bar
  buttons so the menu, its shortcuts, and the buttons cannot diverge.
- Shortcuts for the playlist file commands: New Playlist (Ctrl+N), Open
  playlist (Ctrl+O), Save playlist (Ctrl+S), and a new Close playlist entry
  (Ctrl+W); Settings opens with Ctrl+P. Every shortcut is declared on its
  menu item and drawn as a right-aligned hint in the platform's native
  spelling (Cmd on macOS).
- Keyboard seeking: Left / Right in the playlist step playback by 5 seconds,
  while playing or paused. A held key accumulates into one throttled seek
  per window instead of flushing the engine on every auto-repeat, and the
  step measures from the seek in flight rather than from the stale reported
  position. A no-op while stopped or on an unseekable source.
- A step badge above the seek bar's fill tip shows what each keyboard seek
  actually did ("+5", "-5", or "+3" against the end of the track), compounds
  across a run of presses ("+15"), and fades away after the last one.
- Page Up / Page Down and Home / End in the playlist, joining Up / Down as
  cursor keys; Shift on any of them grows the selection from the anchor row.
- Double-click on the title bar maximizes or restores the window. On macOS
  this follows the system's "Double-click a window's title bar to" setting
  (zoom, minimize, or none) and picks up a change in System Settings without
  a restart.
- The Settings and Custom Playlist Columns windows are resizable, with edge
  grips like the other tool windows; their sizes persist in `window.yaml`.

### Changed

- Playlist reveal shortcuts: Ctrl+F now reveals the playing track, switching
  to its tab when needed (was Ctrl+P), and Ctrl+Shift+F centers the selected
  tracks (was Ctrl+F). Ctrl+P is now Settings.
- Properties window: every transient message (Tools menu and context menu
  hover hints, the busy label during a write or reload pass, status and
  failure messages) lands in one log bar between the tab strip and the panes
  instead of being spread across the panes. The bar sits above the panes so
  no popup ever covers it.
- Settings window: larger default and minimum size (720 x 480), and the
  panes rebuilt on shared row, switch, and combo box components. Combo box
  dropdowns now carry the same frosted backdrop as the menus.
- The close "x" of the frameless tool dialogs (Settings, About, Properties,
  Custom Columns, Rename Files, Edit Value) is one shared component with a
  single look and hover treatment.
- Documentation and comment conformance pass over the audio engine and the
  UI sources; no behavior change.
- README: the TagLib section notes that Fedora 44 and later ship a
  qualifying 2.x `taglib-devel`, keeping the pinned source build for older
  releases; LICENSE is linked from README and THIRD-PARTY-NOTICES; project
  logo added.

### Fixed

- Playlist vertical scrollbar kept its old extent after removing many tracks
  (thousands of rows deleted, scrollbar still sized for the original count
  until a page-sized scroll). The view now re-anchors its viewport once,
  synchronously, at the end of a bulk removal.
- Album art memory growth on Linux while browsing across albums. Covers
  decode straight to the display bound instead of at full size (a 3000x3000
  embedded JPEG is 36 MB as ARGB32), the art frame holds exactly one decoded
  cover (pixmap cache off), and glibc's mmap threshold is pinned so
  image-sized transients return to the OS. macOS was not affected.
- A large library load left its peak resident on Linux: the heap is trimmed
  after each scan so the memory the scan used goes back to the system.
- Build: qmlcachegen's generated sources no longer inherit `-Werror`. Their
  content varies with the Qt version that produced them, and a CI image on a
  different Qt than the workstation failed on code nobody in the tree wrote.
- Malformed copyright header in `AppInfo.cpp` / `AppInfo.h`.

[1.1.0]: https://github.com/ret2sender/rawform/releases/tag/v1.1.0

## [1.0.0] - 2026-09-12

Initial public release. rawform is a foobar2000-inspired desktop audio player
for Linux and macOS: a Qt 6 / QML interface on top of a Qt-free C++20 audio
engine, with native reference decoders first, FFmpeg as the long-tail
fallback, and bit-perfect device-rate switching on by default. This entry
summarizes what was built on the way to 1.0.0; the repository history begins
at this release.

### Audio engine

- Standalone, Qt-free engine (`rawform_audio`) built around a lock-free SPSC
  ring buffer between the decode and render threads.
- Content-sniffed decoder cascade: libFLAC, libmpg123, and the libsndfile
  family as native reference decoders, with FFmpeg catching the long tail
  (AAC, ALAC, WMA, AC3, DTS, ...). Native decoders are always tried first;
  the file's leading bytes pick the cascade and the extension only biases
  the order.
- Gapless playback, frame-accurate seeking (bit-exact on PCM and FLAC; the
  lossy decoders resume at the frame, not the sample), and a `playNow`
  primitive that makes playback follow the playlist.
- Bit-perfect rate management: the output device follows each track's native
  sample rate when the hardware supports it, with a nearest-best fallback,
  and the published status always reports what the device is actually doing.
- Live bitrate metering, a log-banded FFT spectrum analyzer tappable at the
  output or the source, and ReplayGain scanning (BS.1770 loudness via
  libebur128).

### Output backends

- CoreAudio / AudioUnit on macOS, with a single-transition device
  reconfigure and a crash-recovery rate ledger that restores the device rate
  on the next launch if a session died holding a rate change.
- PipeWire on Linux: the stream is a real graph node, with output device
  enumeration and selection (persisted), in-place reconfiguration on device
  changes, and last-mile verification of the driver's realized format so the
  bit-perfect indicator never overstates.

### Playlists

- Tabbed multi-playlist interface. Every tab is continuously persisted and
  the whole session (tabs, order, active tab, per-tab scroll position)
  restores on relaunch.
- `.rwfpl`, a chunked binary playlist format, with corruption-hardened
  bounded readers; playlists can also be exported to and imported from
  M3U / M3U8.
- Drag and drop of files, folders (walked recursively), `.m3u` / `.m3u8`
  playlists, and `.rwfpl` files; dropping on the tab bar opens new tabs.
- Column system with per-playlist layout persistence, a saveable default
  layout, and custom columns defined by a `%token%` pattern syntax.
- Direct manipulation throughout: drag-to-reorder, rubber-band selection,
  range and additive selection, keyboard navigation with reveal shortcuts
  for the playing and selected tracks.

### Metadata and Properties

- Multi-instance, non-modal Properties windows (Metadata, Details, and
  ReplayGain tabs) with tag editing written back through TagLib and
  cross-window write serialization so concurrent edits cannot interleave.
- Metadata transforms (capitalize, clean up, crop, automatic track
  numbering), clipboard support, and a Tools menu with Add new field, Auto
  track number, Remove tags, the ReplayGain scans, and Reload info.
- ReplayGain scanning stages track and album gains for review before
  anything is written, with multi-album selections bucketed automatically;
  playback applies the gains with clip prevention.
- Rename To: file renaming driven by the same `%token%` pattern system, with
  saveable pattern presets.

### Interface

- Player bar with interactive seek scrubbing, custom SVG transport icons,
  master volume, and an honest status line: codec, bitrate, sample rate, and
  whether output is currently bit perfect or resampled.
- Platform-adaptive window chrome (macOS traffic lights; a Breeze/KWin
  profile on Linux), window geometry persistence including saved sizes for
  the tool windows, and adaptive context menus.
- Keyboard-friendly by design: two-stage Escape, Alt+Enter for Properties,
  the Ctrl+F / Ctrl+P playlist reveal shortcuts (reassigned in 1.1.0 and
  1.2.0), and Enter to play the current row, centering it when it is off
  screen, among others.

### Platform and packaging

- Flatpak manifest on the KDE 6.11 runtime as the Linux release channel,
  with direct PipeWire socket access preserving bit-perfect playback inside
  the sandbox; a desktop-integration script covers plain dev builds.
- macOS app bundle and versioned `.dmg` via `macdeployqt`-based tooling.
- AppStream metainfo and `.desktop` entry; XDG-correct config storage with
  atomic writes.

### Quality

- A unit-test suite across the engine and the UI (ring buffer, decoders,
  engine conformance, rate management, ReplayGain, spectrum, pattern
  evaluation, rename sanitization, playlist file round-trip and
  corruption), on a dependency-free test harness. Later releases add to it;
  the count at any release is the sum of its engine and UI test targets.
- TSan and ASan+UBSan clean on Linux, with the suppression rationale
  documented in the tree.
- GPL-3.0-or-later, with SPDX headers on every file and full third-party
  notices for everything bundled or linked.

[1.0.0]: https://github.com/ret2sender/rawform/releases/tag/v1.0.0
