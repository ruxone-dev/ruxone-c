# Packaging

ruxone-c is packaged as source that DKMS builds on the user's machine. The recipes here are drafts: nothing is in a distribution's repository or the AUR yet. Each GitHub release has the Arch and the Debian package. `dkms/dkms.conf` holds the version. `scripts/release.py` sets it there, in the recipes and in the module ([Making a release](../docs/releases.md)).

## Layout

`make install DESTDIR=… [VERSION=…]` stages the same files for every package and for `scripts/install.sh`. It neither builds nor loads the module.

| Installed file | From | Purpose |
| --- | --- | --- |
| `/usr/src/ruxone-c-<version>/module/` | `module/` | Source that DKMS builds |
| `/usr/src/ruxone-c-<version>/dkms.conf` | `packaging/dkms/dkms.conf` | How DKMS builds it. Kernels before 7.0 are skipped, except 6.18 |
| `/usr/src/ruxone-c-<version>/kernel-check.sh` | `packaging/dkms/kernel-check.sh` | Says why a kernel is too old for ruxone-c |
| `/usr/lib/modprobe.d/ruxone-c.conf` | `packaging/ruxone-c.conf` | Loads ruxone-c before `mt76x2u` |
| `/usr/bin/ruxone-c-fetch-firmware` | `scripts/fetch-firmware.sh` | Downloads the receiver firmware after the user accepts Microsoft's terms |

There is no udev rule: the kernel loads the module by the receiver's USB ID. A package must not blacklist `mt76x2u`, `xpad` or `xone`, must not unbind another driver, and must not delete settings when it is removed.

`kernel-check.sh --all` checks every installed kernel. A package should run it after installation, because most package managers show nothing of a failed DKMS build but the name of its log.

## Rules for every package

- **Depends on** DKMS, `curl` and `bsdtar`, and on the kernel headers in the way DKMS packages of that distribution do it.
- **Conflicts with** ruxone, the xone and xonedo DKMS packages, xow and ruxone-us.
- **Recommends, never requires,** `ruxoned`. Without it the controllers work as plain gamepads.
- **Firmware:** never part of a package. The files and hashes are the ones of the `xone-dongle-firmware` package, which can provide them; otherwise `ruxone-c-fetch-firmware` downloads them after the user accepts Microsoft's terms. The Debian package asks for that during installation. The Arch packages depend on `xone-dongle-firmware`, as xone's do: building that package downloads the firmware from Microsoft and installs the text of the terms, without a question. On Fedora and openSUSE an installation cannot ask; the package `ruxone-firmware`, built by the RPM recipe of ruxone-us, downloads the firmware there from Microsoft's Windows Update server (`catalog.s.download.windowsupdate.com`) without a question, for every driver. Fedora COPR will not have that package; there `ruxoned` names the command to run. Unattended, the answer to the question is no. Moving from a downloaded file to the firmware package can give a file conflict: delete the downloaded file first.

## Release archive

The recipes for a release need the source archive. Each GitHub release has it. To make it from a checkout, for a commit of your choice:

```sh
mkdir ../archives
packaging/ci-build.sh sources "$(realpath ../archives)"
```

## Arch

`arch/ruxone-c-dkms` builds the release archive, `arch/ruxone-c-dkms-git` the source from GitHub, or a local checkout (`RUXONE_C_GIT_SOURCE`, an absolute `file://` path). Copy the archive beside the release recipe, run `updpkgsums`, then `makepkg`.

The pacman hook of DKMS builds the module for every kernel with headers, and again when a kernel is updated. pacman cannot stop an installation when no kernel fits, so the package prints the reason instead.

Before publishing in the AUR: set `url` and the public source, refresh the checksum, generate `.SRCINFO` with `makepkg --printsrcinfo`, run `namcap`, and install the package in a clean Arch machine with the receiver.

## Fedora (COPR)

Not written yet. Fedora 44 and 45 can build ruxone-c, so a `noarch` package that runs `make install` in `%install` is enough. DKMS is in Fedora's own repository. In `%post` run `dkms add`, `dkms build` and `dkms install` for the version, then `kernel-check.sh --all`; in `%preun` run `dkms remove ruxone-c/%{version} --all --rpm_safe_upgrade || :`, also on an update, or DKMS keeps the old version without its source. Use `Recommends: ruxoned` and `Recommends: ruxone-firmware`. Fedora's own `akmods` is the other way to rebuild a module; it was not tried.

## openSUSE (OBS)

Not written yet. Tumbleweed can build ruxone-c, Leap 16.0 cannot (Linux 6.12). Tumbleweed has xone as a package `xone-kmp-default`, which was installed together with DKMS and the kernel in a container without being asked for. A package of ruxone-c has to conflict with it. openSUSE builds kernel modules on its build service for each kernel (`kmp` packages); that was not tried.

## Debian and Ubuntu

`debian/` builds `ruxone-c-dkms`. In the extracted source, copy `packaging/debian` to `debian` and run `dpkg-buildpackage -b -us -uc`, then `lintian` on the result. It was built, installed and purged in an Ubuntu 26.10 container; a package built on Debian testing was also installed and purged on Ubuntu 26.04. On 2026-12-26 a package built on Ubuntu 26.04 was installed and purged there in a VM with a simulated receiver, which worked without a restart. On 2026-12-28 a package built on Ubuntu 26.10 ran on [a laptop with Xubuntu 26.10](../docs/compatibility.md#on-a-laptop-with-the-arch-and-ubuntu-packages) and a real receiver.

- **Firmware:** the package asks through debconf (`ruxone-c-dkms/accept-firmware-terms`, default no) unless a firmware file is already there. An administrator can preseed the answer and so accepts the terms. A yes is remembered until the package is purged. A failed download does not fail the installation. Purging the package keeps the firmware, because other drivers use the same files. The section is `contrib`, for packages that need something from outside the free archive.
- **Kernel:** Debian testing, Ubuntu 26.04 and 26.10 can build ruxone-c. Debian 13 cannot (Linux 6.12); its backports kernel was not tried.
- **A failed build** leaves the package unconfigured, as with other DKMS packages. The reason and the other drivers are printed just before. Such a failure can also stop a kernel update, so test one before publishing.
