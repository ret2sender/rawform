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
# rawform - check that the library list and the Flatpak manifest pin the
# same sources.
#
# packaging/LIBRARY_VERSIONS.txt names the source of every non-Qt library a
# release bundles; packaging/flatpak/com.rawform.app.yml builds the same
# libraries as modules. This script fails when a git or archive source of a
# manifest module differs from the list's line of the same name:
#   - git: the url, the tag (the list's version) and the commit;
#   - archive: the url and the sha256, and the list's version must appear
#     in the url.
# It also fails on a manifest git source without a commit, on a module with
# no line in the list, and on a malformed or duplicate list line. List lines
# with no module are reported as macOS only: the Flatpak's runtime supplies
# those libraries.
#
# Only bash builtins read the files, so GNU and BSD systems behave the same
# (bash 3.2 included: no associative arrays).
#
# Usage:
#   scripts/check-library-pins.sh [ROOT]
#
# ROOT is the repository root (default: the parent of this script's
# directory). Exit status 0 when everything agrees; 1 on any mismatch, a
# missing file, or a manifest with no git or archive source at all. Each
# problem is reported as file:line.
#

set -euo pipefail

ROOT="${1:-$(cd "$(dirname "$0")/.." && pwd)}"
LIST="packaging/LIBRARY_VERSIONS.txt"
MANIFEST="packaging/flatpak/com.rawform.app.yml"

die() {
    echo "error: $*" >&2
    exit 1
}

cd "$ROOT" 2>/dev/null || die "repository root not found: $ROOT"

for file in "$LIST" "$MANIFEST"; do
    [[ -f "$file" ]] || die "missing $file under $ROOT"
done

failures=0

problem() {
    echo "$1: $2" >&2
    failures=$((failures + 1))
}

# Trailing whitespace and one pair of matching quotes come off a YAML value.
unquote() {
    local value="$1"
    local single="^'(.*)'\$"
    local double='^"(.*)"$'
    value="${value%"${value##*[![:space:]]}"}"
    if [[ "$value" =~ $single || "$value" =~ $double ]]; then
        value="${BASH_REMATCH[1]}"
    fi
    printf '%s' "$value"
}

# ---------------------------------------------------------------------------
# The list
# ---------------------------------------------------------------------------
list_names=()
list_versions=()
list_urls=()
list_pins=()
list_lines=()
list_used=()

skip_re='^[[:space:]]*(#|$)'
line_re='^([A-Za-z0-9._+-]+)[[:space:]]+([^[:space:]]+)[[:space:]]+([^[:space:]]+)[[:space:]]+([^[:space:]]+)[[:space:]]*$'
commit_re='^[0-9a-f]{40}$'
sha256_re='^[0-9a-f]{64}$'

lineno=0
while IFS= read -r line || [[ -n "$line" ]]; do
    lineno=$((lineno + 1))
    [[ "$line" =~ $skip_re ]] && continue
    if [[ ! "$line" =~ $line_re ]]; then
        problem "$LIST:$lineno" "malformed line; expected: name version url pin"
        continue
    fi
    name="${BASH_REMATCH[1]}"
    version="${BASH_REMATCH[2]}"
    url="${BASH_REMATCH[3]}"
    pin="${BASH_REMATCH[4]}"
    if [[ "$url" == *.git ]]; then
        [[ "$pin" =~ $commit_re ]] ||
            problem "$LIST:$lineno" "$name: '$pin' is not a 40-digit commit"
    else
        [[ "$pin" =~ $sha256_re ]] ||
            problem "$LIST:$lineno" "$name: '$pin' is not a 64-digit sha256"
    fi
    for ((i = 0; i < ${#list_names[@]}; i++)); do
        [[ "${list_names[i]}" != "$name" ]] ||
            problem "$LIST:$lineno" "$name already listed at line ${list_lines[i]}"
    done
    list_names+=("$name")
    list_versions+=("$version")
    list_urls+=("$url")
    list_pins+=("$pin")
    list_lines+=("$lineno")
    list_used+=(0)
done < "$LIST"

# ---------------------------------------------------------------------------
# The manifest's module sources
# ---------------------------------------------------------------------------
sources=0
agreed=()

# Compares the source gathered so far with the list, then forgets it.
flush_source() {
    local type="$src_type" at="$MANIFEST:$src_line" i found=-1 where
    src_type=""
    [[ "$type" == git || "$type" == archive ]] || return 0
    sources=$((sources + 1))

    for ((i = 0; i < ${#list_names[@]}; i++)); do
        [[ "${list_names[i]}" == "$module" ]] && { found=$i; break; }
    done
    if [[ "$found" -lt 0 ]]; then
        problem "$at" "module $module has no line in $LIST"
        return 0
    fi
    list_used[found]=1
    where="$LIST:${list_lines[found]}"

    [[ "$src_url" == "${list_urls[found]}" ]] ||
        problem "$where" "$module url ${list_urls[found]}; $at has $src_url"
    if [[ "$type" == git ]]; then
        [[ "$src_tag" == "${list_versions[found]}" ]] ||
            problem "$where" "$module tag ${list_versions[found]}; $at has '$src_tag'"
        if [[ -z "$src_commit" ]]; then
            problem "$at" "$module git source has no commit"
        elif [[ "$src_commit" != "${list_pins[found]}" ]]; then
            problem "$where" "$module commit ${list_pins[found]}; $at has $src_commit"
        fi
    else
        [[ "$src_sha256" == "${list_pins[found]}" ]] ||
            problem "$where" "$module sha256 ${list_pins[found]}; $at has '$src_sha256'"
        [[ "$src_url" == *"${list_versions[found]}"* ]] ||
            problem "$where" "$module version ${list_versions[found]} is not in its url"
    fi
    agreed+=("$module ${list_versions[found]}")
}

module_re='^  - name:[[:space:]]*(.+)$'
type_re='^[[:space:]]+- type:[[:space:]]*(.+)$'
field_re='^[[:space:]]+(url|tag|commit|sha256):[[:space:]]*(.+)$'

module=""
src_type=""
src_line=0
src_url=""
src_tag=""
src_commit=""
src_sha256=""
in_modules=0
lineno=0
while IFS= read -r line || [[ -n "$line" ]]; do
    lineno=$((lineno + 1))
    if [[ "$in_modules" -eq 0 ]]; then
        [[ "$line" == "modules:"* ]] && in_modules=1
        continue
    fi
    if [[ "$line" =~ $module_re ]]; then
        flush_source
        module="$(unquote "${BASH_REMATCH[1]}")"
    elif [[ "$line" =~ $type_re ]]; then
        flush_source
        src_type="$(unquote "${BASH_REMATCH[1]}")"
        src_line=$lineno
        src_url=""
        src_tag=""
        src_commit=""
        src_sha256=""
    elif [[ -n "$src_type" && "$line" =~ $field_re ]]; then
        value="$(unquote "${BASH_REMATCH[2]}")"
        case "${BASH_REMATCH[1]}" in
            url)    src_url="$value" ;;
            tag)    src_tag="$value" ;;
            commit) src_commit="$value" ;;
            sha256) src_sha256="$value" ;;
        esac
    fi
done < "$MANIFEST"
flush_source

# No source at all means the patterns above no longer match the manifest.
[[ "$sources" -gt 0 ]] || die "no git or archive source found in $MANIFEST"

macos_only=()
for ((i = 0; i < ${#list_names[@]}; i++)); do
    [[ "${list_used[i]}" -eq 1 ]] ||
        macos_only+=("${list_names[i]} ${list_versions[i]}")
done

if [[ "$failures" -gt 0 ]]; then
    echo "error: $failures problem(s) between $LIST and $MANIFEST" >&2
    exit 1
fi

echo "Library pins agree with the Flatpak manifest ($sources sources):"
for entry in "${agreed[@]}"; do
    echo "  $entry"
done
if [[ "${#macos_only[@]}" -gt 0 ]]; then
    echo "macOS only (the Flatpak's runtime supplies these):"
    for entry in "${macos_only[@]}"; do
        echo "  $entry"
    done
fi
