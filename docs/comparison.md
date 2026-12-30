# Which driver to use

**In short:**

- **Keep the driver you have** if your controllers work well with it.
- **[ruxone](https://github.com/ruxone-dev/ruxone), the kernel module in Rust:** of the three drivers of this project, start here if [your distribution can build it](https://github.com/ruxone-dev/ruxone#installing).
- **[ruxone-us](https://github.com/ruxone-dev/ruxone-us), a service in Rust:** for you if you do not want a kernel module. A kernel update needs no rebuild. It also runs on kernels that are too old for the modules.
- **ruxone-c, the kernel module in C:** the backup for systems that cannot build ruxone.
- **[xone]:** proven on far more hardware than any of the three. Take it for a receiver, controller, wireless headset, Chatpad or Rock Band instrument that [we have not tested](compatibility.md), or for one driver for receiver and cable.
- **Cable only:** [xpad], already part of Linux. **Bluetooth:** [xpadneo].

All three drivers of this project are experimental: they are tested with one receiver model and two controllers.

Below, ruxone-c is compared first with the other two drivers of the project, then with the drivers of other projects. State: 27 December 2026.

## The three ruxone drivers

All three drive Microsoft's Xbox Wireless receiver. They share one goal, the same receivers, controllers and features, and the same status and settings programs ([ruxone-apps](https://github.com/ruxone-dev/ruxone-apps)).

|  | **ruxone-c** | [ruxone-us](https://github.com/ruxone-dev/ruxone-us) | [ruxone](https://github.com/ruxone-dev/ruxone) |
| --- | --- | --- | --- |
| What it is | Kernel module in C | Service in Rust, without a kernel module | Kernel module in Rust with a small C shim |
| Use it for | Backup where ruxone cannot be built | Everyday use without a kernel module | **Start here,** if your distribution can build it |
| Needs | An up-to-date Linux 6.18 or 7.0, or a newer one. [Which distributions](../README.md#installing) | systemd. No kernel headers | Linux 7.2 or newer with Rust support, and the exact compiler that built the kernel |
| After a kernel update | DKMS rebuilds the module | Nothing to do | DKMS rebuilds the module, if the matching compiler is installed |
| Tried with real hardware | In virtual machines and on one laptop, with one `045e:02fe` receiver, an Xbox One and a Series S controller together. On one PC with the Series S | The same receiver and controllers, in a virtual machine and on one PC | The same receiver and controllers, in virtual machines, on one laptop and on one PC |
| Pairing | Tried with a Series S that the receiver already knew | Tried with both controllers | As ruxone-c |
| Battery level | Desktop (UPower) and ruxone-apps | ruxone-apps only | Desktop (UPower) and ruxone-apps |
| Headset sound | ALSA sound card. Heard on the 3.5 mm jack of both controllers | PipeWire. Heard on the 3.5 mm jack of both controllers | ALSA sound card. Heard on the 3.5 mm jack of both controllers |
| Sleep, and waking the PC with the Guide button | Worked on one laptop, waking with either controller, and on one PC, waking with the Series S | Worked on one PC, waking with either controller | Worked on one laptop, waking with either controller, and on one PC, waking with the Series S |
| Tuning, profiles, button remapping | Through `ruxoned`, tried with a Series S | Built in. Tuning tried with both controllers, profiles and remapping with a Series S | Through `ruxoned`, tried with a Series S |
| ruxone-apps | With the service `ruxoned` (experimental) | Yes | With the service `ruxoned` (experimental) |

`ruxoned` is a separate program from the ruxone-us repository. It connects the two kernel modules to the apps.

**On a kernel that is too old for ruxone-c,** use ruxone-us: it needs no module at all. ruxone needs a newer kernel than ruxone-c, and Rust.

**Run only one at a time.** Only one driver can have the receiver. [With another driver installed](#with-another-driver-installed) says which one gets it and how to change.

A result for one driver never counts for another. [Compatibility](compatibility.md) has the results of ruxone-c.

### What each can do, and what was tried

**All three have the same functions,** with the same limits and the same default values. What differs is how much was tried with real hardware. "Both" means an Xbox One and a Series S controller, on one `045e:02fe` receiver. "Written, not tried" means that the code exists and was tested with simulated devices only.

|  | **ruxone-c** | [ruxone-us](https://github.com/ruxone-dev/ruxone-us) | [ruxone](https://github.com/ruxone-dev/ruxone) |
| --- | --- | --- | --- |
| Installing on a real computer | Tried on one laptop, with Fedora 45, Arch Linux and Xubuntu 26.10, and on one PC, Arch Linux | Tried on one PC, Arch Linux | Tried on one laptop, with Fedora 45, Arch Linux and Xubuntu 26.10, and on one PC, Arch Linux |
| Buttons, sticks, triggers, rumble, reconnecting | Tried with both | Tried with both | Tried with both |
| Two controllers at once | Tried | Tried | Tried |
| Pairing | Tried with a Series S that the receiver already knew | Tried with both | Tried with a Series S that the receiver already knew |
| Battery level, switching off by command | Battery level tried with the Series S, switching off with both | Tried with both | Battery level tried with the Series S, switching off with both |
| Guide light | Tried with the Series S | Tried with both | Tried with the Series S |
| Switching off when the PC powers off | Tried with the Series S | Tried with both | Tried with the Series S |
| Trigger motors in games and by command | Tried with the Series S | Tried with both | Tried with the Series S |
| Quiet channel at the start | Tried | Tried | Tried |
| Changing a crowded channel while playing | Tried with the Series S, the load was pretended | Tried with a really busy channel: with both before the rules for failures were changed, since then with the Series S. A controller that does not follow was not tried | Tried with the Series S, the load was pretended |
| Headset on the 3.5 mm jack, with microphone | Tried with both | Tried with both | Tried with both |
| Tuning, profiles, button remapping | Tried with the Series S, through `ruxoned` | Tuning tried with both, the rest with the Series S | Tried with the Series S, through `ruxoned` |
| Sleep, and waking the PC | Tried on one laptop with both, and on one PC with the Series S | Tried on one PC with both | Tried on one laptop with both, and on one PC with the Series S |
| Switching idle controllers off | Tried with both | Tried with both | Tried with both |
| Wireless headsets | Written, not tried | Written, not tried | Written, not tried |
| Chatpad (off by default) | Written, not tried | Written, not tried | Written, not tried |
| Rock Band 4 guitars and drums, arcade sticks, wheels | Written, not tried | Written, not tried | Written, not tried |
| Elite paddles, Adaptive Controller | Written, not tried | Written, not tried | Written, not tried |
| Controllers that fail authentication | Xbox One and Series S do not stay connected, others not tried | The same | The same |
| More than one receiver | Written, not tried | Written, not tried | Written, not tried |
| Receivers `045e:02e6`, `02f9` and `091e` | Written, not tried | Written, not tried | Written, not tried |
| Recovery when the receiver does not take a message | Written, not tried | Written, not tried | Written, not tried |

[Compatibility](compatibility.md) has the details for ruxone-c.

### Differences on purpose

| Difference | Reason |
| --- | --- |
| Desktops show the battery level with ruxone and ruxone-c, but not with ruxone-us. The programs of ruxone-apps show it with all three | Desktops read it from the kernel, and only a kernel module can put it there |
| Headset sound: PipeWire with ruxone-us, an ALSA sound card with ruxone and ruxone-c | Only a kernel module can make a sound card |
| Names, tuning, profiles and button remapping are built into ruxone-us. The kernel modules need `ruxoned` for them | They are kept per controller in files, which is a service's work |
| Waking the PC is on by default with ruxone-us and with `ruxoned`. A kernel module alone leaves it as the kernel has it, which is off | The kernel has its own switch for this, `power/wakeup`, and a module should not change it by itself |
| Settings: options and files of the service with ruxone-us, module parameters and status files with ruxone and ruxone-c | Each is the usual way for its kind. The apps show the same settings for all three |
| The preferred channel can be chosen with ruxone-us only (`--prefer`). ruxone and ruxone-c always prefer 165. A fixed channel can be set in all three | The modules keep their settings few, and 165 is only preferred while it is quiet |
| ruxone-us refuses a firmware file whose SHA-256 hash it does not know. ruxone and ruxone-c check how the file is built and show its hash | The kernel already loads firmware only from folders of the administrator. The download script of all three checks the hash |

## With another driver installed

| Installed too | Who gets the receiver | To use ruxone-c |
| --- | --- | --- |
| [xone] or [xonedo] | Whichever loads first: Linux loads both | Uninstall it **before** you install ruxone-c. Or keep it and put `blacklist xone_dongle` in a file in `/etc/modprobe.d` |
| ruxone | The installer refuses to install both | Uninstall ruxone first |
| ruxone-us, from source | ruxone-c. ruxone-us steps back by itself | Nothing |
| `mt76x2u`, Linux's Wi-Fi driver | ruxone-c: its installation makes it load first | Nothing |
| [xow] | xow. For `045e:02fe` and `045e:02e6` its settings also keep ruxone-c from loading by itself | Uninstall xow |
| [xpad], [xpadneo] | ruxone-c. They never use this receiver | Nothing |

Restart the computer after a change; a file in `/etc/modprobe.d` must end in `.conf`. The `uninstall.sh` of xone and xonedo stops with an error while ruxone-c is installed, because it mistakes ruxone-c for xone: run ruxone-c's `scripts/uninstall.sh` first. It also deletes the receiver firmware that ruxone-c uses: afterwards run `sudo ruxone-c-fetch-firmware --accept-terms`, which accepts Microsoft's [terms](https://www.microsoft.com/en-us/legal/terms-of-use).

**To go back,** run `scripts/uninstall.sh`, or keep ruxone-c and put `install ruxone_c /bin/false` in such a file. Remove a `blacklist xone_dongle` you added. For ruxone-us, also switch off `mt76x2u`, which takes the receiver otherwise: see [Other drivers](https://github.com/ruxone-dev/ruxone-us/blob/main/docs/install.md#other-drivers) there.

## Other Xbox controller drivers

|  | **ruxone-c** | [xone] | [xonedo] | [xow] | [xpadneo] | [xpad] |
| --- | --- | --- | --- | --- | --- | --- |
| Version compared | This one | 0.6.2, 27 December 2026 | No releases; state of 7 December 2026 | 0.5; last change April 2022, no longer developed | 0.10.6, 25 December 2026 | Linux 7.4, 23 December 2026 |
| Runs as | Kernel module | Kernel module | Kernel module | Service | Kernel module | Part of Linux |
| Xbox Wireless Adapter (Xbox One and Series) | **Yes** | **Yes** | **Yes** | **Yes**, Series untested | No | No |
| Cable | No | Yes | No | No | Only the Xbox Nano Controller, experimental (new in 0.10.6) | **Yes** |
| Bluetooth | No | No | No | No | **Yes** | No |
| Picks a channel by measured load | **Yes** | No | No | No | – | – |
| Several receivers at once | Yes, hardware-unverified | Yes | Yes | No | – | – |
| Guide button wakes the PC (receiver) | Yes | Yes | Yes | No | – | – |
| Headset sound | Yes (ALSA), wireless headsets hardware-unverified | Yes (ALSA) | Yes (ALSA) | No | No | No |
| Battery level | Desktop (UPower) | Desktop (UPower) | Desktop (UPower) | Log only | Desktop | No |
| Trigger rumble | In games, off by default | In games, off by default (new in 0.6.2) | In games, optional | In games | In games | No |
| Chatpad | Hardware-unverified, [off by default](../README.md#chatpad), switched on per controller | **Yes** | **Yes** | No | No | No |
| Rock Band 4 guitars and drums | Hardware-unverified | **Yes** | **Yes** | No | No | No |

### What ruxone-c adds

- **A quiet radio channel.** It measures how busy the channels are when it starts. When its channel becomes crowded, it can move the connected controllers to a better one. Moving was tried with a Series S on a pretended load, not yet with real interference. xone and xonedo choose by transmit power (xone since 0.6.2 among the 5 GHz channels first) and do not measure traffic.
- **Your other controllers keep their drivers.** Wired and Xbox 360 controllers stay with xpad, Bluetooth ones with xpadneo. xone takes wired Xbox One and Series controllers over from xpad, unless it is installed in its dongle-only mode, which leaves out cables. Since 0.6.2 it leaves Xbox 360 controllers to xpad.
- **Control without root,** with `ruxoned`: the logged-in user can pair, rename, tune and switch off controllers. In xone, pairing and power-off by command need root.

### What xone does that ruxone-c does not

- **Uses almost everything without a successful authentication.** xone gives a controller its input device at once and also knows the older RSA authentication. ruxone-c tries three times first, and then uses only gamepads, wireless headsets without their microphone, and two Rock Band instruments, which need none. Somebody nearby could send input or [listen in](../README.md#wireless-headsets-without-encryption) over an unencrypted link. xone also uses the microphone then. Four headsets from Razer and LucidSound stay silent with xone too until they authenticate. For one of them, the LucidSound LS35X, xone 0.6.2 fixed two faults that kept it from authenticating; ruxone-c does not have those fixes.
- **Lets the receiver sleep** while no controller is connected, to save power (new in 0.6.0). Since 0.6.1 not the older receiver `045e:02e6`.
- **Runs on far more hardware,** and drives cables too.

### What is no difference

xone also uses Microsoft's original firmware, the same files. It also has sound for headsets, wakes the PC with the Guide button (on by default there, here only with `ruxoned`), and can switch idle controllers off (`idle_timeout`, off by default there).

### A kernel driver that may come

[`xbox_gip`](https://lore.kernel.org/linux-input/20260912030426.2997003-1-vi@endrift.com/) is a proposed kernel driver for Xbox One and Series controllers on a cable or with their own brand's receiver. On 23 December 2026 it was not part of Linux, and its latest version (7, from September) does not support Microsoft's receiver.

### Sources

The comparison is from source code and documentation, not from side-by-side tests, checked on 24 December 2026, xone and xpadneo on 27 December: [xone 0.6.2](https://github.com/dlundqvist/xone/tree/v0.6.2), [xonedo `1b5720e`](https://github.com/jeanbottein/xonedo/tree/1b5720e), [xow `d335d60`](https://github.com/medusalix/xow/tree/d335d60), [xpadneo 0.10.6](https://github.com/atar-axis/xpadneo/tree/v0.10.6), and xpad in [Linux `19ccdec18fd3`](https://github.com/torvalds/linux/tree/19ccdec18fd3). Corrections are welcome.

[xone]: https://github.com/dlundqvist/xone
[xonedo]: https://github.com/jeanbottein/xonedo
[xow]: https://github.com/medusalix/xow
[xpadneo]: https://github.com/atar-axis/xpadneo
[xpad]: https://docs.kernel.org/input/devices/xpad.html
