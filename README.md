# Regression

English | [简体中文](README.zh-CN.md)

[![License: BSD-3-Clause](https://img.shields.io/badge/license-BSD--3--Clause-blue.svg)](LICENSE)
![macOS 15 and 26, x86_64](https://img.shields.io/badge/macOS-15%20%7C%2026%20x86__64-lightgrey.svg)
![Lilu plugin](https://img.shields.io/badge/Lilu-plugin-orange.svg)
![Status: experimental](https://img.shields.io/badge/status-experimental-yellow.svg)

**Regression** is a Lilu plugin that fixes two sleep/wake problems of an Intel NUC8i5BEK running macOS 15 or 26,
inside the kernel:

- **HPD module** — the HDMI output (driven through the onboard LSPCON) sometimes stays black after wake. While the
  monitor wakes up it briefly drops HDMI HPD; Apple's framebuffer driver mistakes the monitor coming back for a
  removal, or disconnects it first and then never gets another event to reconnect. The module adds the missing
  reconnect, link recovery or probe in exactly those cases.
- **Keyboard module** — after every wake it checks all USB keyboards. A keyboard that still answers GET_DESCRIPTOR
  but STALLs GET_STATUS is re-enumerated (a software unplug/replug) and verified. Healthy keyboards are left alone.

Both modules only act on wake and hot-plug events; no menu-bar helper or other background process is needed.
Nothing on disk is patched: two framebuffer functions are hooked at run time through Lilu.

> [!WARNING]
> Experimental kernel extension, developed and tested on one machine. The HPD module depends on private
> structures of two specific framebuffer driver builds. Keep a known-good EFI on a USB stick before you try it.

## Contents

- [Scope](#scope)
- [Install](#install)
- [Configuration](#configuration)
- [Boot arguments](#boot-arguments)
- [Pre-sleep reset](#pre-sleep-reset-experimental-off-by-default)
- [Status](#status)
- [Self tests](#self-tests)
- [Build from source](#build-from-source)
- [Checks](#checks)
- [Tested configuration](#tested-configuration)
- [Limitations](#limitations)
- [Repository layout](#repository-layout)
- [Contributing](#contributing)
- [Credits](#credits)
- [License](#license)

How it works, the reverse-engineering results and the test record are in [docs/DESIGN.md](docs/DESIGN.md).

## Scope

- **The HPD module hard-codes private structure offsets of AppleIntelCFLGraphicsFramebuffer 23.0.7
  (macOS 15.8.3 / 24H241) and 24.0.5 (macOS 26.7.5 / 25G450).** At load time it reads the driver's LC_UUID and compares it with a whitelist; if the
  driver is not listed, the HPD module switches itself off (the keyboard module keeps working). For another macOS
  build, verify the offsets with `tools/spancheck.py` first, then add the new UUID and scan lengths to `kVerifiedFbs` in
  `Regression/kern_regression.cpp`.
- The HPD module only targets the path iGPU → onboard LSPCON → HDMI (port 1 on the NUC8, `HPDPortMask` 0x2 by
  default). DisplayPort over USB-C / Thunderbolt does not go through the LSPCON and does not need it.
- The keyboard module is not tied to this machine; it only uses public IOUSBHostFamily interfaces. Most of its
  testing was done on macOS 15; on macOS 26 there is one recorded recovery of a frozen keyboard so far.
- Loads on macOS 15 and 26 (Darwin 24 and 25). macOS 26.7.5 has had only a first hardware test so far.

## Install

1. Back up your EFI.
2. Download `Regression-x.y.z-RELEASE.zip` from [Releases](../../releases), or [build it](#build-from-source).
3. Put `Regression.kext` into `EFI/OC/Kexts/`.
4. Add it to `Kernel → Add` after Lilu and WhateverGreen (ready-made entry:
   [examples/Kernel-Add-snippet.plist](examples/Kernel-Add-snippet.plist)):

| Key | Value |
|---|---|
| BundlePath | `Regression.kext` |
| ExecutablePath | `Contents/MacOS/Regression` |
| PlistPath | `Contents/Info.plist` |
| MinKernel / MaxKernel | `24.0.0` / `25.99.99` |
| Arch | `x86_64` |
| Enabled | `true` |

5. Reboot.

Requirements: Lilu ≥ 1.7.2; IOUSBHostFamily 1.2 (part of macOS). Disable everything with `-regressionoff`. Test from
a USB stick first and move it to the internal ESP only when it behaves.

## Configuration

Info.plist → `IOKitPersonalities` → `org.lands.Regression`:

| Key | Default | Meaning |
|---|---|---|
| `HPDPortMask` | 2 | Ports handled by the HPD module (bit mask, low 4 bits); 0 turns the HPD fixes off |
| `KeyboardWakeDelayMs` | 3000 | First check after wake, 500–20000 |
| `KeyboardRecheckDelayMs` | 12000 | Second check after wake, at least 1000 after the first, at most 60000; 0 = none |
| `KeyboardExtraDevices` | empty | Extra devices to check (need not have a keyboard interface): `[{idVendor, idProduct}]`, decimal, up to 8 |
| `KeyboardSleepResetDevices` | 0b05:1951 | Models known to freeze, used by the pre-sleep reset in mode 1; same format, up to 8. Does nothing while the mode is 0 |

At most 16 devices are checked per pass.

## Boot arguments

| Argument | Effect |
|---|---|
| `-regressionoff` | Disable the whole kext |
| `-regressiondbg` | More HPD log lines |
| `-reghpdoff` | Disable the HPD module only |
| `-reghpdforce` | Enable the HPD module even if the framebuffer driver is not whitelisted (offsets must still verify; for checking a new macOS build only) |
| `-regkboff` | Disable the keyboard module only |
| `regkbsleep=N` | Pre-sleep keyboard reset: 0 = off (default), 1 = keyboards known to freeze, 2 = all keyboards; any other value is ignored and logged |

## Pre-sleep reset (experimental, off by default)

A keyboard that freezes *during* sleep cannot wake the machine, and the repair after wake comes too late for that. With
this option the target keyboards are re-enumerated just before the system goes to sleep, so that they enter sleep
freshly connected. Whether this prevents the freeze is still being tested.

```sh
sudo sysctl debug.regression_kb_sleep=1   # until the next reboot; 0 turns it off again
```

To keep it on, add `regkbsleep=1` to the boot-args. Mode 1 covers the models in `KeyboardSleepResetDevices` and any
model that has shown the defect since boot. Sleep is delayed by the time the reset takes, normally under a second. The
kext starts no new reset after 2.5 s, and a timer releases sleep after 8 s at the latest, even if a reset hangs.

## Status

```sh
ioreg -r -c Regression -l -w0 | grep -E '"(HPD|Keyboard)" ='
```

**HPD**: Status, Active, Framebuffer UUID, Framebuffer Verified (1 = whitelisted), Target Port Mask, Wakes Seen,
Short Pulses, Hotplug Calls, Fix A Reconnect, Fix B Link Restore, RecoverDPLink Runs, Watchdog Probes, Probe Errors,
Cache Reverts, Post Checks Cancelled (check cycles dropped because the system went to sleep), Self Tests, Log (last 32 lines).

**Keyboard**:

| Field | Meaning |
|---|---|
| Status, Wake Notifications | Module state; whether the wake notification is registered |
| Wakes Seen, Passes, Checks | Wake notifications received, check passes, device checks |
| Keyboards | Devices found by the last scan |
| Defect Found, Resets | Defects detected, resets performed |
| Recovered | After a reset the same device came back and answers GET_STATUS |
| HID Driver Ready | Of those, how often the HID driver was attached again |
| Not Recovered | The same device came back but is still defective |
| Unverified | Could not be verified (for example no locationID) |
| Not Returned | Did not come back within 8 s |
| Identity Mismatch | A different device appeared on the same port |
| Reset Errors | `reset()` returned an error |
| Busy Skipped | Device opened exclusively by another driver, skipped |
| Reset Skipped | Per-wake limit of 2 resets reached, or sleep began during the check |
| Stale Checks Skipped | Outdated check callbacks (a newer wake happened or the system went to sleep) |
| Other Failures | Failures that are not this defect |
| Sleep Reset Mode | 0 / 1 / 2, see above |
| Sleep Resets, Sleep Resets Ready | Resets before sleep; of those, how many keyboards were verified healthy before sleep continued |
| Sleep Reset Skipped, Sleep Reset Errors | Not attempted (busy, out of time, interrupted …); attempted but not verified |
| Sleep Hold ms | How long the last sleep was delayed |
| Sleep Hold Timeouts | Sleeps released by the 8 s timer because the reset took too long |
| Defects After Sleep Reset | Keyboards that froze although they had been reset before that sleep |
| Defective Models | Models that have shown the defect since boot |
| Log | Last 32 lines |

Example keyboard log:

```
265.118 wake check 1: 3 keyboard(s): 046a:c124 ok, 1532:0098 ok, 0b05:1951 ok
128.109 test 3 (force) 046a:c124 CHERRY Wireless Device: reset 1 -> re-enumerated (id 1000010ca), descriptor ok, GET_STATUS 0x0 status 0x2 -> recovered; HID driver attached
```

## Self tests

```sh
# HPD module
sudo sysctl debug.regression_hpd_test=3   # read-only: port state and hardware sinkCount, changes nothing
sudo sysctl debug.regression_hpd_test=2   # power the target port's LSPCON down, then run fix B (about 0.7 s black)
sudo sysctl debug.regression_hpd_test=1   # power the LSPCON down, then inject a short pulse (full path)

# Keyboard module
sudo sysctl debug.regression_kb_test=1    # check all keyboards, never reset
sudo sysctl debug.regression_kb_test=2    # check, reset and verify defective ones (same as on wake)
sudo sysctl debug.regression_kb_test=3    # force-reset and verify every keyboard (keyboards and mice drop for ~1 s)
sudo sysctl debug.regression_kb_test=4    # drill the pre-sleep reset without sleeping (uses mode 1 if the mode is 0)
```

sysctl printing `0 -> 0` is normal: the switch only triggers a test and does not keep a value. Read the result from
ioreg.

## Build from source

Needs Xcode or the Command Line Tools, and git.

```sh
./build.sh            # clones acidanthera/MacKernelSDK and Lilu 1.7.2 into ./deps on first run
./build.sh debug      # same, with Lilu's DBGLOG enabled
```

The kext ends up in `build/Regression.kext`. `DEPS_DIR=` and `BUILD_DIR=` override the dependency and output folders.
The same sources and toolchain produce a byte-identical binary regardless of the build path. GitHub Actions builds
every push, runs the offline replay, and attaches the zip to a release when a `v*` tag is pushed
([`.github/workflows/build.yml`](.github/workflows/build.yml)).

## Checks

```sh
bash tools/check_all.sh                                   # build + generic checks
LILU_KEXT=/path/to/Lilu.kext bash tools/check_all.sh      # also verify undefined symbols
bash tools/check_all.sh --efi /path/to/EFI [--sync-efi]   # also check (or first update) the kext and config in an EFI
```

Any mismatch makes it exit non-zero, and it includes negative tests (deliberately wrong input must be rejected):

| Check | What |
|---|---|
| Build | zero warnings in this project's sources |
| Symbols | every undefined symbol resolves against kernel / IOUSBHostFamily defined exports or Lilu (`tools/checksyms.py`) |
| Vtable slots | compiled virtual-call offsets of IOUSBHostDevice / IOService match this Mac's BootKC vtable by name (`tools/vt.cpp` + `tools/vtcheck.py`) |
| Class name | no class of the same name in the system kernel collections |
| kmod / Info.plist | name, version, dependencies, configuration keys |
| Framebuffer | this Mac's driver UUID is whitelisted, scan ranges stop at the next symbol, all 12 offsets found (`tools/spancheck.py`) |
| Offline replay | logic extracted from the sources between `@replay-begin/@replay-end` markers runs against mocked IOKit / USB / clock / work loop in 96 scenarios (`tools/replay.py`) |
| EFI (optional) | kext byte-identical to the build; config entry, load order, kernel range; ocvalidate (set `OCVALIDATE`) |

## Tested configuration

| Item | Value |
|---|---|
| Machine | Intel NUC8i5BEK (i5-8259U, Iris Plus 655), SMBIOS Macmini8,1 |
| macOS | 15.8.3 (24H241), Darwin 24.6.0; first tests on 26.7.5 (25G450), Darwin 25.6.0 |
| Framebuffer driver | AppleIntelCFLGraphicsFramebuffer 23.0.7 (macOS 15.8.3), LC_UUID `6A129C83-8FE9-34FD-9247-7C4888AAEB31`; 24.0.5 (macOS 26.7.5), LC_UUID `3B89173A-3198-3907-A052-34250A03A923` |
| USB | IOUSBHostFamily 1.2 |
| Lilu / WhateverGreen | 1.7.2 / 1.7.1 |
| Monitor | ASUS VG27AQ1A (HDMI through the onboard LSPCON) |
| Keyboards | ROG STRIX SCOPE RX (0b05:1951), CHERRY wireless receiver (046a:c124), Razer DeathAdder Essential (1532:0098, has a keyboard-protocol interface) |

Results with 0.1.0 / 0.1.1 on macOS 15.8.3, same monitor: 11 recorded real wakes. 7 black screens of type C were lit
by the post-wake check about 1.5 s after wake, fix A and fix B each recovered one, and Apple's driver recovered twice
by itself. The ROG keyboard froze during sleep twice; both times it was detected 3 s after wake, re-enumerated and working
again within 5 s of waking. The pre-sleep reset added in 0.1.2 has not been proven on real hardware yet.

First results with 0.1.4 on macOS 26.7.5: three recorded real sleeps. Fix B restored the HDMI link once and the post-wake
check lit a type C black screen once. The ROG keyboard froze during the second sleep and was recovered 0.6 s after the
check. The third sleep (9 h) was the first with the pre-sleep reset: it held sleep for 0.5 s and the keyboard was healthy
after the wake. One sleep does not prove that it prevents the freeze.

## Limitations

- A keyboard that froze during sleep cannot wake the machine: wake it with the mouse, and the keyboard module
  recovers the keyboard about 3 s later.
- The keyboard module handles only this one failure (descriptor readable, GET_STATUS stalled); a keyboard that fails
  in another way shows up as `ok` in the log.
- Dark wakes (maintenance wakes) are checked too; only two read-only standard requests are sent, and nothing is done
  unless the defect is present.
- The root causes of the black screen and the frozen keyboard are not fully established; this kext works around the
  symptoms inside the kernel.
- A macOS update usually changes the framebuffer driver's UUID; the HPD module then switches itself off until it has
  been re-verified.

## Repository layout

```
Regression/           kext sources
  kern_regression.cpp   Lilu entry, HPD module (hooks, post-wake check, self tests, offset and UUID checks), wake notification
  kern_kbd.cpp/.hpp     keyboard module
  Info.plist
build.sh              command-line build (no Xcode project)
tools/                check_all.sh (pre-flight), replay.py (offline replay), spancheck.py / vtcheck.py / checksyms.py (verification),
                      kcextract.py (kernel collection reader), kmodaddr.py / vtslot.py (helpers)
docs/                 DESIGN: mechanism, reverse-engineering results and tests, English and Chinese
examples/             OpenCore Kernel → Add entry
```

Source comments are in Chinese.

## Contributing

Bug reports, results from other machines and pull requests are welcome, in English or Chinese. Please read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Security issues go through [SECURITY.md](SECURITY.md), not public issues.
This project follows the [Code of Conduct](CODE_OF_CONDUCT.md).

## Credits

- Built by [Radahn93](https://github.com/Radahn93) together with Claude, Anthropic's AI model: Radahn93 set the
  direction and tested every build on real hardware; Claude did the reverse engineering, wrote the code and the
  documentation, and ran the checks.
- Two rounds of independent code review led to 0.1.1.
- [Lilu](https://github.com/acidanthera/Lilu) and [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) by acidanthera.

## License

BSD 3-Clause, see [LICENSE](LICENSE).

Not affiliated with or endorsed by Apple, Intel or ASUS. Apple and macOS are trademarks of their respective owners.
Use at your own risk.
