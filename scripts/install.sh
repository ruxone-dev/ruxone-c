#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Installs ruxone-c from this checkout through DKMS. scripts/uninstall.sh removes
# it again.
set -euo pipefail

usage() {
  echo "Usage: $0 [--accept-terms] [--kernel RELEASE]"
  echo 'Builds and installs the ruxone-c kernel module for the Xbox Wireless receiver.'
  echo 'It asks before it downloads the receiver firmware from Microsoft.'
  echo '  --accept-terms    do not ask: you accept the Microsoft Terms of Use for the firmware:'
  echo '                    https://www.microsoft.com/en-us/legal/terms-of-use'
  echo '  --kernel RELEASE  build for this kernel instead of the running one'
}

accept=no kernel=$(uname -r)
while (($#)); do
  case $1 in
    --accept-terms) accept=yes ;;
    --kernel) (($# > 1)) || { usage >&2; exit 2; }; kernel=$2; shift ;;
    --help | -h) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
  esac
  shift
done
if ((EUID == 0)); then
  echo 'Run this script as your regular user. It calls sudo for system setup.' >&2
  exit 2
fi

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

# Nothing is changed before all of these checks have passed.
packaging/dkms/kernel-check.sh "$kernel" || exit 1
for tool in dkms make gcc sudo modinfo sha256sum; do
  command -v "$tool" >/dev/null || [[ -x /usr/sbin/$tool ]] || { echo "Missing $tool" >&2; exit 2; }
done
# shellcheck source=scripts/installed.sh
. scripts/installed.sh
if package=$(ruxone_c_package); then
  echo "ruxone-c is installed by the package $package. Update or remove it with your package manager." >&2
  exit 1
fi

# Whether a kernel module is installed for the kernel to build for.
has_module() {
  PATH=$PATH:/usr/sbin:/sbin modinfo -k "$kernel" "$1" >/dev/null 2>&1
}
if has_module ruxone || grep -qsxF 'PACKAGE_NAME="ruxone"' /usr/src/ruxone-*/dkms.conf; then
  echo 'ruxone is installed. It drives the same receivers, so only one of the two can be. Remove ruxone first.' >&2
  exit 1
fi
if has_module xone_dongle; then
  echo 'xone is installed too. Whichever driver loads first gets the receiver. docs/comparison.md "With another driver installed" says how to switch xone off.' >&2
fi
if [[ -e /usr/bin/ruxone-usd ]]; then
  echo 'ruxone-us is installed too. It steps back while ruxone-c has the receiver.' >&2
fi

# Ask now, so that the rest runs without the user.
firmware_dir=/usr/lib/firmware
# shellcheck source=scripts/firmware-terms.sh
. scripts/firmware-terms.sh
wanted=$(bash scripts/fetch-firmware.sh --list)
mapfile -t wanted <<<"$wanted"
ask_firmware_terms "$firmware_dir" "${wanted[@]}"
download=no
for pid in "${wanted[@]}"; do
  file=$firmware_dir/xone_dongle_$pid.bin
  [[ -e $file || -L $file ]] || download=$accept
done
if [[ $download == yes ]]; then
  for tool in curl bsdtar; do
    command -v "$tool" >/dev/null || { echo "Missing $tool, which the firmware download needs. Nothing was changed." >&2; exit 2; }
  done
fi

stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
# A trial build, so that an error leaves an installed version as it is.
echo "Building for kernel $kernel..."
make -s install DESTDIR="$stage/root" VERSION=0
trial=$stage/root/usr/src/ruxone-c-0
clang=()
if grep -qx 'CONFIG_CC_IS_CLANG=y' "/lib/modules/$kernel/build/.config" 2>/dev/null; then
  clang=(LLVM=1)
fi
if ! make -C "$trial/module" -j"$(nproc)" KDIR="/lib/modules/$kernel/build" \
    "${clang[@]}" >"$stage/build.log" 2>&1; then
  tail -n 30 "$stage/build.log" >&2
  echo 'ruxone-c could not be built. Nothing was changed. The lines above are the end of the build log.' >&2
  exit 1
fi

sudo -v

# The firmware first: without it the module cannot start a receiver. A file
# that is already there is only checked.
prepare_firmware() {
  local name=xone_dongle_$1.bin
  local firmware=$firmware_dir/$name
  if [[ -L $firmware || (-e $firmware && ! -f $firmware) ]]; then
    echo "Expected a regular firmware file at $firmware." >&2
    return 1
  fi
  if [[ -f $firmware ]]; then
    # shellcheck disable=SC2024 # root reads it, the user owns the copy
    sudo cat -- "$firmware" >"$stage/$name" || return 1
    chmod 0644 "$stage/$name"
  elif [[ $accept == no ]]; then
    # It was there when the user was asked.
    echo "$firmware disappeared." >&2
    return 1
  fi
  if ! bash scripts/fetch-firmware.sh --accept-terms --pid "$1" --output "$stage"; then
    if [[ -f $firmware ]]; then
      echo "Restore the correct firmware at $firmware and run the installer again." >&2
    else
      echo "The firmware for receiver 045e:$1 could not be downloaded." >&2
    fi
    return 1
  fi
}
pids=() missing=()
for pid in "${wanted[@]}"; do
  # Without the user's yes only a file that is already there is used.
  if [[ $accept == no && ! -e $firmware_dir/xone_dongle_$pid.bin && ! -L $firmware_dir/xone_dongle_$pid.bin ]]; then
    missing+=("$pid")
  elif prepare_firmware "$pid"; then
    pids+=("$pid")
  elif ((${#wanted[@]} == 4)) && [[ $pid != 02fe ]]; then
    # No receiver is connected: the rarer ones are optional.
    echo "Continuing without firmware for receiver 045e:$pid." >&2
  else
    exit 1
  fi
done
for pid in "${pids[@]}"; do
  name=xone_dongle_$pid.bin
  if [[ $(stat -c '%u:%g:%a' -- "$firmware_dir/$name" 2>/dev/null) != 0:0:644 ]]; then
    sudo install -D -o root -g root -m 0644 -T "$stage/$name" "$firmware_dir/$name"
  fi
done

# Replace the version an earlier run installed, for every kernel that has it.
version=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"$/\1/p' packaging/dkms/dkms.conf)
status=$(sudo dkms status -m ruxone-c)
mapfile -t kernels < <(sed -n 's/^ruxone-c\/[^,]*, \([^,]*\), .*: installed.*/\1/p' <<<"$status" | grep -vxF -- "$kernel" | sort -u)
remove_version() {
  if [[ -d /var/lib/dkms/ruxone-c/$1 ]]; then
    sudo dkms remove "ruxone-c/$1" --all
  fi
  sudo make -s --no-print-directory uninstall DESTDIR= VERSION="$1"
}
remove_installed() {
  local old
  while IFS= read -r old; do
    remove_version "$old"
  done < <(installed_versions)
}
# Takes back what was done for the new version. Not "make uninstall": the
# version installed before needs the files beside its source.
drop_new() {
  sudo tail -n 20 "/var/lib/dkms/ruxone-c/$version/build/make.log" >&2 || true
  if [[ -d /var/lib/dkms/ruxone-c/$version ]]; then
    sudo dkms remove "ruxone-c/$version" --all || true
  fi
  sudo rm -rf -- "/usr/src/ruxone-c-$version"
}
others=()
while IFS= read -r old; do
  [[ $old == "$version" ]] || others+=("$old")
done < <(installed_versions)
if ((${#others[@]})); then
  # The old version goes only when the new one is installed.
  if [[ -d /var/lib/dkms/ruxone-c/$version ]]; then
    # Left by a run that was interrupted.
    sudo dkms remove "ruxone-c/$version" --all
  fi
  sudo make -s --no-print-directory install DESTDIR= VERSION="$version"
  if ! sudo dkms build "ruxone-c/$version" -k "$kernel"; then
    drop_new
    echo 'DKMS could not build ruxone-c. The version installed before stays. The lines above are the end of the build log.' >&2
    exit 1
  fi
  active=
  for old in "${others[@]}"; do
    if [[ $(sudo dkms status "ruxone-c/$old" -k "$kernel") == *': installed'* ]]; then
      sudo dkms uninstall "ruxone-c/$old" -k "$kernel"
      active=$old
    fi
  done
  if ! sudo dkms install "ruxone-c/$version" -k "$kernel"; then
    drop_new
    if [[ -n $active ]] && sudo dkms install "ruxone-c/$active" -k "$kernel"; then
      echo "DKMS could not install ruxone-c $version. Version $active is installed again." >&2
    else
      echo "DKMS could not install ruxone-c $version. No version is installed for kernel $kernel now." >&2
    fi
    exit 1
  fi
  for old in "${others[@]}"; do
    remove_version "$old"
  done
  # Removing the old version took the files beside the source with it.
  sudo make -s --no-print-directory install DESTDIR= VERSION="$version"
else
  remove_installed
  sudo make -s --no-print-directory install DESTDIR= VERSION="$version"
  if ! sudo dkms install "ruxone-c/$version" -k "$kernel"; then
    sudo tail -n 20 "/var/lib/dkms/ruxone-c/$version/build/make.log" >&2 || true
    # Left in place it would fail again at every kernel update.
    remove_installed
    echo 'DKMS could not install ruxone-c. No version of it is installed now. The lines above are the end of the build log.' >&2
    exit 1
  fi
fi
for other in ${kernels[@]+"${kernels[@]}"}; do
  [[ -n $other ]] || continue
  sudo dkms install "ruxone-c/$version" -k "$other" ||
    echo "ruxone-c could not be built again for the other kernel $other and is not installed there now." >&2
done

# The certificate DKMS signs with, found as DKMS does it. Not taken from its
# output: on Ubuntu it can ask there for a password, which needs the terminal.
signing_certificate() {
  local file
  file=$(cat /etc/dkms/framework.conf /etc/dkms/framework.conf.d/*.conf 2>/dev/null |
    sed -n "s/^ *mok_certificate=[\"']\{0,1\}\([^\"']*\).*/\1/p" | tail -n 1) || true
  if [[ -z $file ]] && grep -qxE 'ID="?ubuntu"?' /etc/os-release; then
    file=/var/lib/shim-signed/mok/MOK.der
  fi
  printf '%s\n' "${file:-/var/lib/dkms/mok.pub}"
}
# mokutil's exit status for an enrolled certificate depends on its version.
if [[ $(mokutil --sb-state 2>/dev/null) == *'SecureBoot enabled'* &&
    $(sudo mokutil --test-key "$(signing_certificate)" 2>&1) != *'is already enrolled'* ]]; then
  echo 'Secure Boot is on. The kernel loads the module only after you enroll the certificate of DKMS once.'
  echo 'DKMS names it above as "Public certificate (MOK)": sudo mokutil --import FILE, then restart and confirm.'
fi
# openSUSE does not run the kernel hook of DKMS, and its service, which builds
# the modules at the next start instead, is off there.
if grep -qE '^ID="?opensuse' /etc/os-release && [[ $(systemctl is-enabled dkms.service 2>/dev/null) != enabled ]]; then
  if sudo systemctl enable --quiet dkms.service; then
    echo 'Switched on dkms.service, so that DKMS builds ruxone-c for a new kernel at its first start.'
  else
    echo 'dkms.service could not be switched on. After each kernel update, restart and run: sudo dkms autoinstall' >&2
  fi
fi
# On some systems (Fedora) DKMS then builds the boot images again. It only prints
# when that fails and still reports success.
log=/var/lib/dkms/post_transaction.log
if sudo test "$log" -nt "$stage/build.log" && [[ $(sudo sed -n 's/^# exit code: //p' "$log" | tail -n 1) == [1-9]* ]]; then
  # The error of one kernel can stand far above the output for the next.
  sudo grep -iE 'error|fail|no space' "$log" | head -n 20 >&2 || true
  sudo tail -n 10 "$log" >&2
  echo "ruxone-c $version is installed for kernel $kernel, but the boot images could not be built again. The whole output is in $log." >&2
  echo 'Do not restart yet: a kernel that was installed just now may not start. If the lines above name a full disk, free space in /boot; otherwise update the whole system. Then run this script again.' >&2
  firmware_hint ruxone-c-fetch-firmware "${missing[@]}" >&2
  exit 1
fi
echo "ruxone-c $version is installed for kernel $kernel. Restart the computer to use it."
firmware_hint ruxone-c-fetch-firmware "${missing[@]}"
