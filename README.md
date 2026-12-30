# ruxone-c

A Linux kernel module in C for Microsoft's Xbox Wireless Adapter and the controllers that connect to it.

**Written with AI.** The code, tests and documentation of this project were written with Claude and Codex. A person decides what is built and tries it with real controllers. [What was tested](docs/compatibility.md) lists what has run on real hardware and what has not.

**Status: experimental.** It has run in test VMs, on one laptop and on one PC, with one receiver, an Xbox One and an Xbox Series S controller. **It is the backup of [ruxone](https://github.com/ruxone-dev/ruxone)**, the kernel module of this project in Rust: use ruxone-c where [ruxone cannot be built](https://github.com/ruxone-dev/ruxone#installing). If you do not want a kernel module, use [ruxone-us](https://github.com/ruxone-dev/ruxone-us). [Which driver to use](docs/comparison.md) compares them with each other and with other projects.

## Why ruxone-c?

**If your controllers work well with the driver you have, keep it.** [xone](https://github.com/dlundqvist/xone) is proven on far more hardware and also drives cables. For Bluetooth use [xpadneo](https://github.com/atar-axis/xpadneo).

I started this project because my own PC restarted unexpectedly while I used xone 0.5.8, the newest version at that time. The restarts stopped when I unplugged the receiver or uninstalled xone. I never found the cause, and it may have been only my machine. I also had connection problems with the small Xbox Wireless Adapter (`045e:02fe`). I first added a workaround to xone that steps through the radio channels while pairing; it is part of xone since 0.5.6. I wanted a driver that keeps Microsoft's original firmware, as xone does, and picks a good channel by itself, as the Windows driver does. I also wanted to see and control my controllers from a desktop app, a terminal app and the command line, and to get notifications, for example when a battery is low.

Reasons to try ruxone-c:

- **It builds on more systems than ruxone,** because it needs no Rust and accepts older kernels.
- **It looks for a quiet radio channel.** It measures how busy the channels are when it starts, and can move connected controllers when theirs gets crowded. Moving was tried with a Series S on a pretended load only.
- **You can set up each controller:** stick and trigger tuning, button remapping, profiles and names, in a desktop app, a terminal app or on the command line. This needs [ruxone-apps](https://github.com/ruxone-dev/ruxone-apps) and the experimental service [`ruxoned`](https://github.com/ruxone-dev/ruxone-us/blob/main/docs/dbus.md#ruxoned). With a real Series S, a name, a profile with a deadzone and a remapped button were tried from the desktop app; the rest was tried only through `ruxoned`, if at all ([what was tried](https://github.com/ruxone-dev/ruxone-apps/blob/main/docs/features.md)).
- **No root for everyday things** such as pairing or switching a controller off, also through `ruxoned`.
- **Trigger motors in games,** if you switch them on, also through `ruxoned`.

It is tested with one receiver model and two controllers. [Which driver to use](docs/comparison.md) has the full comparison, also where xone is better.

## Status

| What | State |
| --- | --- |
| Slim receiver `045e:02fe` with one Series S | Seen on hardware in a VM: input, rumble, reconnect, receiver replug, battery, Guide light, switching off, pairing with the receiver button, channel moves on a pretended load |
| Xbox One and Series S together | Seen on hardware in a VM: separate input and rumble, one leaving and coming back, module reload and receiver replug while both rumble |
| Sleep, and waking the PC with the Series S or the Xbox One | Tried on one laptop, and with the Series S on one PC |
| Installing from source, with both controllers, and removing it | Tried on the same laptop, with Fedora 45 |
| Installing the packages, with both controllers, and removing them | Tried on the same laptop, with Arch and Xubuntu 26.10. The Arch packages were also installed on one PC |
| Pairing an Xbox One or a controller that was never paired to the receiver | **Hardware-unverified** |
| Several receivers, receivers `045e:02e6`, `02f9`, `091e` | **Hardware-unverified** |
| Sound and microphone of a wired headset on the 3.5 mm jack of either controller | Heard on hardware with one headset, in a VM and, with the Series S, on one PC |
| Elite and Adaptive controllers, other headsets, Chatpad ([off by default](#chatpad), switched on per controller), Rock Band 4 instruments, arcade sticks, racing wheels (no force feedback) | **Hardware-unverified** |

Everything marked hardware-unverified is written and was tested only with simulated devices, or not at all. Outside a VM only one laptop and one PC have run it. [Compatibility](docs/compatibility.md) has each result. Do you have hardware from this list? [Tell us how it went](CONTRIBUTING.md#hardware-tests), also if it does not work.

The battery appears in UPower, where desktops read it. The module has status files under `/sys/class/ruxone_c`, described in [docs/architecture.md](docs/architecture.md#start-and-status-files). `ruxoned`, an experimental service in the ruxone-us repository, connects it to the programs of [ruxone-apps](https://github.com/ruxone-dev/ruxone-apps); with real controllers it ran in a test VM, on one laptop and on one PC.

## Installing

**The packaging is new.** On a real computer with a real receiver it was installed, used and removed on one laptop, from source on Fedora 45 and from the packages on Arch and Xubuntu 26.10. The Arch packages were also installed on one PC. Other than that it was built, installed, updated and removed in containers. In VMs with a simulated receiver it was installed and removed on Fedora and Arch and the module started by itself; on Fedora it was also built again after a kernel update. The packages were installed, installed again while in use, and removed in VMs with Arch and Ubuntu 26.04. On a real computer, updates to a newer version, Secure Boot and other distributions are untested.

ruxone-c is built on your machine by DKMS, and again after each kernel update. It needs an up-to-date Linux 6.18 or 7.0, or a newer one:

| Distribution (checked 2026-12-22, x86-64) | Kernel | ruxone-c |
| --- | --- | --- |
| Arch Linux | 7.3.9 | Builds and installs |
| Arch Linux with `linux-lts` | 6.18.70 | Builds and installs |
| Fedora 45 | 7.3.10 | Builds and installs |
| Fedora 44 | 7.3.10 | Builds and installs. Not with its first kernel, 6.19.10: update the system |
| Ubuntu 26.10 | 7.3.0-23 | Builds and installs |
| Ubuntu 26.04 | 7.0.0-56 | Builds and installs. Not with its first kernel, 7.0.0-14: update the system |
| openSUSE Tumbleweed | 7.3.9 | Builds and installs |
| Debian testing | 7.3.9 | Builds and installs |
| Debian 13, openSUSE Leap 16.0 | 6.12 | No: kernel too old |

On an older kernel the installer says so and changes nothing. Use [ruxone-us](https://github.com/ruxone-dev/ruxone-us) there, which needs no kernel module.

You need DKMS, `make`, `gcc`, `curl`, `bsdtar` and the headers of your kernel. **Update the whole system and restart first:** otherwise these packages can bring parts of a newer kernel with them, which happened on a Fedora that was only partly updated. Then get the source and run the installer as your regular user:

```sh
git clone https://github.com/ruxone-dev/ruxone-c
cd ruxone-c
scripts/install.sh
```

It asks whether you accept the [Microsoft Terms of Use](https://www.microsoft.com/en-us/legal/terms-of-use) and then downloads the receiver firmware from Microsoft. If you say no, or nobody can answer, the driver is installed without it. The receiver does not work until you accept the terms with `sudo ruxone-c-fetch-firmware --accept-terms` or install the package `xone-dongle-firmware`, where your distribution has it. `scripts/install.sh --accept-terms` accepts them without a question.

Then restart the computer. Plugging the receiver in again is not always enough: a driver that is already loaded can take it first. The installer puts the source in `/usr/src/ruxone-c-<version>`, the firmware in `/usr/lib/firmware`, the helper `ruxone-c-fetch-firmware` in `/usr/bin` and one modprobe setting in `/usr/lib/modprobe.d/ruxone-c.conf`.

- **Other drivers:** ruxone, xone and ruxone-c drive the same receivers, so keep only one of them. The installer refuses beside ruxone and warns beside xone, which openSUSE may have installed by itself. ruxone-us can stay installed from source: it steps back while ruxone-c has the receiver. That was tried in a VM with a real receiver, and with a ruxone-c from this installer and a simulated one. [With another driver installed](docs/comparison.md#with-another-driver-installed) says how to change and go back.
- **MediaTek Wi-Fi adapters** should keep working (not tested): ruxone-c does not match them. The modprobe setting only makes ruxone-c load before `mt76x2u`, which would otherwise take the receiver.
- **To keep an installed ruxone-c from loading,** put `install ruxone_c /bin/false` in a file in `/etc/modprobe.d`. A `blacklist` line is not enough.
- **Other installed kernels** get ruxone-c at their next update, or with `sudo dkms autoinstall -k <kernel release>`.
- **After a kernel update** with a failed build, `/var/lib/dkms/ruxone-c/<version>/build/make.log` has the reason. `sudo dkms autoinstall -k <new kernel release>` tries again.
- **openSUSE** builds the module for a new kernel only at the first start of that kernel, with `dkms.service`, which is off by default. The installer switches it on; removing ruxone-c leaves it on. If the receiver is plugged in and does not work at that start, restart once more: another driver can take it before the module is built. That case was not tried. If you installed version 0.2.0 or earlier, run `sudo systemctl enable --now dkms.service` once, or the driver is missing after a kernel update.
- **If the installer says that the boot images could not be built again,** do not restart yet. If it names a full disk, free space in `/boot`, otherwise update the whole system. Then run the installer again; it says when all is well.
- **Secure Boot:** the kernel accepts the module only after you enroll the certificate of DKMS. The installer says how. This worked in VMs with Fedora 45 and Ubuntu 26.10; on a real computer it is untested.
- **Secure Boot with the Ubuntu package:** up to 0.2.0 its installation can stop at "generating them using update-secureboot-policy" and wait forever. To avoid that, run `sudo update-secureboot-policy --new-key` and `sudo mokutil --import /var/lib/shim-signed/mok/MOK.der` before you install it. If it waits already, restart the computer, run the second of these commands and then `sudo dpkg --configure -a`. Later versions ask for the password during the installation if there is no certificate yet. If there is one that is not enrolled, run the second command. In each case, then restart the computer and enter the password again in the blue screen.

**Packages:** each [release](https://github.com/ruxone-dev/ruxone-c/releases) has `ruxone-c-dkms` for Arch and one for Debian and Ubuntu as files to download. They are not signed, and no distribution's repository has them yet, nor the AUR. For Fedora 44 and 45 the driver, `ruxoned` and the apps are [in COPR](#fedora-from-copr). Before you install a package, remove an installation from source with `scripts/uninstall.sh`. The Arch package needs `xone-dongle-firmware` from the AUR. The recipes and notes for other distributions are in [packaging](packaging/README.md).

### Fedora, from COPR

[COPR](https://copr.fedorainfracloud.org/coprs/vectorwpl/ruxone/) is Fedora's service for packages that are not part of Fedora itself. It signs them, and updates come with the others. The computer has to be up to date first: otherwise the new kernel that comes with the headers may get no boot image and does not start. So first run `sudo dnf upgrade --refresh` and restart. Then:

```sh
sudo dnf copr enable vectorwpl/ruxone
sudo dnf install ruxone-c-dkms ruxoned ruxone-apps ruxone-controllers
sudo ruxone-c-fetch-firmware --accept-terms
```

The last command accepts the [Microsoft Terms of Use](https://www.microsoft.com/en-us/legal/terms-of-use) and downloads the receiver's firmware from Microsoft. Leave it out if a firmware file is installed already. Then restart the computer. With Secure Boot, first enroll the certificate of DKMS with the command that the installation prints; this was not tried.

If you installed the driver from source, remove it first with `scripts/uninstall.sh`. The packages were installed, updated and removed in clean containers, and a new kernel got the module by itself. This driver's package was not yet used with a real receiver on Fedora.

## Using it

Press the button on the receiver, then hold the pair button on the controller until its light blinks fast. The pairing window is open for 60 seconds. Pairing this way was tried with a Series S that the receiver already knew, not yet with a new controller or an Xbox One; a controller already paired to the receiver connects when you switch it on.

`cat /sys/class/ruxone_c/rx*/state` shows `ready` when the receiver works. Otherwise `state_detail` beside it says what is missing, for example the firmware file; the receiver starts by itself once the file is there.

### Idle controllers

A controller that nobody has used for 15 minutes is switched off to save its batteries. Switch it on again with its Guide button; it need not be paired again. Each controller has its own time.

- Buttons, D-pad, paddles, Share and Guide count when they change and while they are held.
- Sticks and triggers count when they move by a sixteenth of their range or more, and while they are held past half way. A drifting stick does not count.
- Running rumble, sound to or from its headset, and every key of a Chatpad count too. A headset that is only plugged in does not.
- On wheels, guitars and drums a pedal, lever or tilt counts when it moves, not while it stays.

For another time in minutes (up to 1440, a day), or `0` for never, put this in a file in `/etc/modprobe.d`; it applies when the module is loaded next, at the latest after a restart of the computer:

```text
options ruxone_c idle_timeout=30
```

To change it at once, until the module is unloaded: `echo 30 | sudo tee /sys/module/ruxone_c/parameters/idle_timeout`. When the time changes, every controller's time starts again. `ruxoned` changes it for apps and keeps the choice. That choice then wins: `ruxoned` writes it again when it starts and when the module is loaded.

### Chatpad

A Chatpad on a controller types like a keyboard. **It is off by default, because it would let somebody nearby type on your computer:** the receiver connects any device that asks, and the handshake makes a key but does not prove that a controller is a real one, or yours. Somebody in radio range who imitates a controller with a Chatpad could open a terminal and run commands as you.

If you use a Chatpad, switch it on for that one controller. All others stay off, also ones that connect for the first time.

- **With `ruxoned` and the apps:** `ruxonectl chatpad NAME on`, the TUI or the GUI. It asks for an administrator's password, because it is for every user of the computer and the login screen too, and it is remembered. `ruxonectl chatpad NAME off` needs no password.
- **Without them:** `echo 1 | sudo tee /sys/class/ruxone_c/rx0gip1/chatpad` for the controller in slot 1, until it disconnects; `0` switches it off. To keep it, put this rule in `/etc/udev/rules.d/90-chatpad.rules`, with the text of the controller's file `serial` (`sudo cat /sys/class/ruxone_c/rx0gip1/serial`), and connect the controller again:

```text
ACTION=="change", SUBSYSTEM=="ruxone_c", ENV{RUXONE_CHANGED}=="*serial*", ATTR{serial_state}=="known", ATTR{serial}=="THE SERIAL NUMBER", ATTR{chatpad}="1"
```

The controller is recognised by its serial number, so no keyboard exists before it has told that over the encrypted link. A controller without one, or one that failed authentication, cannot have a Chatpad. Switching off removes the keyboard and releases its keys at once.

**What is left:** somebody who knows the controller's serial number can still imitate it, with a keyboard. The number is no secret: every PC or console that the controller connects to can read it. So switch a Chatpad on only for a controller you use one with, and off again when you no longer do.

While it is off, the kernel log says so when a Chatpad is plugged in, and the controller works as without one.

### Headset without a microphone in the sound settings

The driver may offer the microphone while the desktop does not use it. PipeWire desktops remember one sound profile per receiver, also one that was chosen while another driver such as xone was in use. If that was an output only, the headset plays but shows no microphone.

Open the volume control (for example `pavucontrol`, tab "Configuration"), and choose "Stereo Output + Mono Input" for "Xbox Wireless Adapter for Windows". Seen with ruxone on an Arch PC with PipeWire 1.6.12 that had used xone before.

### Wireless headsets without encryption

A wireless headset that pairs with the receiver itself has to authenticate. Only then is its connection encrypted. If that fails three times, ruxone-c uses it all the same, with limits:

- **Sound works,** but it is not encrypted: somebody nearby with the right radio equipment could listen in on what you hear, calls included, or play something to you.
- **The microphone stays off,** so that nobody can listen in on you and your room. The sound card has no recording device and no microphone controls. The driver tells the headset to mute its microphone and drops anything it still sends. Whether a headset really stops sending then has not been checked with a real one: if it has a mute button, press it.
- **Four models stay silent** because they play nothing without authentication: Razer Thresher (`1532:0a16`), two versions of the Razer Kaira Pro (`1532:0a25`, `1532:0a27`) and the LucidSound LS35X (`2f12:0023`). The list is xone's.

How to tell: the headset can play but not record, its status file `authenticated` is 0, and the kernel log says "the headset plays without authentication, its link is not encrypted and its microphone stays off". Switching the headset off and on makes it try again. All of this is hardware-unverified. It does not concern a headset on a controller's jack: that one uses the controller's connection, and works only if that is encrypted.

### Several receivers

Every receiver you plug in works on its own, with its own controllers and status files. By default they keep to different radio channels as long as there is a quiet one. So far this was tested with simulated receivers only, not with two real ones.

Some counterfeit receivers share one radio address, so two of them disturb each other. Give one of them another address by the USB port it is plugged into (its name in `/sys/bus/usb/devices`); the address must start with `62:45:b0` to `62:45:bf`. For an installed ruxone-c, put this in a file in `/etc/modprobe.d`, make it readable by root only (`sudo chmod 600`) and restart:

```text
options ruxone_c radio_address=3-1.2=62:45:bd:xx:xx:xx
```

For a development build, give the same setting to `insmod`: `sudo insmod module/ruxone_c.ko radio_address=…`. Nothing is written to the receiver permanently. Pair its controllers again after a change. This was tried with one genuine receiver and a Series S, not with a counterfeit one. The module never logs the address, but `sudo` may write the command to the system log.

## Removing

```sh
scripts/uninstall.sh --dry-run   # shows the steps
scripts/uninstall.sh
```

If the module is still in use, it stays loaded until the next restart. The firmware stays unless you add `--firmware`, and also then if another driver uses it. A package is removed with the package manager.

## The three drivers

ruxone-c is one of three drivers of the same project for Microsoft's Xbox Wireless receiver. The other two are [ruxone](https://github.com/ruxone-dev/ruxone), a kernel module in Rust, and [ruxone-us](https://github.com/ruxone-dev/ruxone-us), a service. [Which driver to use](docs/comparison.md) compares them.

**Run only one at a time.** Only one driver can own the receiver, and that includes xone and the kernel's Wi-Fi driver `mt76x2u`, which also claims it. Before you load a development build with `insmod`, stop the userspace service (`sudo systemctl stop ruxone-us.service`). All three use the same firmware files (`xone_dongle_<pid>.bin`).

A result for one driver never counts for another. Developer and test tools for all three are in [ruxone-tools](https://github.com/ruxone-dev/ruxone-tools).

## Relation to xbox_gip

[`xbox_gip`](https://lore.kernel.org/linux-input/20260912030426.2997003-1-vi@endrift.com/) is a proposed kernel driver for Xbox One and Series controllers on a cable or with their own brand's receiver. It is not part of Linux yet, and it does not support Microsoft's receiver. ruxone-c is a separate module, but its device drivers use a table with the same shape as the one in `xbox_gip`, and the receiver code is kept apart from them. That should make it easier to move to `xbox_gip` if it is merged and gets support for such receivers. No move is decided. [Interfaces](docs/architecture.md#interfaces) compares the two.

## Firmware

The repository does not include Microsoft's firmware. The opt-in fetcher downloads a Windows driver package on your machine, extracts the matching blob and checks its SHA-256 hash:

```sh
bash scripts/fetch-firmware.sh --help
bash scripts/fetch-firmware.sh --accept-terms --pid 02fe
```

Read Microsoft's terms before using `--accept-terms`. The local `firmware/` output is ignored by Git. Run from the repository, the fetcher does not install firmware system-wide; the installed `ruxone-c-fetch-firmware` writes to `/usr/lib/firmware`. Without `--pid` the fetcher fetches the image of each connected receiver, or all four if none is connected; an existing file with the pinned hash is verified and kept, a different one is refused. The digests come from the project's one table (ruxone-us `crates/firmware`, copied in ruxone-tools `firmware/digests.txt`); never edit the `DIGESTS` block by hand. `scripts/check.sh` checks it against ruxone-tools.

## Build

Needs an up-to-date Linux 6.18 or 7.0, or a newer one, the headers of the target kernel (`kernel-devel` on Fedora) and the firmware installed as `/lib/firmware/xone_dongle_<pid>.bin` for your receiver's USB product ID, for example `xone_dongle_02fe.bin` (see [Loading and removing](#loading-and-removing)):

```sh
make -C module                  # builds module/ruxone_c.ko
scripts/check.sh                # scripts, W=1 build, checkpatch; see docs/architecture.md
sudo modprobe -a ff-memless snd-pcm; sudo insmod module/ruxone_c.ko [channel=165]   # test machine or VM only
```

## Loading and removing

For a development build, only in a test VM with the receiver passed through (see [Safety](#safety)). Nothing is installed system-wide except the firmware file you copy (here for a `045e:02fe`):

```sh
bash scripts/fetch-firmware.sh --accept-terms --pid 02fe       # writes firmware/xone_dongle_02fe.bin
sudo install -m 0644 firmware/xone_dongle_02fe.bin /lib/firmware/
sudo modprobe -a ff-memless snd-pcm   # force feedback helper and sound core the module needs
sudo insmod module/ruxone_c.ko
sudo rmmod ruxone_c
```

`cat /sys/class/ruxone_c/rx*/state` shows `ready` a few seconds later; `state_detail` beside it says what is missing otherwise. The files are described in [docs/architecture.md](docs/architecture.md#start-and-status-files).

`rmmod` stops every controller's motors, releases the receiver and leaves its firmware running; the next load restarts it. To remove everything, unload the module and delete the `/lib/firmware/xone_dongle_<pid>.bin` you copied, unless another driver (xone, ruxone-us, ruxone) uses it. A `blacklist mt76x2u` you added for the test stays under `/etc/modprobe.d/` until you remove it.

## Safety

The mainline `mt76x2u` driver also claims `045e:02fe` and `02e6`. Load development builds only in a test machine or VM with the receiver passed through. An installation with `scripts/install.sh` is no development build.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md), [docs/architecture.md](docs/architecture.md) and [docs/compatibility.md](docs/compatibility.md). [Changes](CHANGELOG.md) lists what is new, [Making a release](docs/releases.md) is for maintainers.

## License

GPL-2.0-or-later. See [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).

This is an independent project. Microsoft has no part in it and does not endorse it. Microsoft, Xbox and Windows are trademarks of the Microsoft group of companies.
