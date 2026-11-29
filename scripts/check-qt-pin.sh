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
# rawform - check that the release Qt pin and the Flatpak runtime agree.
#
# packaging/QT_VERSION.txt names the Qt version a release ships. The dmg
# bundles exactly that version; the Flatpak takes its Qt from the KDE
# runtime, whose branch is a Qt minor version. This script fails when a
# runtime branch named on the release path differs from the pin's X.Y:
#   - runtime-version in packaging/flatpak/com.rawform.app.yml;
#   - every org.kde.Platform//X.Y and org.kde.Sdk//X.Y in that manifest,
#     in .github/workflows/release.yml and in README.md.
# Patch levels are not compared: the user's installed runtime decides the
# Flatpak's, so only the minor version can be held equal.
#
# Only grep -E and sed -E are used, so GNU and BSD tools behave the same.
#
# Usage:
#   scripts/check-qt-pin.sh [ROOT]
#
# ROOT is the repository root (default: the parent of this script's
# directory). Exit status 0 when everything agrees; 1 on any mismatch, a
# malformed pin, a missing file, or no runtime reference at all. Each
# mismatch is reported as file:line with the value found.
#

set -euo pipefail

ROOT="${1:-$(cd "$(dirname "$0")/.." && pwd)}"
PIN_FILE="packaging/QT_VERSION.txt"
MANIFEST="packaging/flatpak/com.rawform.app.yml"
REFERENCE_FILES=("$MANIFEST" ".github/workflows/release.yml" "README.md")

die() {
    echo "error: $*" >&2
    exit 1
}

cd "$ROOT" 2>/dev/null || die "repository root not found: $ROOT"

for file in "$PIN_FILE" "${REFERENCE_FILES[@]}"; do
    [[ -f "$file" ]] || die "missing $file under $ROOT"
done

PIN="$(tr -d '[:space:]' < "$PIN_FILE")"
[[ "$PIN" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] ||
    die "$PIN_FILE holds '$PIN'; expected a version X.Y.Z"
MINOR="${PIN%.*}"

failures=0
references=0

mismatch() {
    echo "$1: $2 (pin $PIN wants $MINOR)" >&2
    failures=$((failures + 1))
}

# ---------------------------------------------------------------------------
# The manifest's runtime-version
# ---------------------------------------------------------------------------
runtime_lines="$(grep -nE '^runtime-version:' "$MANIFEST" || true)"
[[ -n "$runtime_lines" ]] || die "$MANIFEST has no runtime-version line"

while IFS= read -r hit; do
    line="${hit%%:*}"
    value="$(printf '%s\n' "${hit#*:}" |
        sed -E "s/^runtime-version:[[:space:]]*['\"]?([^'\"[:space:]]*).*/\1/")"
    references=$((references + 1))
    [[ "$value" == "$MINOR" ]] || mismatch "$MANIFEST:$line" "runtime-version '$value'"
done <<< "$runtime_lines"

# ---------------------------------------------------------------------------
# Every runtime and SDK ref on the release path
# ---------------------------------------------------------------------------
for file in "${REFERENCE_FILES[@]}"; do
    hits="$(grep -noE 'org\.kde\.(Platform|Sdk)//[0-9]+\.[0-9]+' "$file" || true)"
    [[ -n "$hits" ]] || continue
    while IFS= read -r hit; do
        line="${hit%%:*}"
        ref="${hit#*:}"
        references=$((references + 1))
        [[ "${ref##*//}" == "$MINOR" ]] || mismatch "$file:$line" "$ref"
    done <<< "$hits"
done

# The runtime-version line alone is not enough: a release path that names
# no runtime ref means this script's patterns no longer match the files.
[[ "$references" -gt 1 ]] ||
    die "no org.kde.Platform or org.kde.Sdk ref found in ${REFERENCE_FILES[*]}"

if [[ "$failures" -gt 0 ]]; then
    echo "error: $failures runtime reference(s) disagree with $PIN_FILE ($PIN)" >&2
    exit 1
fi

echo "Qt pin $PIN agrees with the Flatpak runtime branch $MINOR ($references references)"
