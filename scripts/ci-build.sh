#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the module against the kernel headers a distribution packages. CI runs
# this as root in a throwaway container of each distribution; it installs
# packages, so do not run it on your own machine. Never loads a module.
#
#   scripts/ci-build.sh required    fails when no kernel is new enough
#   scripts/ci-build.sh optional    passes then too, with a warning
#
# A kernel that is too old is always reported, never skipped in silence. Every
# other problem fails: no headers, a build error, any compiler warning.
set -euo pipefail

mode=${1-}
[[ $mode == required || $mode == optional ]] || { echo "Usage: $0 required|optional" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)

report() {
    echo "$1"
    [[ -z ${GITHUB_STEP_SUMMARY:-} ]] || echo "- $1" >>"$GITHUB_STEP_SUMMARY"
}

# shellcheck source=/dev/null
. /etc/os-release
echo "::group::Install kernel headers on $PRETTY_NAME"
case $ID in
    arch)
        pacman -Syu --noconfirm --needed gcc make perl linux-headers linux-lts-headers ;;
    fedora)
        # Leave a mirror that is far too slow, instead of waiting for the time limit.
        dnf -y --setopt=minrate=500k --setopt=timeout=15 --setopt=fastestmirror=True install gcc make perl-interpreter elfutils-libelf-devel diffutils findutils gawk kernel-devel ;;
    debian)
        apt-get update
        DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends gcc make linux-headers-amd64 ;;
    ubuntu)
        apt-get update
        DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends gcc make linux-headers-generic ;;
    opensuse-*)
        # The same for openSUSE's mirrors, in bytes per second.
        mkdir -p /etc/zypp/zypp.conf.d
        printf '[main]\ndownload.min_download_speed = 524288\n' >/etc/zypp/zypp.conf.d/ci.conf
        zypper -n install --no-recommends gcc make gawk findutils diffutils kernel-default-devel ;;
    *)
        echo "FAIL: no package names known for $ID" >&2; exit 1 ;;
esac
echo "::endgroup::"

# The distributions put the build tree in different places; some link one
# place to the other.
trees=()
while IFS= read -r tree; do
    trees+=("$tree")
done < <(for d in /lib/modules/*/build /usr/src/kernels/* /usr/src/linux-*-obj/*/default; do
    [[ ! -f $d/include/config/kernel.release ]] || realpath "$d"
done | sort -u)
((${#trees[@]})) || { echo "FAIL: no kernel build tree found" >&2; exit 1; }

built=0
for tree in "${trees[@]}"; do
    release=$(<"$tree/include/config/kernel.release")
    # The same check as DKMS uses.
    if ! why=$("$root/packaging/dkms/kernel-check.sh" "$release" "$tree" 2>&1 >/dev/null); then
        # The rest names other drivers.
        why=${why%%$'\n'*}
        report "$PRETTY_NAME, **not built**. $why"
        echo "::warning title=Not built::$PRETTY_NAME: $why"
        continue
    fi
    "$root/scripts/build.sh" "$tree"
    built=$((built + 1))
    if grep -qE '^CONFIG_KUNIT=[ym]$' "$tree/include/config/auto.conf"; then
        report "$PRETTY_NAME, kernel $release: module and KUnit module built without warnings"
    else
        report "$PRETTY_NAME, kernel $release: module built without warnings; no KUnit module, this kernel has no KUnit"
    fi
done
if ((built == 0)) && [[ $mode == required ]]; then
    echo "FAIL: the module must build on this distribution" >&2; exit 1
fi
