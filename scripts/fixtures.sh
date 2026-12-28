#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Regenerate module/fixtures/ruxc_fixtures.h, the shared protocol fixture
# cases the KUnit tests read, from a ruxone-tools checkout (its fixtures/
# directory and export.py). With --check, fail when the header differs.
#
#   scripts/fixtures.sh [--check] FIXTURES_DIR
set -euo pipefail

check=0
if [[ ${1:-} == --check ]]; then check=1; shift; fi
dir=${1:?usage: scripts/fixtures.sh [--check] FIXTURES_DIR}
root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/module/fixtures/ruxc_fixtures.h
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT

(cd "$dir" && python3 -I export.py c --guard RUXC_FIXTURES_H \
    --prefix input. --prefix ff. --prefix gip.rumble \
    --prefix gip.elite2-raw-report-request \
    --prefix gip.status-battery --prefix gip.led- --prefix gip.power-off \
    --prefix gip.identify-series-s --prefix gip.identify-xbox-one \
    input.txt rumble.txt gip.txt) >"$tmp"

if [[ $check == 1 ]]; then
    diff -u "$out" "$tmp" && echo "ok: fixtures header is current"
else
    cp "$tmp" "$out"
    echo "wrote $out"
fi
