# Compatibility evidence

Status is **unverified** until a named physical receiver and controller pass a recorded run with this module. Build results, KUnit tests, code review and results of other drivers (including ruxone and ruxone-us) are separate evidence and never imply support. Raw captures and logs are kept privately; this page holds redacted results only.

This page has the runs with real controllers. [Tests without a real controller](tests-without-controllers.md) has the rest: the real receiver with simulated controllers, simulated receivers, and the packages.

## Matrix

| Receiver | Xbox One | Series X\|S | Elite | Adaptive |
| --- | --- | --- | --- | --- |
| `045e:02fe` slim | In a VM, together with a Series S: input, rumble, reconnect, reload, replug ([results](#xbox-one-and-series-s-together-on-hardware-in-a-vm)) | Series S in a VM: input, rumble, reconnect, replug, battery, Guide light, power-off, pairing, channel move ([results](#series-s-controller-on-hardware-in-a-vm)) | Unverified | Unverified |
| `045e:02e6` | Unverified | Unverified | Unverified | Unverified |
| `045e:02f9` | Unverified | Unverified | Unverified | Unverified |
| `045e:091e` | Unverified | Unverified | Unverified | Unverified |

## Not yet tested

A real Chatpad, headsets other than the [wired one](#headset-sound-on-hardware), a channel move caused by real interference, two real receivers, a counterfeit receiver, battery levels other than High, a controller that charges, pairing an Xbox One, pairing a controller that was never paired to this receiver, an Elite or Adaptive Controller, a beacon seen by a Wi-Fi monitor, channel moves on a real PC, a real receiver on kernels other than 7.2.11, 7.3.0 (Ubuntu), 7.3.9 and 7.3.11, other receivers.

**LucidSound LS35X: hardware-unverified.** The way chunks are acknowledged and repeated announces ignored ([GIP layer](architecture.md#gip-layer)) follows reports about this headset in xone. Only KUnit cases with made-up losses cover it here. The same goes for a stick, wheel or PDP Jaguar that stops in the middle of its authentication.

## Installed as a user would, on a real PC

2026-12-26, one run on a laptop of 2010, the one of the [sleep tests](#sleep-and-waking-a-real-pc-on-hardware) (Fedora 45, kernel 7.2.11, SELinux enforcing), receiver `045e:02fe`, an Xbox One and a Series S controller. The module from source with `scripts/install.sh` (ruxone-c 84bfcd2), `ruxoned` and the apps from test builds of the RPM packages.

| Item | Result |
| --- | --- |
| Restart after the installation, receiver plugged in | The driver had the receiver without a further step |
| Firmware | It was downloaded in the desktop app. Receiver ready about 8 s later, without a replug. Both controllers were on, but connected only 78 s after that, after almost 7 minutes without a receiver. The cause is not known |
| Button A and rumble on each controller | Worked, each alone |
| Name, Guide light, button map, rumble strength of the Series S | Kept after it was off and on, and after a restart of `ruxoned` |
| SELinux | Nothing of the driver or `ruxoned` was stopped. A denial (`nnp_transition`) for `udevadm` is logged and harmless |
| Removal with `scripts/uninstall.sh --firmware`, and of the packages | Only the saved settings stay, in `/var/lib/ruxone-us` |

**Restart after the installation.** If the Wi-Fi driver `mt76x2u` was already loaded, it keeps the receiver until then.

Not tried on a real PC: Secure Boot, updates to a newer version, distributions other than Fedora, Arch and Xubuntu.

## On a PC with the Arch packages

2026-12-27, one guided run on an Arch PC, kernel 7.3.9, one `045e:02fe`, a Series S. The packages `ruxone-c-dkms` (ruxone-c 53053c3), `ruxoned` (ruxone-us 94b8da5) and the apps (ruxone-apps 78f1608) replaced `ruxone-us`. The controller kept its name, profile and Guide light. All steps passed:

| Part | Result |
| --- | --- |
| Installation | DKMS built the module, and the receiver was ready about 17 s after the start, without a restart of the PC |
| Pairing from the desktop app | Paired and connected. Without a press of the pair button the window closed after 60 s |
| A profile with another deadzone and button A sending B | Worked |
| Two minutes of use, then the receiver unplugged and plugged in again | Stayed connected. Ready after 3.1 s, and the controller connected by itself |
| Four more replugs | Ready after 3.1 s each time |
| Headset with microphone on the jack | The tester heard a tone and their own voice |
| One sleep of 9 s with waking switched on | The Xbox button woke the PC, the receiver was ready 3 s later, the controller connected and button A arrived |

The desktop told of each unplugged receiver once and of nothing else, and the driver logged no warning.

2026-12-28, a short second run on the same PC with the Series S, from the packages of ruxone-c ba24ac8, `ruxoned` (ruxone-us e1e91e8) and the apps (ruxone-apps 4c0f543), again in place of `ruxone-us`: button A, two minutes of use, the receiver unplugged and plugged in again. Ready after 3.1 s, and the controller connected by itself. One notification, the right one. The driver logged only two messages about the receiver being pulled out.

2026-12-29, the packages of ruxone-c 0.2.0 before their release, with `ruxoned` 0.2.2 and the apps 0.1.1, on the same PC with the Series S and the Xbox One, one after the other:

| Part | Result |
| --- | --- |
| Switched off by the driver and on again, ten times with each controller | 20 of 20 connected and authenticated with one press of the Xbox button |
| Button A held while the driver switched the controller off | Released after 0.1 s with each |
| Rumble and Guide light | Worked on each |
| The receiver unplugged and plugged in again, with the Series S | The receiver was ready, and the controller worked again |

The kernel logged no warning of the driver, also none about a deprecated workqueue. Not part of this run: pairing, a headset, a sleep, and the faults that the other changes of 0.2.0 are for, such as lost messages.

Not part of any of these runs: a restart of the PC, removing the packages, and the restart of a receiver that stopped answering.

## On a laptop with the Arch and Ubuntu packages

Two guided runs on the laptop of the [sleep tests](#sleep-and-waking-a-real-pc-on-hardware), a ThinkPad T410, with one `045e:02fe`, an Xbox One and a Series S. ruxone-c fe03d97, `ruxoned` (ruxone-us b6dc6be) and the apps (ruxone-apps ae87404), all from their packages. DKMS built the module on the laptop.

| Part | Arch Linux, kernel 7.3.11, 2026-12-27 | Xubuntu 26.10, kernel 7.3.0-23, 2026-12-28 |
| --- | --- | --- |
| Installation in place of ruxone | `ruxoned` and the apps were removed first and installed again later. The firmware from `xone-dongle-firmware` was there | `ruxoned` stayed. The firmware was fetched at the installation, after a yes to Microsoft's terms |
| Restart with both controllers left on | The receiver was ready, and both connected again by themselves | The same, although `mt76x2u` was loaded, too |
| Without `ruxoned` | Both were plain gamepads, button A arrived once from each | Not part of the run |
| With `ruxoned` and the apps | One gamepad for each, button A arrived once from each | The same, and rumble worked on each alone |
| The same version of `ruxoned` installed again while button A was held | A stayed held | Not part of the run |
| One sleep of 17 s with waking switched on | Not part of the run | The Xbox button of the Xbox One woke the laptop. Both controllers came back with their names, button map and rumble strength |
| Removal | Only the settings stay | Only the settings and the firmware stay |

The kernel logged no warning in these runs. Not part of them: an update to a newer version or a newer kernel, pairing, a headset, Secure Boot, and waking by the Series S.

## Sleep and waking a real PC, on hardware

2026-12-25 and 26, on a laptop of 2010 with USB 2 ports (EHCI), Fedora 45, kernel 7.2.11, SELinux enforcing, receiver `045e:02fe`, an Xbox One and a Series S controller. Sleep state S3. Module version: ruxone-c 2ab8541, unless a row names another.

| Item | Result |
| --- | --- |
| Sleep with both controllers on | Both switched off before the PC slept |
| Waking switched off, Xbox button of the Xbox One pressed during the sleep | The PC stayed asleep until its clock woke it |
| Waking switched on, Xbox button of the Series S pressed after about 10 s | The PC woke |
| The same twice in a row | Woke both times |
| Waking switched on, Xbox button of the Xbox One pressed (ruxone-c 84bfcd2) | The PC woke after 12 s, both controllers connected again |
| Waking switched on, nothing pressed (ruxone-c 84bfcd2) | The PC stayed asleep until its clock woke it, after 28 s |
| After each wake | Receiver ready without a replug, both controllers connected again with their names, button map and rumble strength |
| A sleep that is called off, and a real one at once | The receiver was still being reset and not armed, so a controller could not have woken the PC; its clock did. Whether a button was pressed was not recorded. A known limit |
| Going back to sleep within seconds of waking by a controller | Once the PC woke again after 2 s, probably because the controller was still calling |

Not tried: waking by two controllers at once, from other sleep states, and a long sleep with waking on.

**If a controller does not wake the PC, try another USB port.** A port that charges a phone while the PC is off may not pass the wake on. The wake switches of USB hubs should stay off: with them on, the test laptop woke by itself.

## Session of 2026-12-26, on hardware (in a VM)

ruxone-c 1522457, kernel 7.2.11, one `045e:02fe`, an Xbox One and a Series S together. Passed: five replugs of the receiver, switching both controllers off and on ten times, five minutes without a touch, switching idle controllers off. In one check a B arrived just before the asked A on the Xbox One, most likely pressed by hand; that is not confirmed. Failed: staying connected without authentication, see [below](#gamepads-that-fail-authentication).

**Headset**, wired, on the Series S, same commit: sound on both sides, clean, also while the controller rumbled and its buttons were pressed; the tester understood their own voice from the microphone; muted, it recorded silence.

**Full versions,** same commit: the status files and `ruxoned` gave the same, firmware 5.23.6.0 on both controllers, hardware 1284.1.1.1 (Xbox One) and 1032.1.1.1 (Series S).

## Xbox One and Series S together on hardware (in a VM)

Run on 2026-12-22 with an Xbox One (`02ea`) and a Series S (`0b12`), both firmware 5.23 and already paired, one `045e:02fe` passed through to an x86_64 Fedora VM (kernel 7.2.11, SELinux off), warm receiver. `ruxoned` was running, without root rights in the later session (13 minutes); input was read from its copies of the gamepads by an SDL 3 program run as the desktop user. The rows marked "2 runs" were done twice in it.

| What | Result |
| --- | --- |
| Connecting | Both associated, authenticated with their own keys, encryption on, an input device, a battery and a Guide light each |
| Input (2 runs) | A on each arrived once, only from the controller it was pressed on |
| Every Xbox One control (1 run) | All buttons, both triggers and both sticks arrived, nothing from the Series S |
| Rumble (2 runs) | An effect for one controller was felt on that one only, both ways |
| Xbox One motors (1 run) | The strong motor alone was felt on the left, the weak one alone on the right |
| One leaves (2 runs) | The Xbox One was switched off through its status file and on again by hand; the Series S never left and its input arrived meanwhile. The same with the roles swapped in an earlier session |
| Unload and load (2 runs) | `rmmod` while both rumbled: both stopped at once, a rumble stop sent to each, both input devices removed. After `insmod` both came back without a button press |
| Receiver replug (2 runs) | Pulled out by hand while both rumbled: both stopped within seconds, both input devices removed. Plugged in again, both came back without a button press |
| Delay of `ruxoned`'s copy (1 run) | Median 0.03 ms, 99 % below 0.05 ms, at most 1.22 ms (872 stick values) |

No kernel warning in any session.

Not covered: pairing the Xbox One, a native host, a real receiver on other kernels.

## Series S controller on hardware (in a VM)

One Series S controller (`045e:0b12`, firmware 5.23), already paired to the receiver, on one `045e:02fe` passed through to a Fedora 45 aarch64 VM (kernel 7.2.11), 2026-12-15, the last five rows 2026-12-18 with a warm receiver; checked with an evdev test tool, a USB capture and the tester's hands. A VM with USB redirection, not a native host; no Wi-Fi monitor.

| Item | Result |
| --- | --- |
| Connect | Associated, authenticated and got an input device without a button press on the receiver |
| Input | Every button, the D-pad, both triggers and both sticks reported under their own name and over the full range, nothing else |
| Rumble | Strong, weak, then both motors felt in that order, each stopping; packets 100/0, 0/100 and 100/100 in the capture |
| Off and on again | A fresh handshake with a new key and a new input device; the old device was removed |
| Off while rumbling | Rumble stop sent before the client was removed; the controller stayed still when switched on again |
| `rmmod` while rumbling | Rumble stop sent, the motors stopped, input device removed, no kernel warning |
| Module loaded again | The controller came back by itself with a new input device |
| Battery | `Discharging`, level `High` on AA batteries, in sysfs and in UPower as a gaming input device; gone when the controller was switched off, back under the same name when it was on again |
| Guide light | Brightness 0 (dark), 6 (dim) and 47 (bright), fast blink and slow blink were followed; input worked while it blinked; back at 20, steady, after switching off and on. Charging blink and ramp were not tried |
| `rmmod` with a dimmed light | The light stayed dim until the controller began to search for the receiver; no kernel warning |
| System power-off | The light went out at once, the controller left 1.1 s after the message, the radio stopped, then the VM went down. At a restart nothing was sent |
| Receiver unplugged while rumbling, then plugged in | The vibration stopped a few seconds after the unplug. The VM reported the disconnect only about 70 s later, when the USB redirection was detached by hand; until then the IN endpoints were retried once a second, then the input device was removed, no oops. After the re-attach the firmware started from a cold receiver and the controller came back by itself |
| Receiver button and another radio address (`radio_address`) | With another address the already paired controller did not connect. The receiver button opened the pairing window, the controller paired with its own pair button, its serial number was read and A arrived. Switched off and on again, it connected without pairing (`paired` 0) |
| Pairing window opened through `pairing` | The controller paired: `paired` 1, window closed |
| Status files | Serial number read (`serial_state` known); ruxone-tools' `surface-check.sh`: 110 passed, 0 failed. After `disconnect` the light went out at once and the controller left 1.6 s later, without the forced removal |
| Rumble settings | Test rumble, then the left and the right trigger alone, as described. A game's rumble at strength 30 was weaker, at 0 off, at 100 back. Trigger rumble only while a trigger was pulled, stronger when pulled further |
| Channel moves, pretended load (`test_busy=60`) | Two moves (165, 157, 161): each accepted and followed, no new association, A arrived afterwards |

## Headset sound on hardware

2026-12-23, `045e:02fe` passed through to a Fedora 45 VM, kernel 7.2.11, ruxone-c of that day, Series S and Xbox One (firmware 5.23) connected together, channel 165. One wired headset with a microphone on the 3.5 mm jack, first of the Series S, then of the Xbox One. The tester listened.

| Item | Result |
| --- | --- |
| Formats | 48 kHz stereo out, 24 kHz mono in, on both controllers |
| Sound out | Left and right on the right side, clean, on both controllers; also through PipeWire 1.6.12 (Series S) |
| Microphone | The tester understood their own recording, on both controllers; muted, it recorded silence (Series S) |
| Volume | Quieter at half the level, confirmed by the headset |
| Mute of the output | **Failed at this commit:** the headset reported itself muted for three seconds and went on playing. The module now sends silence meanwhile; tried again the same day (Series S): silence for the three seconds, then the sound again |
| Both controllers rumbling and sending input while sound played | Sound clean, both rumbled, the button of each arrived; headset on either controller |
| Plug pulled out while sound played | The program ended, the card was gone, the controller stayed connected; a new card and sound after plugging in again |
| Controller switched off while sound played | Card gone; the headset came back with the controller, without touching the plug |
| Module removed while sound played | `rmmod` refused while the card was open; unbound first, it was removed; after loading it again controllers and headset came back by themselves |
| Packets | None dropped or failed, no kernel warning |

Not tried: other headsets, a wireless or USB headset, more than one headset, long playback, a native host.

## Power use on a laptop

2026-12-26, a laptop of 2010 (ThinkPad T410), idle on its battery with the screen on, ruxone-c b33a905: 13.84 W with the receiver in and the driver running, 12.83 W with the receiver pulled out. No controller was connected; one run, and the second figure is rough. **Pull the receiver out when you run on battery and do not need it.**

## Idle controllers

**On hardware** (2026-12-26, 1522457, one minute, an Xbox One and a Series S): controllers left alone went off after 61 to 62 s. The rest is from an x86_64 Fedora VM (kernel 7.2.11) with a simulated receiver, simulated controllers and one-minute times.

| Case | Result |
| --- | --- |
| Nobody uses a controller | Switched off after one minute. One that joined again got the full time |
| Motors run | It stays on, and goes a minute after they stopped, while the other one had gone long before |
| A program plays on the headset | It stays on, and goes a minute after the sound ended, with the headset still plugged in |
| A silent Chatpad; a wheel with a held button | The first goes, the second stays |
| `idle_timeout` written while controllers are on | 0: nobody goes. Back to 1: they go a minute after the change |
| Values above 1440, negative or no number | Refused when written. As a module option: a warning, and the default of 15 minutes |
| The time changed over and over while receivers come and go and the module is unloaded | No kernel warning |
| Through `ruxoned` | The chosen time reaches the module, and again after the module was loaded anew. Without a choice the module's own time is shown |

## Gamepads that fail authentication

**On hardware (2026-12-26, in the VM, `test_auth_fail=1`, 1522457) an Xbox One and a Series S did not stay:** in about 75 s the Xbox One left 5 times and the Series S 4 times, and both came back by themselves. In between their input arrived. Whether the controllers end the link themselves is not known. With normal authentication both worked. No third-party controller was tried, and it is not known whether one that needs this pairs with the receiver, or stays. KUnit cases with a simulated controller cover errors, an answer as version 1, and silence with and without keep-alives: after the third attempt it has an input device, the first message stops the motors, and input, rumble and Guide light work. A late success makes it an ordinary controller with the same input device. Instruments that need authentication, and Chatpads and headsets on such a gamepad, stay off.

In an x86_64 Fedora VM with a simulated receiver, a simulated gamepad that never answered got its input device after 12 s. The first message stopped the motors, a button, rumble and the Guide light worked, no further attempt followed, and the input device went when it left. Simulated controllers with `test_auth_fail=1`: three connected with input devices, a Chatpad on one of them stayed off, and without the option all authenticated as before.
