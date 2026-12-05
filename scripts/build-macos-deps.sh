#!/usr/bin/env bash
# This file is part of rawform.
# Copyright (C) 2026 Etienne Fleurant
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program. If not, see <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: GPL-3.0-or-later

#
# rawform - build the macOS release's non-Qt libraries from pinned sources.
#
# The dmg bundles libsndfile, libFLAC, libmpg123, libebur128, TagLib,
# yaml-cpp, FFmpeg, and the Ogg, Vorbis and Opus libraries libsndfile links.
# Homebrew's bottles of them change between releases and are built for the
# macOS they were bottled on, which then becomes the app's real floor. This
# script builds each one from the source packaging/LIBRARY_VERSIONS.txt
# pins (the Flatpak's own sources, for the libraries it bundles), for the
# deployment target in ui/CMakeLists.txt, into one prefix that the
# Makefile's DEPS_PREFIX links against:
#
#   scripts/build-macos-deps.sh build/deps-macos
#   make DEPS_PREFIX=$PWD/build/deps-macos BUILD_TYPE=Release \
#       RAWFORM_FFMPEG=on dmg
#
# Each library keeps the options the Flatpak manifest builds it with, except
# FFmpeg: the app only decodes audio through it, so it is built decode-only,
# without network, devices, filters or the scaler, and without external
# libraries, which keeps every video codec library and OpenSSL out of the
# bundle. pthreads stays on: the app calls FFmpeg from several threads, and
# without a thread library FFmpeg's locks and one-time setup do nothing.
#
# Install names are absolute paths into the prefix, as Homebrew's are, so
# macdeployqt finds, copies and rewrites them the same way. The build sees
# only the prefix's pkg-config files, and a last check fails if any library
# in the prefix links something outside it and the system.
#
# Usage:
#   scripts/build-macos-deps.sh [PREFIX]
#
# PREFIX (default: build/deps-macos under the repository root) must be empty
# or absent; the script never deletes it. Sources and build trees go in a
# temporary directory, removed on success and kept, with its path printed,
# on failure.
#
# Environment:
#   JOBS   parallel build jobs (default: the CPU count)
#
# Needs git, curl, shasum, cmake, ninja, make and the Xcode command line
# tools, and the network: github.com and downloads.sourceforge.net.
#

set -euo pipefail

die() {
    echo "error: $*" >&2
    exit 1
}

[[ "$(uname -s)" == "Darwin" ]] || die "this script only runs on macOS"

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LIST="$ROOT/packaging/LIBRARY_VERSIONS.txt"
JOBS="${JOBS:-$(sysctl -n hw.ncpu)}"

for tool in git curl shasum cmake ninja make; do
    command -v "$tool" >/dev/null 2>&1 || die "$tool not found"
done

TARGET="$(sed -nE 's/^set\(CMAKE_OSX_DEPLOYMENT_TARGET "([0-9.]+)".*/\1/p' \
    "$ROOT/ui/CMakeLists.txt")"
[[ "$TARGET" =~ ^[0-9]+(\.[0-9]+)*$ ]] ||
    die "no CMAKE_OSX_DEPLOYMENT_TARGET found in ui/CMakeLists.txt"

PREFIX="${1:-$ROOT/build/deps-macos}"
mkdir -p "$PREFIX"
PREFIX="$(cd "$PREFIX" && pwd)"
[[ -z "$(ls -A "$PREFIX")" ]] ||
    die "$PREFIX is not empty; remove it or name another prefix"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/rawform-deps.XXXXXX")"
succeeded=0
finish() {
    if [[ "$succeeded" -eq 1 ]]; then
        rm -rf "$WORK"
    else
        echo "error: the build stopped; sources and build trees are in $WORK" >&2
    fi
}
trap finish EXIT

# Every compiler and linker run targets the deployment target, and
# pkg-config sees the prefix only, never Homebrew's .pc files.
export MACOSX_DEPLOYMENT_TARGET="$TARGET"
export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig"
export PKG_CONFIG_PATH=""
MINFLAG="-mmacosx-version-min=$TARGET"

echo "==> prefix            : $PREFIX"
echo "==> deployment target : macOS $TARGET"
echo "==> work directory    : $WORK"

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------

# Prints "name version url pin" for each library line of the list.
list_entries() {
    local line skip='^[[:space:]]*(#|$)'
    while IFS= read -r line || [[ -n "$line" ]]; do
        [[ "$line" =~ $skip ]] && continue
        printf '%s\n' "$line"
    done < "$LIST"
}

# Fetches the source of $1 at version $2 from url $3 into $WORK/src/$1 and
# refuses it unless it is pinned $4: a git tag must point at that commit, a
# tarball must have that sha256.
fetch() {
    local name="$1" version="$2" url="$3" pin="$4" dir="$WORK/src/$1"
    local head sum archive
    echo "==> $name $version: fetching"
    if [[ "$url" == *.git ]]; then
        local submodules=()
        # TagLib 2.x does not build without its utfcpp submodule.
        [[ "$name" == taglib ]] && submodules=(--recurse-submodules --shallow-submodules)
        git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$version" \
            ${submodules[@]+"${submodules[@]}"} "$url" "$dir"
        head="$(git -C "$dir" rev-parse HEAD)"
        [[ "$head" == "$pin" ]] ||
            die "$name: tag $version is at $head, not at the pinned $pin"
    else
        archive="$WORK/src/${url##*/}"
        curl -fsSL --retry 3 -o "$archive" "$url"
        sum="$(shasum -a 256 "$archive" | cut -d ' ' -f 1)"
        [[ "$sum" == "$pin" ]] ||
            die "$name: ${url##*/} has sha256 $sum, not the pinned $pin"
        mkdir -p "$dir"
        tar -xf "$archive" -C "$dir" --strip-components 1
    fi
}

# ---------------------------------------------------------------------------
# Build systems
# ---------------------------------------------------------------------------

# Configures, builds and installs the CMake project in $1 with the options
# that follow.
cmake_build() {
    local src="$1"
    shift
    cmake -S "$src" -B "$src/_build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_INSTALL_NAME_DIR="$PREFIX/lib" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="$TARGET" \
        -DCMAKE_PREFIX_PATH="$PREFIX" \
        -DBUILD_SHARED_LIBS=ON \
        "$@"
    cmake --build "$src/_build" --parallel "$JOBS"
    cmake --install "$src/_build"
}

# ---------------------------------------------------------------------------
# Recipes, one per library, with the Flatpak manifest's options
# ---------------------------------------------------------------------------

build_libogg() {
    cmake_build "$1" -DBUILD_TESTING=OFF -DINSTALL_DOCS=OFF
}

build_libvorbis() {
    # The release tarball's libtool build gives the libraries their
    # conventional names and version fields (libvorbis.0.dylib, current
    # 5.9.0), which the CMake build of the same release does not. configure
    # sets its own optimization flags, so CFLAGS only adds the target.
    (
        cd "$1"
        # Its Darwin flags include -force_cpusubtype_ALL, an obsolete linker
        # option that current Apple linkers refuse; rewriting configure in
        # place keeps its mode.
        sed 's/ -force_cpusubtype_ALL//g' configure > configure.tmp
        cat configure.tmp > configure
        rm configure.tmp
        ./configure --prefix="$PREFIX" --disable-static \
            --disable-dependency-tracking --disable-docs --disable-examples \
            --with-ogg="$PREFIX" \
            CFLAGS="$MINFLAG" LDFLAGS="$MINFLAG"
        make -j"$JOBS"
        make install
    )
}

build_opus() {
    cmake_build "$1" -DOPUS_BUILD_SHARED_LIBRARY=ON \
        -DOPUS_BUILD_TESTING=OFF -DOPUS_BUILD_PROGRAMS=OFF -DBUILD_TESTING=OFF
}

build_flac() {
    cmake_build "$1" -DBUILD_PROGRAMS=OFF -DBUILD_EXAMPLES=OFF \
        -DBUILD_TESTING=OFF -DBUILD_DOCS=OFF -DINSTALL_MANPAGES=OFF
}

build_mpg123() {
    (
        cd "$1"
        ./configure --prefix="$PREFIX" --disable-static \
            --disable-dependency-tracking \
            CFLAGS="-O2 $MINFLAG" LDFLAGS="$MINFLAG"
        make -j"$JOBS"
        make install
    )
}

build_libsndfile() {
    cmake_build "$1" -DBUILD_PROGRAMS=OFF -DBUILD_EXAMPLES=OFF \
        -DBUILD_TESTING=OFF -DENABLE_EXTERNAL_LIBS=ON -DENABLE_MPEG=OFF \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5
}

build_libebur128() {
    cmake_build "$1" -DCMAKE_POLICY_VERSION_MINIMUM=3.5
}

build_taglib() {
    cmake_build "$1" -DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF
}

build_yaml_cpp() {
    # 0.8.0 uses uint16_t without including <cstdint>, which current
    # standard libraries no longer pull in transitively; the Flatpak
    # manifest inserts the same include into every source file.
    local file
    for file in "$1"/src/*.cpp; do
        { printf '#include <cstdint>\n'; cat "$file"; } > "$file.tmp"
        mv "$file.tmp" "$file"
    done
    cmake_build "$1" -DYAML_BUILD_SHARED_LIBS=ON -DYAML_CPP_BUILD_TESTS=OFF \
        -DYAML_CPP_BUILD_TOOLS=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5
}

build_ffmpeg() {
    (
        cd "$1"
        # On Darwin, configure links CoreFoundation, CoreVideo and CoreMedia
        # into every build whatever its components; -dead_strip_dylibs keeps
        # only the dylibs that supply a symbol, so a decode-only build loads
        # none of the three.
        ./configure --prefix="$PREFIX" \
            --enable-gpl --enable-version3 \
            --enable-shared --disable-static \
            --disable-programs --disable-doc \
            --disable-autodetect --enable-pthreads --enable-zlib \
            --disable-network --disable-avdevice --disable-avfilter \
            --disable-swscale --disable-encoders --disable-muxers \
            --extra-cflags="$MINFLAG" --extra-ldflags="$MINFLAG" \
            --extra-ldsoflags="-Wl,-dead_strip_dylibs"
        # --disable-autodetect also covers the thread library; without it
        # FFmpeg's locks are no-ops, unsafe for an app that decodes on one
        # thread while it probes metadata on another.
        grep -q '^#define HAVE_PTHREADS 1$' config.h ||
            die "ffmpeg: configure left pthreads off"
        make -j"$JOBS"
        make install
    )
}

# ---------------------------------------------------------------------------
# Build, in the list's order
# ---------------------------------------------------------------------------

mkdir -p "$WORK/src"
start=$SECONDS

while read -r name version url pin; do
    case "$name" in
        libogg|libvorbis|opus|flac|mpg123|libsndfile|libebur128|taglib|ffmpeg)
            recipe="build_$name" ;;
        yaml-cpp)
            recipe="build_yaml_cpp" ;;
        *)
            die "no recipe for $name, listed in $LIST" ;;
    esac
    # Neither step may read the list through the loop's stdin.
    fetch "$name" "$version" "$url" "$pin" < /dev/null
    echo "==> $name $version: building"
    "$recipe" "$WORK/src/$name" < /dev/null
done < <(list_entries)

# ---------------------------------------------------------------------------
# Every library links only into the prefix and the system
# ---------------------------------------------------------------------------
echo "==> Checking the prefix's load commands"
outside=""
for lib in "$PREFIX"/lib/*.dylib; do
    [[ -L "$lib" ]] && continue
    while IFS= read -r ref; do
        ref="${ref#"${ref%%[![:space:]]*}"}"
        ref="${ref%% (*}"
        case "$ref" in
            "$PREFIX/lib/"*|/usr/lib/*|/System/*) ;;
            *) outside="$outside    ${lib##*/} -> $ref"$'\n' ;;
        esac
    done < <(otool -L "$lib" | tail -n +2)
done
[[ -z "$outside" ]] || die "libraries link outside the prefix and the system:"$'\n'"$outside"

echo "==> Built in $((SECONDS - start)) s:"
for lib in "$PREFIX"/lib/*.dylib; do
    [[ -L "$lib" ]] || echo "    ${lib##*/}"
done
succeeded=1
