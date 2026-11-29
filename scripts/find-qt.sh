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
# rawform - locate a local Qt 6 installation, preferring the release pin.
#
# Prints one Qt prefix on stdout. The Makefile and scripts/macdeploy.sh both
# resolve Qt through this script, so the search order lives in one place:
#
#   1. the newest ~/Qt/<X.Y>.*/macos or gcc_64, X.Y being the minor of
#      packaging/QT_VERSION.txt, the Qt version releases ship;
#   2. Homebrew's qt formula, when brew exists;
#   3. the newest ~/Qt/6.*/macos or gcc_64 of any minor.
#
# Versions compare numerically, so 6.9.0 sorts below 6.11.1, with a sort
# invocation GNU and BSD sort both accept. A candidate counts only if it
# contains lib/cmake/Qt6/Qt6Config.cmake: `brew --prefix qt` prints a path
# whether or not the formula is installed, so a path alone proves nothing.
# When the chosen prefix's minor differs from the pin's, a note goes to
# stderr: the build works, but it is not the Qt a release ships.
#
# Usage:
#   scripts/find-qt.sh [--home DIR] [--tool NAME] [--pinned-only]
#
#   --home DIR     search DIR/Qt instead of $HOME/Qt
#   --tool NAME    also require an executable bin/NAME in the prefix
#   --pinned-only  search step 1 only
#
# Exit status: 0 when a prefix was printed, 1 when none qualified, 2 on a
# usage error.
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PIN_FILE="$SCRIPT_DIR/../packaging/QT_VERSION.txt"

home="$HOME"
tool=""
pinned_only=0

usage_error() {
    echo "error: $*" >&2
    echo "usage: scripts/find-qt.sh [--home DIR] [--tool NAME] [--pinned-only]" >&2
    exit 2
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --home|--tool)
            [[ $# -ge 2 ]] || usage_error "$1 needs a value"
            if [[ "$1" == --home ]]; then home="$2"; else tool="$2"; fi
            shift 2 ;;
        --pinned-only)
            pinned_only=1
            shift ;;
        *)
            usage_error "unknown argument: $1" ;;
    esac
done

# A missing or malformed pin disables step 1 and the note; discovery still
# works in a tree that predates the pin file.
pin=""
if [[ -f "$PIN_FILE" ]]; then
    pin="$(tr -d '[:space:]' < "$PIN_FILE")"
    [[ "$pin" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || pin=""
fi
pin_minor="${pin%.*}"

qualifies() {
    [[ -f "$1/lib/cmake/Qt6/Qt6Config.cmake" ]] || return 1
    [[ -z "$tool" || -x "$1/bin/$tool" ]]
}

# The version Qt's own CMake package declares, falling back to the
# installer's ~/Qt/<version>/<kit> layout; empty when neither says.
version_of() {
    local impl="$1/lib/cmake/Qt6/Qt6ConfigVersionImpl.cmake"
    local version=""
    if [[ -f "$impl" ]]; then
        version="$(sed -nE \
            's/^set\(PACKAGE_VERSION "([0-9]+\.[0-9]+\.[0-9]+)"\).*/\1/p' \
            "$impl" | head -n 1)"
    fi
    if [[ -z "$version" ]]; then
        version="$(basename "$(dirname "$1")")"
        [[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || version=""
    fi
    printf '%s\n' "$version"
}

# The newest qualifying installer tree whose version matches the glob $1.
# A glob that matches nothing stays literal and fails the qualifies test.
newest_tree() {
    local dir
    for dir in "$home"/Qt/$1/macos "$home"/Qt/$1/gcc_64; do
        qualifies "$dir" || continue
        printf '%s %s\n' "$(version_of "$dir")" "$dir"
    done | sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1 | cut -d' ' -f2-
}

homebrew_prefix() {
    command -v brew >/dev/null 2>&1 || return 0
    local prefix
    prefix="$(brew --prefix qt 2>/dev/null || true)"
    if [[ -n "$prefix" ]] && qualifies "$prefix"; then
        printf '%s\n' "$prefix"
    fi
}

chosen=""
if [[ -n "$pin_minor" ]]; then
    chosen="$(newest_tree "$pin_minor.*")"
fi
if [[ -z "$chosen" && "$pinned_only" -eq 0 ]]; then
    chosen="$(homebrew_prefix)"
    if [[ -z "$chosen" ]]; then
        chosen="$(newest_tree '6.*')"
    fi
fi
[[ -n "$chosen" ]] || exit 1

if [[ -n "$pin_minor" ]]; then
    version="$(version_of "$chosen")"
    if [[ "${version%.*}" != "$pin_minor" ]]; then
        echo "note: using Qt ${version:-of unknown version} at $chosen;" \
            "releases ship Qt $pin (packaging/QT_VERSION.txt)" >&2
    fi
fi

printf '%s\n' "$chosen"
