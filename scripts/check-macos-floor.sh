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
# rawform - check that nothing in a macOS bundle needs a newer macOS than
# the bundle declares.
#
# The bundle's Info.plist declares LSMinimumSystemVersion, which
# ui/CMakeLists.txt fills from CMAKE_OSX_DEPLOYMENT_TARGET. dyld refuses a
# library built for a newer macOS than the one running, so a single bundled
# file with a higher minimum raises the app's real floor above what the
# plist promises. This script reads the minimum of every Mach-O file in the
# bundle, one line per architecture, and fails when any is above the
# declared floor.
#
# The minimum is the minos of the macOS LC_BUILD_VERSION load command, or
# the version of LC_VERSION_MIN_MACOSX in older binaries. An architecture
# with neither has no readable floor and fails the check as well.
#
# Usage:
#   scripts/check-macos-floor.sh [BUNDLE]
#
# BUNDLE is the .app to check (default: build/app-release/rawform.app).
# Exit status 0 when every architecture of every file is at or below the
# floor; 1 when one is above it or has no minimum, or when the bundle or its
# LSMinimumSystemVersion is missing.
#

set -euo pipefail

BUNDLE="${1:-build/app-release/rawform.app}"
BUNDLE="${BUNDLE%/}"

die() {
    echo "error: $*" >&2
    exit 1
}

[[ "$(uname -s)" == "Darwin" ]] || die "this script only runs on macOS"
[[ -d "$BUNDLE/Contents" ]] || die "bundle not found: $BUNDLE"

PLIST="$BUNDLE/Contents/Info.plist"
FLOOR="$(plutil -extract LSMinimumSystemVersion raw -o - "$PLIST" 2>/dev/null)" ||
    die "$PLIST declares no LSMinimumSystemVersion"
[[ "$FLOOR" =~ ^[0-9]+(\.[0-9]+){0,2}$ ]] ||
    die "$PLIST holds LSMinimumSystemVersion '$FLOOR'; expected a version"

# Exit status 0 when version $1 is above version $2, comparing up to three
# numeric parts with missing parts read as 0 (15 equals 15.0).
version_above() {
    awk -v a="$1" -v b="$2" 'BEGIN {
        na = split(a, x, "."); nb = split(b, y, ".")
        for (i = 1; i <= 3; i++) {
            p = (i <= na) ? x[i] + 0 : 0
            q = (i <= nb) ? y[i] + 0 : 0
            if (p > q) exit 0
            if (p < q) exit 1
        }
        exit 1
    }'
}

# Turns `vtool -show-build` output for one file into "arch minimum" lines,
# one per architecture, with "none" when it has no macOS minimum. vtool
# heads each architecture of a universal file with "<path> (architecture
# <arch>):" and a thin file with "<path>:", whose architecture comes from
# the caller. The tool entries of LC_BUILD_VERSION carry their
# own "version" field, so a version only counts under LC_VERSION_MIN_MACOSX.
PARSE='
function flush() {
    if (arch != "") print arch, (min == "" ? "none" : min)
}
$0 == path ":" {
    flush(); arch = thin; min = ""; cmd = ""; next
}
index($0, path " (architecture ") == 1 {
    flush()
    arch = substr($0, length(path) + 16)
    sub(/\):$/, "", arch)
    min = ""; cmd = ""; next
}
$1 == "cmd"      { cmd = $2; platform = ""; next }
$1 == "platform" { platform = $2; next }
$1 == "minos" && cmd == "LC_BUILD_VERSION" && platform == "MACOS" { min = $2; next }
$1 == "version" && cmd == "LC_VERSION_MIN_MACOSX" { min = $2; next }
END { flush() }
'

echo "Mach-O minimums in $BUNDLE (floor: LSMinimumSystemVersion $FLOOR)"
printf '%-8s %-8s %s\n' minos arch file

files=0
archs=0
above=0
unknown=0

while IFS= read -r -d '' file; do
    desc="$(file -b "$file" 2>/dev/null | head -n 1 || true)"
    [[ "$desc" == *Mach-O* ]] || continue
    files=$((files + 1))
    rel="${file#"$BUNDLE/Contents/"}"

    # vtool's stderr carries only xcrun cache chatter or a real failure; a
    # failure leaves no architecture lines, which counts as no minimum below.
    lines="$(vtool -show-build "$file" 2>/dev/null |
        awk -v path="$file" -v thin="${desc##* }" "$PARSE" || true)"
    [[ -n "$lines" ]] || lines="? none"

    while read -r arch min; do
        archs=$((archs + 1))
        note=""
        if [[ "$min" == none ]]; then
            unknown=$((unknown + 1))
            note="  <- no macOS minimum"
        elif version_above "$min" "$FLOOR"; then
            above=$((above + 1))
            note="  <- above $FLOOR"
        fi
        printf '%-8s %-8s %s%s\n' "$min" "$arch" "$rel" "$note"
    done <<< "$lines"
done < <(find "$BUNDLE/Contents" -type f -print0 | sort -z)

[[ "$files" -gt 0 ]] || die "no Mach-O file found under $BUNDLE/Contents"

if [[ "$above" -gt 0 || "$unknown" -gt 0 ]]; then
    echo "error: $above architecture(s) above macOS $FLOOR and $unknown with no" \
        "minimum, out of $archs in $files Mach-O file(s)" >&2
    exit 1
fi

echo "every Mach-O file runs on macOS $FLOOR ($archs architectures in $files files)"
