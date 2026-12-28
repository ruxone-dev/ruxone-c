#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Removes what scripts/install.sh installed. Controller settings are never
# touched, and the firmware stays unless asked.
set -euo pipefail

usage() {
  echo "Usage: $0 [--firmware] [--dry-run]"
  echo 'Removes ruxone-c installed from source by scripts/install.sh.'
  echo '  --firmware  also remove the receiver firmware /usr/lib/firmware/xone_dongle_*.bin;'
  echo '              kept while xone, ruxone, ruxone-us or a package still uses it'
  echo '  --dry-run   print the commands that change the system instead of running them'
}

firmware=no dry_run=no
for arg in "$@"; do
  case $arg in
    --firmware) firmware=yes ;;
    --dry-run) dry_run=yes ;;
    --help | -h) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
  esac
done

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
# shellcheck source=scripts/installed.sh
. scripts/installed.sh
# A root shell from "su" can lack the folders of dkms and modprobe.
PATH=$PATH:/usr/sbin:/sbin

# Runs a command that changes the system: as root, through sudo when needed.
as_root() {
  if [[ $dry_run == yes ]]; then
    printf '+'; printf ' %q' "$@"; printf '\n'
  elif ((EUID == 0)); then
    "$@"
  else
    sudo "$@"
  fi
}

if package=$(ruxone_c_package); then
  echo "ruxone-c is installed by the package $package. Remove it with your package manager." >&2
  exit 1
fi

if [[ -d /sys/module/ruxone_c ]]; then
  as_root modprobe -r ruxone_c ||
    echo 'ruxone-c is still in use and stays loaded until the next restart.' >&2
fi

for dir in /var/lib/dkms/ruxone-c/*/; do
  [[ -d $dir && ! -L ${dir%/} ]] || continue
  version=${dir%/} version=${version##*/}
  # The folder also holds links named after each kernel.
  [[ $version == kernel-* ]] || as_root dkms remove "ruxone-c/$version" --all
done
mapfile -t versions < <(installed_versions)
for version in ${versions[@]+"${versions[@]}"}; do
  as_root make -s --no-print-directory uninstall DESTDIR= VERSION="$version"
done
# Also when the source folder was already gone.
as_root rm -f -- /usr/lib/modprobe.d/ruxone-c.conf /usr/bin/ruxone-c-fetch-firmware

kept=
if [[ $firmware == yes ]]; then
  user=
  for path in /sys/module/xone_dongle /sys/module/ruxone /usr/bin/ruxone-usd \
      /usr/src/xone-* /usr/src/xonedo-* /usr/src/ruxone-[0-9]*; do
    [[ -e $path ]] && user=$path
  done
  if [[ -z $user ]] && ! user=$(find /lib/modules/ \( -name 'xone[-_]dongle.ko*' -o -name 'ruxone.ko*' \) -print -quit); then
    user='perhaps another driver (/lib/modules could not be searched)'
  fi
  if [[ -n $user ]]; then
    echo "Keeping the firmware: $user uses the same files." >&2
    kept=yes
  else
    for pid in 02e6 02f9 02fe 091e; do
      file=/usr/lib/firmware/xone_dongle_$pid.bin
      [[ -f $file && ! -L $file ]] || continue
      if package=$(package_of "$file"); then
        echo "Keeping $file: it belongs to the package $package." >&2
        kept=yes
      else
        as_root rm -f -- "$file"
      fi
    done
  fi
fi

if [[ $dry_run == yes ]]; then
  echo 'Dry run: nothing was changed.'
  exit 0
fi
echo 'ruxone-c removed.'
if [[ $firmware == no ]]; then
  echo 'Kept: the receiver firmware in /usr/lib/firmware (remove it with --firmware).'
elif [[ $kept == yes ]]; then
  echo 'Kept: some receiver firmware, see above.'
fi
