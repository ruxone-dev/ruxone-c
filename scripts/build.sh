#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build ruxone_c.ko and, where the kernel has KUnit, ruxc_kunit.ko with W=1 in a
# temporary copy of module/. Fails on any compiler or modpost warning. Never
# loads a module.
#
#   scripts/build.sh [KDIR]     default KDIR: /lib/modules/$(uname -r)/build
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
kdir=${1:-/lib/modules/$(uname -r)/build}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

build() {
    local name=$1 ko=$2; shift 2
    rm -rf "${work:?}/${name:?}"; cp -R "$root/module" "$work/$name"
    make -C "$kdir" M="$work/$name" W=1 "$@" modules >"$work/$name.log" 2>&1 ||
        { cat "$work/$name.log"; echo "FAIL: $name build" >&2; exit 1; }
    # Kbuild's notes about a different gcc or pahole build are not warnings
    # of this code.
    if grep -E 'warning:|error:|WARNING:' "$work/$name.log" |
        grep -vE 'the compiler differs|pahole version differs'; then
        echo "FAIL: $name build has warnings" >&2; exit 1
    fi
    [[ -f $work/$name/$ko ]] || { echo "FAIL: $name build made no $ko" >&2; exit 1; }
    echo "ok: $name build (W=1, 0 warnings): $ko"
}

build driver ruxone_c.ko
config=$kdir/include/config/auto.conf
[[ -f $config ]] || { echo "FAIL: no $config" >&2; exit 1; }
if grep -qE '^CONFIG_KUNIT=[ym]$' "$config"; then
    build kunit ruxc_kunit.ko RUXC_KUNIT=1
else
    echo "SKIP: kunit build (this kernel has no KUnit)"
fi
