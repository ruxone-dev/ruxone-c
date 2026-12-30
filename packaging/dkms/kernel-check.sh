#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Checks whether ruxone-c can be built for a kernel.
#
#   kernel-check.sh RELEASE [KDIR]   one kernel
#   kernel-check.sh --all            every installed kernel
set -euo pipefail

modules_dir=/lib/modules

usage() {
  echo "Usage: ${0##*/} RELEASE [KDIR]" >&2
  echo "       ${0##*/} --all" >&2
  exit 2
}

alternatives() {
  cat >&2 <<'TEXT'
Where ruxone-c cannot be built, another driver of the same project works:
  ruxone-us  runs as a service; needs no kernel headers
TEXT
}

too_old() {
  echo "Kernel $1: too old. ruxone-c needs an up-to-date Linux 6.18 or 7.0, or a newer one. Update the system and restart." >&2
}

# Whether kernel $1 with build directory $2 has what ruxone-c needs, else the
# reason on stderr.
check() {
  local release=$1 kdir=$2 common only
  # DKMS skips a kernel that does not match this, whatever it contains.
  only=$(sed -n 's/^BUILD_EXCLUSIVE_KERNEL="\(.*\)"$/\1/p' "$(dirname -- "$0")/dkms.conf")
  if [[ ! $release =~ $only ]]; then
    too_old "$release"
    return 1
  fi
  if [[ ! -r $kdir/Makefile ]]; then
    echo "Kernel $release: its headers are missing. Install the headers (or -devel) package of this kernel." >&2
    return 1
  fi
  # Debian and openSUSE keep the common headers in a second folder, which the
  # Makefile here includes. Its path can be relative.
  if [[ ! -r $kdir/include/linux/slab.h ]]; then
    common=$(sed -n 's/^include \(.*\)\/Makefile$/\1/p' "$kdir/Makefile")
    kdir=$(cd -P -- "$kdir" && cd -P -- "${common:-.}" 2>/dev/null && pwd) || kdir=
  fi
  # Headers in a place not known here: let the compiler decide.
  [[ -r $kdir/include/linux/slab.h ]] || return 0
  # Three things ruxone-c uses. Linux 7.0 has the first two; stable updates bring
  # the first to older series too, but only 6.18 has both. The third came with
  # 7.1 and with stable updates such as 7.0.10; first seen missing in Ubuntu
  # 26.04's first kernel, 7.0.0-14.
  if ! grep -qw kzalloc_obj "$kdir/include/linux/slab.h" ||
      ! grep -qs '^struct sha256_ctx {' "$kdir/include/crypto/sha2.h" ||
      ! grep -qsw hid_safe_input_report "$kdir/include/linux/hid.h"; then
    too_old "$release"
    return 1
  fi
}

case $#:${1:-} in
  1:--all)
    usable=no failed=no
    for dir in "$modules_dir"/*/; do
      # A folder left over from a removed kernel has neither.
      [[ -d $dir/kernel || -d $dir/build/include ]] || continue
      release=${dir%/} release=${release##*/}
      if check "$release" "$modules_dir/$release/build"; then
        echo "Kernel $release: ruxone-c can be built."
        usable=yes
      else
        failed=yes
      fi
    done
    if [[ $usable == no ]]; then
      echo 'ruxone-c cannot be built for any installed kernel.' >&2
    fi
    if [[ $usable == no || $failed == yes ]]; then
      alternatives
    fi
    [[ $usable == yes ]] || exit 1
    ;;
  *:-* | 0:*) usage ;;
  1:* | 2:*)
    if ! check "$1" "${2:-$modules_dir/$1/build}"; then
      echo 'ruxone-c cannot be built for this kernel.' >&2
      alternatives
      exit 1
    fi
    echo "Kernel $1: ruxone-c can be built."
    ;;
  *) usage ;;
esac
