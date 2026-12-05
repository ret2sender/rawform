<img src="ui/Sources/images/rawform_logo.svg" alt="rawform" width="250">

[![CI](https://github.com/ret2sender/rawform/actions/workflows/ci.yml/badge.svg)](https://github.com/ret2sender/rawform/actions/workflows/ci.yml)

A foobar2000-inspired desktop audio player for Linux and macOS, built with
Qt 6 / QML on top of a Qt-free C++20 audio engine. Native reference decoders
first, FFmpeg as the long-tail fallback, and bit-perfect device-rate
switching by default.

![rawform main window](docs/images/rawform_interface_screenshot.png)

## Project layout

- **`audio/`**: the audio engine (`rawform_audio`), a command-line front-end
  (`rawform_audio_cli`), and unit tests. Qt-free; depends on libsndfile,
  libFLAC, libmpg123, libebur128, and optionally FFmpeg. Builds standalone.
- **`ui/`**: the Qt 6 / QML desktop application (`rawform`), which links the
  engine and adds TagLib and yaml-cpp.

There is no top-level `CMakeLists.txt`: these are two independent CMake
projects, and `ui/` pulls the engine in with `add_subdirectory(../audio)`.
Building the application therefore builds the engine as well; the engine's
CLI and tests are built only in a standalone engine build (`make core`).

## Usage

The interface is English only. The main window needs at least 960 x 600
logical pixels; on a smaller screen it is clamped to the available area
but does not shrink below that.

Tracks are added to playlists by drag and drop from Finder or your file
manager, or with File > Add files (which appends the chosen files to the
active playlist) and File > Add folder (which opens the folder in a new tab
named after it). Dropping onto the active playlist inserts at the drop
position (at the end while a Find filter is active, or when the drop lands
below the last row); dropping onto the tab bar opens a new tab. What lands
depends on what you drop:

- **Audio files** are inserted in order.
- **Folders** are walked recursively, picking up every supported audio file
  in every subfolder.
- **`.m3u` / `.m3u8` playlists** are expanded into their entries.
- **`.rwfpl` files** (rawform's own playlist format) each open in their own
  new tab.

Files can also be opened from outside the window: with Open With in Finder
or your file manager, by dropping them on rawform's Dock or launcher icon,
or by naming files or folders on the command line. They are appended to the
active playlist, or to a new tab when the Playback Queue is showing;
`.rwfpl` files open in their own tabs. One rawform runs per configuration
directory: a second launch hands its files to the running window and exits.
On Wayland the window flashes in the task bar instead of coming forward.

Playlists live in tabs. Each tab is continuously persisted, so quitting and
relaunching restores every tab, in order, with the active tab selected; the
focus row is written with the next edit, when you switch tabs, and at quit.
Playlists can also be saved with File > Save playlist and opened with File >
Open playlist. The Save dialog defaults to M3U, which other players read but
which drops the column layout and the positions; the `.rwfpl` choice keeps
them.

Right-clicking a playlist's column header manages columns, including custom
columns defined with a `%pattern%` syntax in the Custom
Playlist Columns window. Column layout is persisted per playlist.

The **Playback Queue** is a cross-playlist "play these next" list. Right-click
tracks in any playlist and choose Add to Playback Queue (`Q`) to append them,
or Play Next (`Shift+Q`) to put them at the front; queued tracks play before
the playing playlist's next row, each leaving the queue as it starts, and
when the queue runs dry playback carries on after the last queued track in
the playlist it came from. Playback > Show Playback Queue (`Ctrl+Shift+Q`)
opens the queue as a tab with a teal underline, used like any playlist:
reorder by drag, remove with Delete, double-click an entry to jump the line.
Double-clicking a track in a normal playlist clears the queue. The queue's
column layout has its own preset (View > Save Playback Queue Column Layout
while the queue tab is active); its contents last for the session.

**Find** (Edit > Find, `Ctrl+F`) searches the active playlist as you type and
hides every row that does not match. The String box takes whitespace-separated
terms, all of which must occur, matched as case- and accent-insensitive
substrings. The Filter box says where to look: `:`-separated column titles,
custom column names, field ids, or `%pattern%` expressions in the custom
column syntax (`Artist:Album:%composer%`); left empty, the visible columns are
searched. Invalid entries are underlined. Filter expressions can be saved as
named presets. Enter and Shift+Enter step through the matches; closing the
dialog shows every row again.

Selecting tracks and opening **Properties** (right-click > Properties, or
`Alt+Enter`) shows a non-modal window with three tabs: Metadata (the editable
tag fields), Details (file name, folder, path, size, dates, duration, sample
rate, channels and the other read-only facts) and ReplayGain. Several can be
open at once, and tag edits are written back through TagLib on Apply or OK.
The Tools menu offers Add new field, Auto track number, Remove tags, the
ReplayGain scans, and Reload info.

Tracks are read from disk once and kept in the playlist, so a file edited in
another application or deleted between sessions is stale until it is
checked. A playlist is checked against disk when it loads, and the rows of
the current selection are checked as you move through them; Edit > Reload
info from file(s) (also in the row menu) forces a re-read of the selection,
or of the whole playlist when nothing is selected. A file that is gone is
grayed in place and keeps its row; Edit > Remove missing tracks (also in the
row menu) drops every grayed row of the active playlist.

**ReplayGain scanning** measures BS.1770 loudness with libebur128 and stages
track and album gains into the Properties window before anything is written.
Multi-album selections are bucketed into albums automatically.

**Rename Files** (File Operations > Rename to... in the row menu) renames the
selected files from a `%pattern%` expression in the custom column syntax,
with a preview per file and saveable pattern presets.

The **spectrum view** renders a log-banded FFT of either the output or the
source signal at 60 Hz or 30 Hz (Settings > Spectrum view); it pauses while
the window is minimized, hidden or fully covered and resumes when the window
is shown again, while the track keeps playing. The **player bar** shows the
codec, bitrate, sample rate, and whether output is currently bit perfect or
what alters it.

The status line under the playlist carries the latest event; its `>` prompt
opens the **log console**, which narrates the session: every rate decision,
switch and confirmation, device events, output failures, decode damage and
underruns, and what every write and reload did.

**Settings** (Edit > Settings, `Ctrl+P`) has three pages, two of them with
a sub-section. Playback holds the output device picker (Follow system
default, or a pinned device remembered across launches) and the bit-perfect
switch; its ReplayGain sub-section holds the mode (Off, Track, Album), the
two pre-amps, clip prevention and whether scans skip files that already
carry values. Spectrum view holds the analyzer source (Output or Source) and
the refresh rate. Tagging / MP3 decides what a tag save
writes to an MP3: the ID3v2 version (2.3 by default; 2.4 unlocks UTF-8 text
frames), whether an ID3v1 tag is written, preserved or stripped (written by
default), whether an APEv2 tag is preserved or stripped (preserved by
default), and the ID3v2 text encoding (Latin-1, UTF-16 or UTF-8; UTF-16 by
default). Every row can be reset to its default from its right-click menu;
changes land on Apply or OK.

**Bit-perfect playback** is on by default: the output device is switched to
each track's native sample rate when the device supports it, with a
nearest-best fallback otherwise, and the device's own rate is restored when
playback stops or rawform quits. It can be turned off in Settings > Playback,
in which case the device keeps its own rate and every track is resampled to
it; either way the change applies at the next track. The player bar's claim
covers the whole path: "(Bit Perfect)" means the device clocks the source
rate, no software volume or mute outside rawform touches the samples (on
PipeWire: the stream's and the sink node's soft volumes), the device is fed
at least the source's bit depth, and rawform's own gain is at unity;
otherwise it names what applies ("(Resampled to N Hz)", "(Volume Adjusted
by PipeWire)" / "(Volume Adjusted by System)", "(N-bit source, M-bit
output)"). A 32-bit integer source loses its low byte in the float32
pipeline and is reported as "(32-bit source, 24-bit output)". On macOS the
device's volume counts whenever it is below full, its balance is off center,
or it is muted, even on a device that turns down its analog output instead
of the samples (CoreAudio does not say which), so the claim is conservative
there; the device's depth is its physical stream format, set in Audio MIDI
Setup. The backends differ in what a rate switch does
to the rest of the system; [`docs/linux-audio.md`](docs/linux-audio.md) and
[`docs/macos-audio.md`](docs/macos-audio.md) explain each.

Every shortcut, by window, is listed in
[`docs/KEYBOARD_SHORTCUTS.md`](docs/KEYBOARD_SHORTCUTS.md).

## Files rawform writes

Everything lives under the user config directory: `$XDG_CONFIG_HOME/rawform`,
or `~/.config/rawform` when `XDG_CONFIG_HOME` is unset (on macOS too). Inside
the Flatpak sandbox the same paths resolve to
`~/.var/app/com.rawform.app/config/rawform` automatically.

| File | Contents |
|------|----------|
| `settings.yaml` | Tagging preferences (the MP3/ID3 write settings) |
| `playback.yaml` | Master volume and mute, ReplayGain settings, output rate policy, output device selection |
| `spectrum.yaml` | Spectrum-view preferences (analyzer source and refresh rate) |
| `window.yaml` | Main window geometry, plus saved sizes for the tool windows (Properties, Rename Files, Settings, Custom Playlist Columns, Find) |
| `playlist_custom_columns.yaml` | Custom column definitions |
| `rename_patterns.yaml` | Saved Rename Files pattern presets |
| `search_filters.yaml` | Saved Find filter presets |
| `columns.rwftp` | Default playlist column layout |
| `queue_columns.rwftp` | Playback Queue tab column layout |
| `live_playlist/*.rwfpl` | One live copy per open playlist tab |
| `live_playlist/.session` | Tab order, active tab, and the Playback Queue tab's position when shown |
| `rate_ledger.yaml` | CoreAudio rate-debt ledger, one entry per device. Exists only on macOS while a device sits at a rate rawform switched it to, including a device unplugged before its rate could be restored; a crash, or a quit with that device still away, leaves it behind and the next launch restores the device rates from it, keeping the entry of a device that is still away until it returns. Never appears on Linux. |
| `instance.lock` | Locked while rawform runs, so a second launch hands its files to the running window. The file stays when rawform exits; the lock on it is what counts, and the system drops it when rawform ends, a crash included. |

The hand-off socket lives outside the config directory: in
`$XDG_RUNTIME_DIR/rawform/` (`$XDG_RUNTIME_DIR/app/com.rawform.app/` inside
the Flatpak), or in the per-user temporary directory on macOS when
`XDG_RUNTIME_DIR` is unset.

`.rwfpl` and `.rwftp` are binary formats (Qt `QDataStream`); the YAML files
are plain text. All writes are atomic (`QSaveFile`), except the lock.
Deleting the directory resets the application to first-run state.

## Supported formats

Decoding is engine-side and content-sniffed: the file's leading bytes pick
the decoder cascade, the extension only biases the order, and the first
decoder that opens wins.

- **Native reference decoders**: FLAC and Ogg FLAC (libFLAC), MP3
  (libmpg123), and the libsndfile PCM family (WAV, AIFF, AU, CAF, and the
  other containers libsndfile handles).
- **FFmpeg fallback** (optional, on by default when FFmpeg is found): Ogg
  Vorbis, Opus, AAC, ALAC/M4A, WMA, AC3, DTS, and the rest of the long tail.
  Files whose leading bytes mark a format only FFmpeg decodes (MP4 and M4A,
  AC3, DTS, raw AAC, WMA) go straight to FFmpeg, and a build without FFmpeg
  cannot open them; everything else tries the native decoders first, and
  FFmpeg catches what they decline. Vorbis and Opus are declined by the
  libsndfile decoder on purpose when FFmpeg is in the build, because FFmpeg
  reports their live bitrate and libsndfile cannot; a build without FFmpeg
  plays them through libsndfile with a zero bitrate reading.

The playlist import filter (which extensions drag and drop, Add files and
Add folder accept) is one list in `ui/Sources/media/TrackScanner.cpp`
(`TrackScanner::audioSuffixes()`): flac, mp3, wav, ogg, oga, opus, spx, m4a,
mp4, aac, wv, ape, wma, aiff, aif, mpc, tta, ac3, dts. The Add files dialog
filter is generated from the same list. A build without FFmpeg imports all
of these but can only play what the native decoders cover.

Internally everything is interleaved float32. Metadata and embedded cover
art are read with TagLib, with an FFmpeg-based probe as the metadata
fallback for formats TagLib cannot parse (ac3, dts).

## Prerequisites

- CMake 3.28 or newer
- A C++20 compiler
- Qt 6 (Core, Gui, Network, Quick, QuickControls2, Svg, Concurrent)

Windows is not supported: the tree carries the Windows window chrome and
builds there, but the engine has no Windows output backend, so a Windows
build runs with no audio and there is no Windows release.

### macOS

Qt comes from the [Qt online installer](https://www.qt.io/download-qt-installer)
or Homebrew (`brew install qt`). Releases ship the Qt version in
`packaging/QT_VERSION.txt`; the online installer offers that exact version,
while Homebrew offers only its current one. The remaining dependencies come
from Homebrew:

```sh
brew install pkg-config libsndfile flac mpg123 libebur128 taglib yaml-cpp
brew install ffmpeg   # optional: enables the long-tail fallback decoder
```

TagLib must be 2.x (Homebrew's is). Releases bundle these libraries built
from pinned sources instead; the macOS part of [Packaging](#packaging) shows
how to build with them.

### Linux

Qt comes from the [Qt online installer](https://www.qt.io/download-qt-installer)
(the Makefile auto-discovers `~/Qt/6.x.x/gcc_64`); distro Qt packages work
too, but keeping a single Qt on the machine avoids CMake finding a different
one than you expect. The remaining dependencies come from your distro's dev
packages. On Fedora:

```sh
sudo dnf install cmake gcc-c++ pkgconf libsndfile-devel flac-devel \
    mpg123-devel libebur128-devel yaml-cpp-devel pipewire-devel zlib-devel
```

TagLib must be 2.x, found through its CMake package config
(`find_package(TagLib 2.0 CONFIG)`). Fedora 44 and later ship a 2.x
`taglib-devel` that satisfies this; add it to the `dnf install` line
above and skip the rest of this section. Fedora 43 and earlier package
TagLib 1.13, which does not qualify, so build 2.x from source there,
pinned to the same tag the Flatpak bundles:

```sh
git clone --depth 1 --branch v2.1 --recurse-submodules \
    https://github.com/taglib/taglib.git /tmp/taglib-src
cmake -S /tmp/taglib-src -B /tmp/taglib-build \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
    -DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF
cmake --build /tmp/taglib-build
sudo cmake --install /tmp/taglib-build
```

If your distro's TagLib is 2.x and ships the config files, the package
works and the source build is unnecessary. Flatpak users are unaffected
either way; the manifest bundles TagLib itself.

`pipewire-devel` is what enables audio output on Linux:
the engine's PipeWire sink compiles in when `libpipewire-0.3` is found and
the build prints a warning (and produces a player with no output device)
without it; `make check-deps` warns about the missing library before CMake
runs. What the sink does with the PipeWire graph is described in
[`docs/linux-audio.md`](docs/linux-audio.md). FFmpeg is optional as on
macOS; note that Fedora's default `ffmpeg-free` covers fewer codecs than a
full FFmpeg from RPM Fusion.

Wayland and X11 are both supported; the window decorations adapt to the
desktop (a Breeze/KWin profile on KDE Plasma).

## Building

The Makefile wraps the CMake invocations. Run it from the repository root.

```sh
make                    # build the application (Debug)
make -j6                # ...with six parallel jobs
make run                # build, then run with logging on the terminal
make test               # build the engine standalone and run its unit tests
make test SANITIZE=thread   # the engine's concurrency soaks under TSan
make BUILD_TYPE=Release # release build
make help               # all targets and resolved settings
```

Qt is located automatically by `scripts/find-qt.sh`. An explicit
`QT_PREFIX` is used as given. Otherwise the search takes the newest
`~/Qt/X.Y.*` tree whose X.Y matches `packaging/QT_VERSION.txt`, then
Homebrew, then the newest `~/Qt/6.x.x` tree of any version, with a note when
its minor differs from the release's. The trees are `macos` on macOS and
`gcc_64` on Linux, and only one that contains `Qt6Config.cmake` counts.
Override if needed:

```sh
make QT_PREFIX=$HOME/Qt/6.11.3/macos
make QT_PREFIX="$(brew --prefix qt)"
```

Output lands in `build/app-debug/` or `build/app-release/`.

The FFmpeg fallback is tri-state: `make RAWFORM_FFMPEG=auto` (default,
enabled if found), `on` (required, fails loudly if missing), or `off`
(native-only). Changing it for an already-configured directory needs an
explicit `make configure RAWFORM_FFMPEG=off`.

### CLion

Open the **`ui/`** directory as the project. Because the engine is added
with an explicit binary directory, the Project panel shows both `rawform`
and `rawform_audio` and builds them together.

If CMake cannot find Qt, add its prefix under **Settings, Build, Execution,
Deployment, CMake, CMake options**:

```
-DCMAKE_PREFIX_PATH=$HOME/Qt/6.11.3/macos
```

To work on the engine and run its tests, open `audio/` as a separate
project.

### Plain CMake

The Makefile is a convenience, not a requirement:

```sh
# Application (builds the engine too)
cmake -S ui -B build/app \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH=$HOME/Qt/6.11.3/macos
cmake --build build/app

# Engine, CLI and unit tests, standalone
cmake -S audio -B build/core -DCMAKE_BUILD_TYPE=Release
cmake --build build/core
ctest --test-dir build/core

# UI unit tests (opt-in; fourteen console binaries, no display needed). The
# engine's ten tests are registered in this tree too but not built by it,
# hence the label.
cmake -S ui -B build/app -DRAWFORM_BUILD_TESTS=ON
cmake --build build/app
ctest --test-dir build/app -L ui
```

### Build notes

- The application's Debug builds compile with `-Wall -Wextra -Wpedantic
  -Werror` on GCC/Clang/AppleClang, so warnings fail the build; the engine
  builds with the same warnings but without `-Werror`.
- Both CMake projects offer `-DRAWFORM_SANITIZE=thread|address` (TSan, or
  ASan+UBSan together) for sanitized runs; the Makefile's `SANITIZE=` forwards
  it to the engine build and keeps a separate build directory per profile.
- QML is lint-checked and warning-free today: `cmake --build <dir> --target
  rawform_qmllint` should stay that way (CI runs it as a non-blocking step
  whose log is compared against the previous run).
- Selecting tracks that have no cover art (no sidecar image, no embedded
  picture) would normally print one `Failed to get image from provider` QML
  warning per selection; rawform suppresses exactly that message and passes
  every other QML warning through unchanged. Set `RAWFORM_LOG_ART_MISSES=1`
  in the environment (for example in a CLion run configuration) to let the
  art-miss warnings through again for a diagnostic session.
- Timing lines live in the `rawform.perf` logging category, off by default:
  `QT_LOGGING_RULES="rawform.perf.debug=true"` turns them on (add
  `QT_LOGGING_TO_CONSOLE=1` when stderr is not a terminal on a systemd
  distribution, or Qt routes them to the journal). Each timing line names
  the operation and its elapsed time, with a count or size where one
  applies: playlist removals and moves, the reloader's drain slices, the
  Find index build, the audio sink's construction at startup, each scan's
  enumeration and read, and each cover decode. The spectrum display's
  parking and resuming with the window's exposure is logged there too, and
  on Linux, each heap trim (after a scan, and after a tool window closes)
  with the resident set before and after it.
- Engine knobs read from the environment: `RAWFORM_OUTPUT_STALL_MS` (the
  output stall watchdog in milliseconds, default 10000, 0 disables),
  `RAWFORM_NO_GAPLESS` (any value other than empty or 0 disables the
  gapless stitch), `RAWFORM_DECODER_LOG` (print which decoder opened each
  file to stderr), and `RAWFORM_PW_PODS` (dump the raw PipeWire format pods;
  see `docs/linux-audio.md`).

## Packaging

### macOS

Prebuilt `.dmg` images for Apple Silicon are attached to each
[GitHub Release](https://github.com/ret2sender/rawform/releases). They
require macOS 15 (Sequoia) or later: the bundle declares that minimum, the
libraries it carries are built from source for it, and the release fails if
any file in the bundle needs a newer macOS. Those libraries are built at the
versions in `packaging/LIBRARY_VERSIONS.txt`, the same sources the Flatpak
builds, and FFmpeg among them is built to decode only, without video codec
libraries or OpenSSL. They are ad-hoc signed and not notarized, so
Gatekeeper objects on first launch; see
[Opening an unsigned macOS build](#opening-an-unsigned-macos-build) below
before writing the app off as broken. What the CoreAudio backend does to
the output device's sample rate is described in
[`docs/macos-audio.md`](docs/macos-audio.md).

To build the image yourself instead:

```sh
make BUILD_TYPE=Release bundle   # self-contained .app
make BUILD_TYPE=Release dmg      # ...and a versioned .dmg
make BUILD_TYPE=Release install  # copy to /Applications
```

`scripts/macdeploy.sh` runs `macdeployqt`, drops plugins the application
never loads (SQL drivers and the unused Qt Quick Controls styles), re-signs
the bundle ad hoc, prints the bundled non-Qt dylibs, and then reports any
library still resolving outside the bundle. Read that final report: rawform
bundles a long media chain (libsndfile, FLAC, mpg123, ebur128, TagLib,
yaml-cpp, and with FFmpeg enabled the four libav* libraries plus their codec
dependencies), and anything listed there would be missing on another
machine.

The `.dmg` is named from `ui/VERSION.txt`, e.g.
`rawform-<version>-macos-arm64.dmg`; non-Release builds get a `-debug` style
suffix so they cannot masquerade as releases.

Built this way, the image carries Homebrew's libraries, which do not load on
a macOS older than the one they were built for; the linker warns when that
is newer than the bundle's minimum. To build the image the way a release
does, with the pinned libraries (the first command needs the network and
builds FFmpeg, so it takes a while):

```sh
scripts/build-macos-deps.sh build/deps-macos
make DEPS_PREFIX=build/deps-macos BUILD_TYPE=Release RAWFORM_FFMPEG=on dmg
scripts/check-macos-floor.sh build/app-release/rawform.app
```

The last command lists every file's minimum macOS and fails if one is above
the bundle's.

### Opening an unsigned macOS build

Distributed builds are signed **ad hoc** rather than with an Apple Developer
ID, and they are not notarized. macOS will refuse to open such an app
downloaded from the internet, usually reporting that it is *damaged and
can't be opened*.

The app is not damaged. That is Gatekeeper's response to an unrecognized
signature on a quarantined file. Clear the quarantine attribute:

```sh
xattr -dr com.apple.quarantine /Applications/rawform.app
```

This is needed once per downloaded copy; the app opens normally from then
on. The classic alternative, right-click (or Control-click) the app and
choose **Open**, reliably handles Gatekeeper's milder "unidentified
developer" prompt but on recent macOS is often refused outright for the
"damaged" phrasing, which is why the command above is the path this README
leads with.

Signing with a Developer ID and notarizing removes this step entirely. It
requires a paid Apple Developer account and is not currently done.

### Linux (Flatpak)

The supported install path on Linux is the Flatpak. Prebuilt x86_64 bundles
are attached to each
[GitHub Release](https://github.com/ret2sender/rawform/releases); rawform is
not on Flathub yet (submission is a separate, future effort), so there is no
store listing to search for.

```sh
flatpak install --user rawform-<version>-x86_64.flatpak
flatpak run com.rawform.app
```

The bundle knows where to fetch its runtime (`org.kde.Platform//6.11` from
Flathub), so a machine without it is offered the download during install. If
that fetch fails to resolve, the machine has no usable Flathub remote; some
distros preconfigure Flathub in a disabled or filtered state (Fedora live
sessions, for example). Register it yourself, then retry:

```sh
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
```

On other architectures, or to build from source, use the manifest directly:

```sh
# One-time: register Flathub if this machine never has (harmless if it
# already is), then install the runtime and SDK the manifest targets.
# Unlike the bundle install above, flatpak-builder does not fetch these
# itself.
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user flathub org.kde.Platform//6.11 org.kde.Sdk//6.11

# If a dev build's desktop integration was ever installed, remove it first
# so it cannot shadow the Flatpak's exported .desktop and icon:
ui/tools/install_linux_icons.sh --uninstall

# Build from a scratch directory OUTSIDE the repo (flatpak-builder drops
# state and stray files into the CWD):
mkdir -p ~/build/rawform-flatpak && cd ~/build/rawform-flatpak
flatpak-builder --user --install --force-clean \
    build-flatpak /path/to/rawform/packaging/flatpak/com.rawform.app.yml

flatpak run com.rawform.app
```

The manifest (`packaging/flatpak/com.rawform.app.yml`) bundles the audio
libraries the KDE runtime does not ship (FLAC, mpg123, libsndfile,
libebur128, TagLib, yaml-cpp, FFmpeg) and talks to PipeWire directly through
`xdg-run/pipewire-0`, which is what preserves bit-perfect device-rate
switching inside the sandbox. Its header comments document every sandbox
permission and pinning decision.

The Flatpak also ships the engine's diagnostic command line, so the device
inventory can be read from inside the exact environment the app runs in:

```sh
flatpak run --command=rawform_audio_cli com.rawform.app rates
```

For plain (non-Flatpak) dev builds, `ui/tools/install_linux_icons.sh`
installs the per-user `.desktop` entry and icon so the desktop shows the
correct name and icon for the running app; `--uninstall` removes them.

## Licensing

rawform is licensed under the **GNU General Public License v3.0 or later**
[`LICENSE`](LICENSE). Third-party components bundled with or linked by the
project, including the FFmpeg libraries and their codec dependencies that
ship inside packaged builds, are listed in [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md).
