#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build and style checks for module/ and scripts/. Builds only; never loads
# a module. Where the module is loaded (a test VM) it also checks its status
# files with ruxone-tools' surface/surface-check.sh; run it as root there.
#
#   scripts/check.sh [KDIR]     default KDIR: /lib/modules/$(uname -r)/build
#   RUXONE_TOOLS=DIR            ruxone-tools checkout, default ../ruxone-tools;
#                               skip: do not compare, and go on when
#                               the shellcheck tool is missing (a test VM)
#
# Fails on any compiler warning (W=1) in the driver or, where the kernel has
# KUnit, the KUnit module (scripts/build.sh), on any checkpatch --strict
# error, warning or check, on shellcheck warnings in scripts/, and when
# scripts/fetch-firmware.sh differs from ruxone-tools' firmware/ copies: the
# DIGESTS block from digests.txt (the one firmware digest table), the rest
# outside the settings block from fetch-firmware.sh.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
kdir=${1:-/lib/modules/$(uname -r)/build}
tools=${RUXONE_TOOLS:-$root/../ruxone-tools}

for f in "$root"/scripts/*.sh; do
    bash -n "$f" || { echo "FAIL: bash -n $f" >&2; exit 1; }
done
echo "ok: bash -n scripts/*.sh"
if command -v shellcheck >/dev/null; then
    shellcheck -S warning "$root"/scripts/*.sh || { echo "FAIL: shellcheck" >&2; exit 1; }
    echo "ok: shellcheck scripts/*.sh"
elif [[ $tools == skip || -d /sys/class/ruxone_c ]]; then
    echo "SKIP: shellcheck is not installed (a test VM)"
else
    echo "FAIL: shellcheck is not installed (RUXONE_TOOLS=skip skips it on a test VM)" >&2; exit 1
fi
if [[ $tools == skip ]]; then
    echo "SKIP: firmware digests not compared with ruxone-tools (RUXONE_TOOLS=skip)"
elif [[ ! -x $tools/firmware/check-copy.sh ]]; then
    echo "FAIL: no ruxone-tools checkout with firmware/check-copy.sh at $tools (set RUXONE_TOOLS=DIR, or RUXONE_TOOLS=skip on a machine without one)" >&2
    exit 1
else
    "$tools/firmware/check-copy.sh" "$root/scripts/fetch-firmware.sh" ||
        { echo "FAIL: firmware digests differ from ruxone-tools" >&2; exit 1; }
fi

if [[ ! -d /sys/class/ruxone_c ]]; then
    echo "SKIP: status files not checked (the module is not loaded here)"
elif [[ $tools == skip ]]; then
    echo "SKIP: status files not checked (RUXONE_TOOLS=skip)"
elif ((EUID != 0)); then
    echo "FAIL: the module is loaded: run this as root to check its status files" >&2
    exit 1
else
    "$tools/surface/surface-check.sh" ruxone_c ||
        { echo "FAIL: status files" >&2; exit 1; }
    echo "ok: status files"
fi

"$root/scripts/build.sh" "$kdir"

# Not the *.mod.c of a build in module/. checkpatch exits nonzero on any
# error, warning or check, and when it cannot run at all; both fail the check.
sources=()
for f in "$root"/module/*.[ch]; do
    [[ $f == *.mod.c ]] || sources+=("$f")
done
rc=0
out=$(perl "$kdir/scripts/checkpatch.pl" --strict --no-tree --terse --show-types \
    -f "${sources[@]}" 2>&1) || rc=$?
if [[ $rc != 0 ]] || grep -qE ': (ERROR|WARNING|CHECK):' <<<"$out"; then
    echo "$out"; echo "FAIL: checkpatch --strict (exit $rc)" >&2; exit 1
fi
echo "ok: checkpatch --strict"
