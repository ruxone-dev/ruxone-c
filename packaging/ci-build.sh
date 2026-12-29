#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the package recipes. CI runs this for a release; the package steps run
# as root in a throwaway container of the distribution and install packages
# there, so do not run them on your own machine. Nothing builds or loads the
# module: the packages hold its source, which DKMS builds on the user's machine.
#
#   packaging/ci-build.sh sources OUT    source archive of HEAD
#   packaging/ci-build.sh arch IN OUT    Arch release recipe, from that archive
#   packaging/ci-build.sh deb IN OUT     Debian and Ubuntu, from that archive
#   packaging/ci-build.sh rpm IN OUT     Fedora, from that archive
#
# IN and OUT are absolute paths.
set -euo pipefail

usage() { sed -n 's/^#   //p' "$0" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
driver=$(sed -n 's/^PACKAGE_NAME="\(.*\)"$/\1/p' "$root/packaging/dkms/dkms.conf")
version=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"$/\1/p' "$root/packaging/dkms/dkms.conf")
[[ -n $driver && -n $version ]] || { echo "FAIL: no name or version in packaging/dkms/dkms.conf" >&2; exit 1; }
name=$driver-$version
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# No Microsoft firmware: by the digests of the fetcher, and by name.
check_firmware() {
    local digests
    digests=$(sed -n "/<<'DIGESTS'/,/^DIGESTS/p" "$root/scripts/fetch-firmware.sh" | grep -oE ' [0-9a-f]{64} ' | tr -d ' ')
    [[ $(wc -l <<<"$digests") -ge 4 ]] || { echo "FAIL: digests not found in scripts/fetch-firmware.sh" >&2; exit 1; }
    find "$1" -type f -exec sha256sum -- {} + >"$work/files"
    [[ -s $work/files ]] || { echo "FAIL: $1 has no files" >&2; exit 1; }
    if grep -F -- "$digests" "$work/files" || sed 's|.*/||' "$work/files" | grep -iE '^(xone_dongle_|FW_ACC_)|\.cab$'; then
        echo "FAIL: Microsoft firmware in $1" >&2; exit 1
    fi
    echo "ok: no receiver firmware in $(wc -l <"$work/files") files"
}

# Look for firmware in the one package that was built and copy it to OUT.
check_package() {
    local out=$1; shift
    [[ $# == 1 && -f $1 ]] || { echo "FAIL: not exactly one package: $*" >&2; exit 1; }
    mkdir "$work/unpacked"
    case $1 in
        *.deb) dpkg-deb -x "$1" "$work/unpacked" ;;
        *.rpm) (cd "$work/unpacked" && rpm2cpio "$1" | cpio -idm --quiet) ;;
        *) bsdtar -xf "$1" -C "$work/unpacked" ;;
    esac
    [[ -f $work/unpacked/usr/src/$name/dkms.conf ]] || { echo "FAIL: $1 has no /usr/src/$name/dkms.conf" >&2; exit 1; }
    check_firmware "$work/unpacked"
    install -m 0644 "$1" "$out/"
}

sources() {
    git -C "$root" archive --format=tar --prefix="$name/" HEAD | tar -x -C "$work"
    check_firmware "$work/$name"
    git -C "$root" archive --format=tar --prefix="$name/" HEAD | gzip -n >"$1/$name.tar.gz"
}

arch() {
    local build=$work/build
    mkdir "$build"
    cp "$root/packaging/arch/$driver-dkms/"* "$1/$name.tar.gz" "$build/"
    sed -i "s/REPLACE_WITH_RELEASE_SHA256/$(sha256sum "$1/$name.tar.gz" | cut -d' ' -f1)/" "$build/PKGBUILD"
    pacman -Syu --noconfirm --needed base-devel
    # makepkg does not run as root. Its dependencies are only needed to install
    # the package, and the firmware package is in the AUR only.
    useradd --create-home builder
    chmod 0755 "$work"; chown -R builder "$build"
    (cd "$build" && runuser -u builder -- env PKGDEST="$build" makepkg --nodeps --noconfirm)
    check_package "$2" "$build"/*.pkg.tar.*
}

deb() {
    local tree=$work/$name
    tar -xf "$1/$name.tar.gz" -C "$work"
    cp -R "$tree/packaging/debian" "$tree/debian"
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    apt-get install -y --no-install-recommends build-essential
    cd "$tree"
    apt-get build-dep -y --no-install-recommends ./
    dpkg-buildpackage -b -us -uc
    check_package "$2" "$work"/*.deb
}

rpm() {
    local top=$work/rpmbuild spec=$root/packaging/rpm/$driver-dkms.spec
    # Leave a mirror that is far too slow, instead of waiting for the time limit.
    dnf -y --setopt=minrate=500k --setopt=timeout=15 install cpio make rpm-build
    mkdir -p "$top/SOURCES"
    cp "$1/$name.tar.gz" "$top/SOURCES/"
    rpmbuild -ba --define "_topdir $top" "$spec"
    check_package "$2" "$top"/RPMS/noarch/*.rpm
    # COPR builds from this one. It holds the archive and the recipe.
    install -m 0644 "$top"/SRPMS/*.src.rpm "$2/"
}

case ${1-} in
    sources) (($# == 2)) || usage; sources "$2" ;;
    arch) (($# == 3)) || usage; arch "$2" "$3" ;;
    deb) (($# == 3)) || usage; deb "$2" "$3" ;;
    rpm) (($# == 3)) || usage; rpm "$2" "$3" ;;
    *) usage ;;
esac
