# Tests without a real controller

Runs of the ruxone-c module with controllers that the module or a test program simulates, on a real or a simulated receiver, and the tests of the packages. **None of them shows that a real controller works.** Those results are in [Compatibility](compatibility.md).

## Receiver transport in a VM

Receiver transport only (no controller yet). Venue: test VM (UTM/QEMU on an Apple Silicon Mac, Fedora 45 aarch64 guest, kernel 7.2.11), one `045e:02fe` passed through over USB redirection; not a native host. Firmware `xone_dongle_02fe.bin` with the SHA-256 the fetcher pins. The receiver had a running firmware at every load unless stated.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0, KUnit 9/9 passed in the guest |
| Bind | Interface 0 of `045e:02fe`, the only receiver in the device table then; no other driver bound to the receiver |
| Register read | `FCE_DMA_ADDR` `0x80000001` at load and `MAC_CSR0` `0x76623000`, the values ruxone-us reads |
| Firmware start, warm receiver | Warm reset to ROM (`FCE_DMA_ADDR` then `0x80000000`), 6 blocks uploaded, started; `FCE_DMA_ADDR` `0x00000001` (bit 0, running) |
| Firmware start, cold receiver | Passed once: the tester unplugged the receiver while loaded (clean disconnect), plugged it in after more than 10 s, and the firmware started on the cold path (transport-only build) |
| Current firmware start | The start as it is now (ROM wait until the running bit clears, no fixed waits after the start, a failed start reset to ROM) ran with the radio build on a warm receiver: `0x80000000` after the reset, started, `Q_SELECT` done in 2 ms; and on a cold one after a receiver replug, see [Series S](compatibility.md#series-s-controller-on-hardware-in-a-vm) |
| Warm restart | Unload and reload three times in a row without replug: each load restarted the firmware the same way |
| Bulk IN | 4 URBs each on `0x84` and `0x85`, pending through 20 s holds; every submitted URB completed by unload (USB capture) |
| IN recovery | With `test_in_error=1` and `=2`: all 8 URBs parked and resubmitted; for a stall both halts cleared first. The slower retries after 50 errors in a row are not exercised |
| MCU command | Numbered `FUN_SET_OP` (`Q_SELECT`) answered "done" on `0x85` within 3 ms |
| Unload | Clean: no kernel warning or oops, all URBs released |
| Detach while loaded | Virtual detach and re-attach through the VM host (not a physical unplug): clean disconnect, then the re-enumerated receiver was bound and started again |
| Missing firmware | Then: probe failed with `ENOENT`. Now the receiver stays bound, see [status files](#receiver-status-files-in-a-vm-no-controller) |

## Radio and clients in a VM

Same venue, warm receiver at every load (firmware running from an earlier load). No controller was switched on and no Wi-Fi monitor was available, so nothing here shows a beacon on air or a controller connecting.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0, KUnit 25/25 (protocol and radio helpers) in the guest |
| Radio set-up | Chip id `0x7613`; every MCU command answered "done" on the first try: 38 with the survey (2.4–3.4 s), 37 with a fixed channel (about 1.4 s); slowest answer 40–42 ms |
| Survey | Channel 165 chosen at under 1 % busy in every run; the alternatives were the next quiet upper-band channels |
| Fixed channel | `channel=165` three loads in a row without replug, and `channel=36`; `channel=14` refused at probe |
| Read-back | Address and BSSID registers match; `BEACON_TIME_CFG` `0x001f0640`, `MAC_SYS_CTRL` `0xc`, receive filter `0x17f17`, `BCN_OFFSET` `0x0000c000 0x38302820 0x58504840 0x78706860` |
| Beacon counter | 10–11 per 1024 ms at ready and again just before unload (TSF running at 1 µs/µs); 0 per 1024 ms after the beacon timer is stopped. Read as the MAC's beacon count (assumed register meaning); not an on-air check |
| Pairing and clients (synthetic) | With `test_events=1`: button → pairing on for 60 s; association → client 1 added and response sent; repeat → removed and added again; second controller → client 2; request for another network ignored; disassociation and "client lost" → removed; loss for an empty slot ignored; window ended after 60 s; pair request → response sent, pairing off. Every command answered "done" |
| Unload with clients | Two clients and pairing on at `rmmod`: both removed, pairing off, LED off, beacon stopped, all URBs released |
| IN recovery | With the radio running, `test_in_error=1` and `=2` as above; beacon still counted afterwards |
| Detach while loaded | Virtual detach during radio set-up: probe ended with `ENODEV`, all URBs released, re-attached receiver set up again. Virtual detach with pairing on and two clients: clean disconnect without I/O, re-probe, then a clean unload |

## GIP and authentication in a VM

Same venue, warm receiver. No controller was switched on: the controller was the simulated one of `test_gip=1`, and its frames entered the receive path inside the module. The host's GIP frames went to the receiver on bulk OUT (USB capture) and on air to no one. Nothing here shows a real controller authenticating or encrypted traffic on air.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0; KUnit 36/36 (protocol 10, radio and frames 16, GIP 6, authentication 4) in the guest |
| Crypto self-test | Passed at every load (5–7 ms) |
| Handshake (simulated) | Association of the test address, announce `045e:0b12`, identify reply 291 bytes in three chunks, POWER and LED, authentication attempt 1, link key installed about 60 ms after the announce; both sides derived the same key; encryption request answered with `70 10 00 00` and later host frames sent with the protected bit |
| Frames on bulk OUT | Host GIP frames as QoS data from the DS (frame control `0x0288`, duration 144) in MCU command 0 messages; the AUTH `01 00` once (USB capture) |
| With `test_events=1` | Both scripts in one load, the simulated controller after the synthetic events: all event paths as before, then the handshake as above |
| Unload | The client removed at unbind, its frame count logged, no kernel warning or oops, all URBs released |

## Input device and rumble in a VM

Same venue, warm receiver, the simulated controller of `test_gip=1` (no controller switched on). Its input reports entered the receive path inside the module; its rumble packets went to the receiver on bulk OUT (USB capture) and on air to no one. Checked from user space with an evdev test tool in the guest. Nothing here shows a real controller's buttons, axes, rumble or removal.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0; KUnit 41/41 (protocol 10, radio and frames 16, GIP 7, authentication 4, gamepad 4) in the guest. The gamepad suite checks every input and rumble case of the shared protocol fixtures; a changed fixture byte failed it |
| Input device | Registered right after the link key: `Microsoft Xbox Controller`, bus `0x0006`, `045e:0b12`, version `0x0517`, phys `usb-…/client1`; Share key present; force feedback with `FF_RUMBLE` |
| Input (simulated) | The tool's ten expected event frames arrived in order: A, every button, D-pad both diagonals, both triggers at 1023, stick corners, Share, rest, Guide down and up |
| Rumble (simulated) | Strong, then weak on top, then each stopped: the simulated controller got 100/0, 100/50, 0/50, 0/0; four rumble packets `09 00 … 00 0f 00 00 L R ff 00 eb` on bulk OUT with the protected bit (USB capture). Before unchanged levels were skipped, the memoryless helper's repeated plays gave six |
| Removal | The input device went away when the simulated controller left; with the controller still connected at `rmmod`, it was removed at unbind (two loads in a row, together with `test_events=1`). No kernel warning or oops |
| Announce after the key | Ignored and counted (KUnit); before the key install a new announce still starts over (KUnit) |

## Two controllers, leave and join again, unload in a VM

Same venue, warm receiver, the two simulated controllers of `test_gip=2` (no controller switched on), checked from user space with an evdev test tool in the guest. Nothing here shows a real controller, motors felt stopping or a physical replug.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0; KUnit 43/43 (adds the simulation's leave moments and the "motors may run" rule) |
| Two pads | Both authenticated with their own keys, two input devices (`client1`, `client2`); each pad's input script appeared only on its own device while the other stayed silent |
| Leave with motors running | Pad A left while its last packet ran both motors: `rumble stop sent as it left` before `client 1 left (lost): removed`; its device went away |
| Join again | Pad A associated again into the same slot: new handshake, keys agree, a new input device; its script and rumble worked, it stayed |
| Unload with both connected | Each pad got `0/0` at unbind (also with one rumbling endlessly at 25/25), both devices removed, `rmmod` 0, no kernel warning; 13 rumble packets in the USB capture of the full sequence |
| Repeated loads | Three load and unload cycles in a row, both pads joined each time, two stops and two devices removed at each unbind |
| Virtual unplug | Receiver detached from the guest with both pads up: `rumble stop at unbind not sent (receiver gone)`, both devices removed, no oops; on re-attach a new probe (warm), both pads back; `rmmod` 0 with both connected |
| Regression | `test_gip=1` together with `test_events=1`: the single-pad evdev check passed and the synthetic event script ran as before |

## Battery in a VM

Same venue, warm receiver, the two simulated controllers of `test_gip=2` (no controller switched on). They report a standard battery at level high and, at the end of their input script, a rechargeable one at level normal, charging. Nothing here shows a real controller's battery.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0; KUnit 46/46 (adds the STATUS decoder and the shared STATUS fixtures) |
| Battery device | `ruxone_c-rx0gip1-battery` and `ruxone_c-rx0gip2-battery`, type Battery, scope Device: Discharging, High, health Good, present, from the STATUS message before authentication |
| Change | The first controller's battery went to Charging, Normal with a `change` uevent; the second one's stayed as it was |
| Leave and join again | The battery went away with the input device and came back with the first values |
| UPower 1.91.5 | Both listed as gaming input devices with their level |
| Unload | Three loads and unloads in a row while sysfs was read in a loop: batteries removed, no kernel warning |
| Virtual unplug, and unbind and bind through sysfs | Batteries removed (the unplug while sysfs was read in a loop); after the receiver was bound again both came back under the same names |

## Guide light in a VM

Same venue, warm receiver, the two simulated controllers of `test_gip=2`, which log every LED message they get. Nothing here shows a real controller's light.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0; KUnit 49/49 (adds the light's timer, its packets from the shared fixtures, and a message to the simulated controller) |
| LED device | `ruxone_c-rx0gip1:white:status` and `ruxone_c-rx0gip2:white:status`, maximum 47, at brightness 20 and mode `solid` after connecting |
| Brightness and modes | Every brightness and mode written to the first LED reached its controller with the right values and read back the same; unknown modes refused; the second controller got nothing |
| Many changes | 200 quick brightness writes became 2 messages, the last one right; a `timer` trigger at 5 ms on and off became 23 messages in 2 s; writing a mode ended the trigger, also while the trigger's delays were being written (1500 of 1500 times) |
| Leave and join again | The LED went away with the input device and came back at 20, `solid` |
| Unload | 20 loads and unloads in two runs while LED triggers and modes were written without pause: no kernel warning |
| Virtual unplug | The VM's USB detach during the same writes: LEDs removed, both back under the same names after the re-attach, no kernel warning |

## System power-off in a VM

Same venue, warm receiver; the VM itself was shut down with the module loaded, its serial console recorded. Of the two simulated controllers (`test_gip=2`) the first leaves when told to switch off, the second ignores it. Nothing here shows a real controller switching off.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0; KUnit 51/51 (adds the retries and the time limit, and the message against the shared fixture) |
| Power-off and halt | Both controllers got the power-off message; the first left at once, the second was dropped after 3 s; their devices were removed, the radio stopped, then the VM went down |
| Power-off without controllers | Radio stopped, no delay |
| Restart | No power-off message, no delay |
| Power-off during the handshake | Both got the message before they were authenticated; no further handshake step and no input device after it |
| Power-off during the start of the receiver, 1.5 and 3 s after the module was loaded | The start gave up, the receiver was reset, no delay |
| Power-off with the pairing window open (opened by a test event) | Radio stopped, no delay; the receiver's light was not watched |
| Receiver detached while the controllers switched off | Noticed within a second; the module unbound and the shutdown went on, no kernel warning |

## Channel moves and several receivers in a VM

Same VM and kernel; the one real receiver beside up to four simulated ones (USB/IP devices that answer register, firmware and MCU requests as far as the module needs), each with two simulated controllers (`test_gip=2`). The simulated controllers accept every move. Nothing here shows a real controller following a move, a move caused by real interference, or two real receivers.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0, KUnit 71/71 passed in the guest |
| Pretended load on four receivers (`test_busy=60`), 150 s | 20 moves, 40 of 40 controllers followed, none lost; never two of the four on one channel; after the run there was a moment when no simulated one advertised another's channel (while they move, a list can be outdated for a few seconds) |
| `channel=36` on three receivers with the pretended load, 40 s | No move |
| Pairing window opened with one simulated receiver's button, pretended load | It stayed on its channel while the window was open; the other moved on |
| Five receivers when the module is loaded | Five different channels, each simulated one's beacon with its own address, every controller authenticated and with an input device |
| Another receiver starts or leaves, no controller connected | The alternates in the beacon dropped its channel, and had it again afterwards |
| One of four unplugged with its controllers connected, then plugged in again | The others kept their input devices; the returned one took a free channel |
| One whose firmware does not start and one that answers no command | In `error`, the others up; after plugging them in again all were up on different channels |
| `radio_address` for one of two | That address in its registers and beacon, the other's unchanged; no address in the kernel log; the parameter file is readable by root only. The other's address given on purpose: warning. Seven kinds of wrong entries: `error`, the reason but no address in the log |
| Ten loads, each unloaded 0 to 18 s after it was complete, 16 replugs, then all pulled at once | Clean, no kernel warning |

## Controller models, eight at once (no controller)

Same VM and the real `045e:02fe`, 2026-12-16; eight simulated controllers that join at the same time: `test_gip=8 test_pads=one,elite,elite2-fw4,elite2-fw5.7,elite2,adaptive,series-s,series-s`. Their reports have the layouts that xone and xpad read; no recording of a real Elite or Adaptive Controller was available. For slots 3 to 8 only the association response goes on air. Nothing here shows a real controller of these models, or that the receiver serves more than one real one.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0, KUnit 74/74 passed in the guest |
| Join together | All eight authenticated, each with its own input device, product ID and version |
| Capabilities | Four paddles and the profile axis on the Elite models, the profile axis on the Adaptive Controller, Share on the Series S, none of these on the Xbox One. The Elite and Adaptive identify replies are made up, so a real one may list more |
| Each one's input script, one controller after another | All buttons, then each paddle by its own code and each other profile, on that controller's device only. A paddle that the Elite Series 1 has mapped onto a button is that button only. With another profile the Elite Series 2 paddles are released; the Elite Series 1 keeps reporting them |
| All eight send their scripts together, started 10 ms apart | Every script complete, each on its own device |
| Rumble on each input device | Reached that controller only |
| The first leaves with its motors running and joins again | Same model again; the other seven kept their input devices |
| Pretended load (`test_busy=60`), 100 s | Two channel moves, all eight followed both |
| Unload | About 3 s, all input devices gone, no kernel warning |

## Receiver models (no hardware)

The module binds `045e:02fe`, `02e6`, `02f9` and `091e` and loads `xone_dongle_<pid>.bin` for each. xone treats the four alike apart from the firmware, so everything else is what the `02fe` needs; nobody has tried this module on one of the other three. That they too have their endpoints on interface 0 is an assumption. Checked on 2026-12-16 with one simulated receiver per product ID in the same VM and made-up firmware files with the segment sizes of the real ones, which the simulation does not run.

| Item | Result |
| --- | --- |
| Module information | Device table with the four products, interface 0 only, and the four firmware files; `supported_products` lists the same |
| All four at once | Each uploaded its own file, with a simulated controller authenticated on each |
| The file of one missing | That one waited in `no-firmware` and named its own file, the others were up; `ready` by itself once the file was there |
| Another product ID added through `new_id` | Refused with a message; a supported one added that way still got its file |

## Receiver status files in a VM (no controller)

Same VM and receiver, 2026-12-16; the files under `/sys/class/ruxone_c` and their uevents, checked with ruxone-tools' `surface-check.sh`. "Unplug" is a detach of the USB redirection, not a physical one.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0, KUnit 85/85 passed in the guest |
| Firmware file missing | Bound, `no-firmware` with a reason; `restart` without the file ends in `no-firmware` again |
| File installed, then `restart` | `ready` about 4 s later without a replug; `firmware_sha256` equals the file's digest |
| File installed, no `restart` | Found by itself, then `ready` after 7.5 s |
| File cut short | `no-firmware`, "firmware file damaged"; `ready` after the right file was back |
| Start made to fail twice (test parameter) | `error` with a reason, then `ready` by itself after the waits of 5 s and 10 s; also at once with `restart`, written before or during an automatic attempt |
| Unsupported `channel` parameter | Bound, `error` with the reason, no further attempts |
| `rmmod` at ten points of a start, unbind and bind four times | Each unload took up to 2.5 s; `ready` after the last bind; no kernel warning |
| Unplugged during a start and while waiting for the firmware | Device removed; a new one after plugging in, `ready` |
| Channel moves with two simulated controllers | `channel` follows |

## Pairing window and controller status files in a VM (no controller)

Same VM and receiver, 2026-12-16, kernel 7.2.11; two simulated controllers (`test_gip=2`), of which the first leaves when told to switch off and joins again, the second ignores it. Nothing here shows a real controller pairing or switching off.

| Item | Result |
| --- | --- |
| `pairing` | `EAGAIN` before `ready`; opened, started anew, closed and run out, `pairing_ends` fitting each time; wrong values refused; one uevent per change |
| Controller files | `surface-check.sh`: 0 failures without and with two controllers; `state` was `connecting` right after joining and `connected` in the end, the uevents named what changed |
| Device tree | Input device, battery and Guide light are children of their controller's device, that of its receiver's; UPower still lists both batteries as gaming input devices |
| `disconnect` of the first | Left at once, joined again as a new device, `paired` 0; the second was not affected |
| The same with the pairing window open | Joined again with `paired` 1, and the window closed |
| `disconnect` of the second, written twice | Dropped after about 3 s; the first was not affected |
| `disconnect` of both right after a channel move | The first left and joined again, the second was dropped later |
| Unload, unbind and bind, and a virtual unplug while the files were read and written without pause | Devices removed each time, `ready` after the last bind, no kernel warning |

## Serial number and rumble settings in a VM (no controller)

Same VM and receiver, 2026-12-16, kernel 7.2.11; two simulated controllers (`test_gip=2`), of which the first tells a serial number and the second refuses. The levels are those the simulated controllers got. Nothing here shows what a motor does or a real controller's serial number.

| Item | Result |
| --- | --- |
| Serial number | First controller `known`, second `none`, both right after encryption was enabled; `serial` readable by root only and absent from the kernel log and the uevents |
| Wrong values | Refused for all four rumble files; `surface-check.sh`: 0 failures |
| `test_rumble` | Both main motors at 50 for about 0.6 s, also over a game's rumble and at any `rumble_strength`; a game's next change ended it |
| `rumble_triggers` | The levels and times asked for; a second write replaced the first, `0 0` stopped; a game's main motors went on |
| `rumble_strength` while a game's rumble played | Followed at once: 100 and 49 became 30 and 15, 0 and 0, 1 and 1 at 1 % |
| `trigger_rumble` | With one trigger half and one fully pulled the trigger motors got half and all of the stronger main motor's level; turned off and on while the rumble played |
| About 2300 changes by a game and both files in 2 s | No failed packet, the last state was a stop |
| Controller switched off, and module unloaded, with the trigger motors running | Rumble stop sent first, no kernel warning |

## Suspend in a VM (no controller)

Same VM, receiver and kernel, 2026-12-16, with the suspend test modes of the kernel (`/sys/power/pm_test`): the devices are suspended and resumed, but the VM does not sleep. Two simulated controllers, of which the second ignores the power-off. The receiver shows no remote wakeup behind this VM's USB redirection, so it was armed with `test_wake=1`. A real PC: [Sleep and waking a real PC](compatibility.md#sleep-and-waking-a-real-pc-on-hardware).

| Item | Result |
| --- | --- |
| Suspend and hibernation up to the devices | Both controllers switched off (the second dropped after 3 s), the driver unbound and bound again, `ready` about 4 s after the resume, both controllers connected again |
| The same with the receiver armed | Every command answered by the firmware; the receiver came back the same way |
| Called off before the devices' turn | Not armed: the receiver went on beaconing and a controller connected about 1 s later. Armed, with the pairing window open: window closed, the receiver was reset and `ready` after about 6 s |
| Suspend at six moments during and right after a start | `ready` again each time, no kernel warning |
| Suspend while a channel move was announced, three times | The move was made first, then the controllers were switched off and the receiver was armed on the new channel |
| Three simulated receivers, called off, with and without arming | All controllers off within 5 s each, then every receiver ready again on its own channel |
| Receiver detached while its controllers were switched off for a suspend | The unbind did not wait for the controllers, the suspend went on, no kernel warning |

## Accessories plugged into a controller (no hardware)

Same VM, receiver and kernel, 2026-12-16; `test_gip=4 test_pads=one+headset,series-s+chatpad,elite2+headset,series-s`. Chatpad and headset have sections of their own below. The simulated ones send made-up announces and class names from xone; no real one was tried with this module.

| Item | Result |
| --- | --- |
| Four controllers, three with something plugged in | All authenticated, each accessory recognised as what it is, none reported for the fourth |
| Unplugged and plugged in again | Detached, then attached again; the controller went on |
| Controller left and joined again | Its headset was recognised again |

## Chatpad (no hardware)

Same VM, receiver and kernel, 2026-12-16; `test_gip=2 test_pads=series-s+chatpad,one+headset`. The simulated Chatpad describes a plain boot keyboard; a real one's descriptor and keys were never seen with this module.

Since then a Chatpad types only once it is [switched on for its controller](../README.md#chatpad), so repeat this with that.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0, KUnit 101/101 passed in the guest |
| Keyboard | A HID keyboard and a Guide button device, both "Microsoft Xbox Chatpad", below the controller, registered after the link was encrypted |
| Typing | Shift+A and the Guide button arrived, each pressed and released |
| A key and an unplug in unprotected frames, sent before each key | No effect |
| Unplugged with a key held | Key released, both devices gone; new ones after plugging in again |
| Controller switched off; module unloaded with the keyboard there | Keyboard gone, no kernel warning |

## Headset sound (no hardware)

Same VM, receiver and kernel, 2026-12-16; `test_gip=4 test_pads=one+headset,series-s+headset,one+headset,headset`: three on a controller's jack, the fourth paired itself. The simulated headsets list the formats and volume of a wired headset seen with the userspace driver, and their microphone returns what they are sent. For a real one see [Headset sound](compatibility.md#headset-sound-on-hardware). The frames for the first two slots went on air, to nobody.

| Item | Result |
| --- | --- |
| Build | `W=1` 0 warnings, `checkpatch --strict` 0/0/0, KUnit 111/111 passed in the guest |
| Cards | One per headset below its controller's device; two in 48 kHz stereo, the other two in 24 kHz mono, as the receiver carries only two in stereo |
| Played and recorded on all four at once | Every sample recorded as played; also with periods of 384 frames and of odd sizes |
| On air | No packet dropped or failed with two stereo streams; the receiver went on answering |
| Recording while the headset sends nothing | Silence, no error |
| Volume and mute | Set through the mixer, reported back by the headset; a hundred changes in a row ended at the last one |
| Unplugged, or controller gone, while playing and recording | Both programs ended with an error; a new card after plugging in or joining again |
| Receiver unbound while all played | Done in about 3 s, all cards gone, the module could be removed, no kernel warning |

## Key tables at the start (no hardware)

A simulated receiver in an x86_64 Fedora VM (kernel 7.2.11), whose key memory held random values before every start. With a real receiver five replugs passed ([session of 2026-12-26](compatibility.md#session-of-2026-12-26-on-hardware-in-a-vm)); how much longer the start takes was not logged. Whether the fault goes away there is not known.

| Case | Result |
| --- | --- |
| Cold start, module loaded again, started again after an error, five replugs, and a sleep that was called off with the receiver already prepared for waking the PC | Every slot's attributes, IVs and keys and the shared keys were zero before the beacon started. Two simulated controllers authenticated |
| A write to the tables gets no answer | The start fails, no beacon; the next attempt clears all of them and succeeds |
| All starts together | The attributes were never read back: reading them right after a cold start once made a receiver leave the bus |

## Receiver start (no hardware)

A simulated receiver in the same VM whose firmware ran 0.7 s after its start, and a simulated controller that asked to join every 0.2 s from the first beacon on; cold start, module loaded again, and a replug. **No warm reboot of a PC was tried, which is where xone saw a receiver leave the bus after a pause.**

| Case | Result |
| --- | --- |
| USB traffic while the firmware starts | Never more than 12 ms without any |
| When the controller was answered | 1.2 s after the first beacon, all earlier requests got no answer |
| Unplugged while the firmware starts | The receiver was gone from the system within 0.1 s; a new plug started normally |

## Wireless headsets that fail authentication (no hardware)

**Hardware-unverified:** no such headset was tried, so it is not known whether one plays without authentication, or stops sending its microphone when muted. KUnit cases with a simulated headset paired to the receiver: every handshake fails, it starts to play in the clear after the third, its microphone is muted and its samples are dropped, also when a program or the headset turns it on. One of the four models that need authentication stays off. It waits until the last handshake has stood still for 3 s, and one that still succeeds then has its microphone.

In an x86_64 Fedora VM (kernel 7.2.11) with a simulated receiver, a simulated headset that never answered got its sound card 12 s after it joined. The card played and could not record, and had no microphone controls. The headset was told that its microphone is off when the card came and again after a volume change; everything it got was in the clear, and none of its samples were counted. One that kept its microphone on whatever it was told heard this at most three times. A model that needs authentication stayed silent and was shown as failed. The card went when the headset left.

## Full versions of a controller (no hardware)

In an x86_64 Fedora VM (kernel 7.2.11) with a simulated receiver, a simulated controller's status files showed firmware 5.23.6.0 and hardware 5.1.7.0, and `ruxoned` showed the same on D-Bus. For real ones see [Compatibility](compatibility.md#session-of-2026-12-26-on-hardware-in-a-vm).

## Receive buffers without memory (no hardware)

In an x86_64 Fedora VM (kernel 7.2.11) with a simulated receiver, on 2026-12-24, with a test build of the module whose buffer allocation fails: the state was `error` with "out of memory", the module could be unloaded in that state, and once the allocation worked a later try became `ready`. **A PC that is really short of memory was not tried.**

## A receiver without beacons (no hardware)

In an x86_64 Fedora VM (kernel 7.2.11) with a simulated `045e:02fe`, on 2026-12-24. **Not tried with a real receiver:** the state was seen on one once, and only unplugging helped there, so it is not known whether the port reset does.

| Simulated receiver | Result |
| --- | --- |
| Sends beacons | One start, no port reset, a controller joins |
| No beacons until its port is reset | `starting`, one port reset, second start `ready`, a controller joins, no error shown |
| Never any beacons | One port reset, second start `ready` with a warning in `state_detail` and the log; it goes when a controller joins and does not come back. Unbound and bound again within ten minutes: no second reset. No warning after a replug |
| Never any beacons, as `045e:02f9` | A warning in the log, `ready`, no port reset |
| Unloaded or unplugged in the middle of it | Done within 2.2 s, no kernel warning |

## Silent controllers (no hardware)

The same VM with a simulated receiver and simulated controllers. **No real controller stayed silent yet.** That automatic channel moves work again once a silent one is gone was not tried.

| Case | Result |
| --- | --- |
| Says nothing after it joined | Removed after 30 s, also as the last one. The light goes off only with the last one |
| Says one thing after 28.5 s and never authenticates | It stays (watched for 70 s) |
| Another one joins right after the removal | It gets another slot. After a second the old slot is used again |
| The receiver reports the removed one as lost, and its frames arrive in a slot that is now someone else's | Nobody is removed. The frames do not count for the new one, which goes after its own 30 s |
| Module unloaded with a silent controller | No kernel warning |
| Simulated guitar and drums without authentication, and a gamepad | All stay (watched for 40 s) |

## Rock Band 4 instruments, arcade sticks and wheels (no hardware)

All are **hardware-unverified** on every receiver: no real one was used. Start, layouts and input codes of the instruments follow xone, those of sticks and wheels the proposed `xbox_gip` series. No source shows a stick or wheel that connects to Microsoft's receiver: those known use a cable or their own USB receiver, which this module does not serve. Wheels have **no force feedback**.

Checked on 2026-12-22 on Fedora in a VM (x86_64, kernel 7.2.11) with a simulated receiver and `test_gip=6 test_pads=stick,wheel,stratocaster,jaguar,drums,series-s`. The simulated devices have the same source for their layouts as the driver.

| Case | Result |
| --- | --- |
| Names | Each with one input device and one battery of its own name |
| Controls | The keys, axes and ranges listed in [architecture.md](architecture.md#input-devices-and-rumble), several held at once on each |
| Force feedback and Guide light | On the Series S beside them only; the rumble tests sent the others nothing |
| Start | Jaguar, stick and wheel authenticated and encrypted; Stratocaster and drums without |
| Stick switched off and on again, receiver replugged | The input device went and a new one came |
| Module unloaded with all connected, then loaded three times and unloaded at different moments | No input device left, no kernel warning |

Only KUnit tests cover a stick that answers late or never, a wheel that does not answer, and TrueForce and T128X wheels.

To check a physical one, pair it and select it in `evtest`. Check presses and releases of every control, several at once, and switch it off and on again. None should advertise force feedback.

- Guitars: strum bar on `ABS_HAT0Y`, both rows of five frets on `BTN_TRIGGER_HAPPY1` through `10`, whammy on `ABS_Y`, tilt on `ABS_Z`, the Stratocaster's slider on `ABS_X`.
- Drums: A, B, X, Y, both pedals on `BTN_TRIGGER_HAPPY1` and `2`, the red, yellow, blue and green pads on `3` through `6`, the yellow, blue and green cymbals on `7` through `9`.
- Stick: the lever on `ABS_HAT0X` and `ABS_HAT0Y`, an analogue one also on `ABS_X` and `ABS_Y`, and every button.
- Wheel: steering on `ABS_WHEEL`, pedals on `ABS_GAS` and `ABS_BRAKE`, clutch, handbrake and gear on the axis codes 11, 12 and 13, paddles on `BTN_TL` and `BTN_TR`. Unplug the pedals while one is pressed.

## Packaging in containers (no module loaded)

The installer, DKMS and the package drafts in x86-64 containers, 2026-12-22. A container shares the host's kernel, so the module was built and installed for the distribution's kernel but never loaded. Nothing here shows that it loads by itself, gets the receiver before `mt76x2u` or works on a real system.

| Item | Result |
| --- | --- |
| Install and remove with `scripts/install.sh` and `scripts/uninstall.sh` | Arch (7.3.9 and `linux-lts` 6.18.70), Fedora 45 and 44 (7.3.10), Ubuntu 26.10 (7.3.0-23) and 26.04 (7.0.0-56), Debian testing (7.3.9), openSUSE Tumbleweed (7.3.9): built, installed, removed without leftovers |
| Kernels that are too old | Debian 13 (6.12.122), openSUSE Leap 16.0 (6.12.0), Fedora 44's first kernel (6.19.10): refused with a message, nothing changed |
| Load order | `modprobe --dry-run mt76x2u` lists ruxone-c first |
| Update to a newer version, failed build of a newer version (trial build or DKMS) | Replaced; the old version stayed installed |
| Arch package | Built for the kernels present, and by the DKMS hook for a kernel installed later; removed without leftovers. The firmware package was a stand-in |
| Debian package on Ubuntu 26.10 | Installed unattended, with no and with yes to the licence question (the download was a stub), purged |
| Debian package built on Debian testing, on Ubuntu 26.04 (7.0.0-56) | Installed unattended, module built by DKMS, purged without leftovers (2026-12-23) |

## Packaging in a VM (simulated receiver)

Checked on 2026-12-23 in x86-64 VMs with a simulated receiver that is there from the start of the system. **No real receiver was used.** The installer was changed once more afterwards, so that a failed update keeps the installed version; that was checked in a Fedora 45 container.

| Item | Result |
| --- | --- |
| Source install on Fedora 45 (7.2.11), restart | ruxone-c loads by itself and has the receiver before `mt76x2u`, also after a replug with both loaded and when `mt76x2u` is loaded first (that loads ruxone-c before it) |
| Kernel update to 7.3.10 | DKMS built the module during the update; receiver ready after the restart |
| Beside a source install of ruxone-us | ruxone-us steps back, also after a restart |
| Removal while loaded | Unloaded, nothing left; ruxone-us then takes the receiver |
| Arch package on a clean system (7.3.9) with the firmware package from the AUR | Built, receiver ready after the restart, removed without leftovers |

Not tested: Secure Boot, a real PC.
