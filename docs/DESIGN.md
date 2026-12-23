# Regression design: mechanism, reverse-engineering results and tests

English | [简体中文](DESIGN.zh-CN.md)

This document describes the problems the two modules address, the mechanisms found in Apple's drivers, the fixes
and the safety measures. All addresses and offsets were verified only against AppleIntelCFLGraphicsFramebuffer
23.0.7 (macOS 15.8.3 / 24H241) and IOUSBHostFamily 1.2.

## 1. Black HDMI screen after wake (HPD module)

### 1.1 Symptom

The NUC8i5BEK's HDMI port is driven by the iGPU through an onboard LSPCON (MegaChips, DP → HDMI converter); in the
framebuffer it is port 1 (FB1). After sleep the screen sometimes stays black: the system is awake and the monitor
sees a signal source, but nothing is shown until the monitor is switched off and on. With a different monitor it
never happens.

### 1.2 Mechanism

While waking up, the monitor pulls HDMI HPD low for 0.5–1 s, and the LSPCON faithfully reports DPCD sinkCount
1 → 0 → 1. Whether the system recovers depends on **who sees sinkCount = 0 first**:

- The hot-plug interrupt (`invokeHotplugHandler`) sees 0 first: it handles a "removal" and sets the port state to 2
  (empty dongle). When sinkCount returns to 1, it takes the "insertion" path: `InjectHPD` → re-probe → picture.
- The post-modeset status check (`getDisplayStatus`, "Empty dongle detected") or the wake probe sees 0 first: they
  only set the cached sinkCount to 0 and leave the port state at 1. When sinkCount returns to 1,
  `invokeHotplugHandler` decides "insertion vs. removal" by the port state alone: state 1 → "removal"; and because
  HPD is high → `Returning as HPD is high`. No further event arrives and the screen stays black.

The other monitor does not toggle HPD on wake, so it never triggers this. Upgrading the LSPCON firmware from 1.73 to
1.78 did not change the behaviour, and in the failing logs AUX transactions and link training all succeed — the
fault is in how the framebuffer interprets the change, not in the signal.

### 1.3 Functions and structures (23.0.7; offsets identical in 24.0.5 of macOS 26.7.5)

| Name | Notes |
|---|---|
| `AppleIntelFramebufferController::invokeHotplugHandler(unsigned)` | hot-plug handling; "insertion/removal" depends only on whether the port state is 1 |
| `AppleIntelFramebufferController::invokeShortPulseHandler(unsigned)` | short pulse (HPD stays high); calls the hot-plug handler only if sinkCount differs from the cache |
| `AppleIntelFramebufferController::InjectHPD(AppleIntelFramebuffer*)` | asks the upper layers to re-probe |
| `AppleIntelFramebufferController::SetDPPowerState(fb, state, path)` | powers the converter up (D0) / down (D3) |
| `AppleIntelFramebuffer::setAttributeForConnection(int, 'dpir', 3)` | IOGraphics ForceRetrain: checks link status, calls RecoverDPLink on link loss |
| `AppleIntelFramebufferController::RecoverDPLink(fb)` | re-sets the mode and retrains the link |
| `AppleIntelFramebufferController::GetDPSinkCount(fb, path, &n)` | reads the hardware sinkCount |
| controller +0x2c08 | `AppleIntelFramebuffer *fb[4]` |
| controller +0x2c28 | `int32 portState[4]`: 0 none, 1 connected, 2 empty dongle (ports with nothing attached can also be 1) |
| fb +0x1e0 | `fOnline` |
| fb +0xa014 | cached sinkCount |
| fb +0xb4f4 | RecoverDPLink call counter |
| fb +0xb934 / +0xb938 | number of display paths / path array; path +0x450 is the port number |

### 1.4 Three kinds of black screen and their fixes

| Type | State when stuck | Fix |
|---|---|---|
| A | in a hot-plug call coming from a short pulse: port state 1, cached sinkCount 0, framebuffer offline | set the port state to 2 before calling the original, so Apple's driver handles an "insertion" → InjectHPD → reconnect |
| B ("06:50 type") | same, but the framebuffer is still online (state 1 → 1, sinkCount 0 → 1); the LSPCON was powered down, so the link must be retrained, yet the probe after an "insertion" sees no change | in the same short-pulse context: D0 power-up → `'dpir'` ForceRetrain; if Apple's link check reports the link as fine (common right after the LSPCON powers up) and there is a single display path, force RecoverDPLink |
| C | on wake the monitor is slower than the framebuffer: EDID read fails → the framebuffer disconnects ("display changed while asleep"); the hot-plug event that should reconnect it happened before the disconnect and was swallowed | post-wake check every 1.5 s, 10 times: port state 1, offline, but hardware sinkCount ≥ 1 → write the real value into the cache and `requestProbe`, at most twice per cycle |

Type C is the most common case after real sleep with the original monitor. Fix B triggers often during real wakes,
but the display path is usually not lit yet, so `'dpir'` is rejected and the module stops by design, leaving it to the
post-wake check.

### 1.5 Safety measures (0.1.1)

- **Version binding**: the `address` that Lilu's `onKextLoadForce` callback provides is the driver's Mach-O header
  in memory (in the SystemKC, kmod_info.address equals the vmaddr of its fileset entry; magic `feedfacf`). The
  LC_UUID is read from there at load time and compared with a whitelist; if it is not listed, the HPD module stays off.
- **Offset verification**: the displacement constants above are searched for in each function's machine code, only
  between the function start and the next symbol (for 23.0.7: hotplug 0xc4e, shortPulse 0x308, InjectHPD 0x188, setAttr 0xe94,
  RecoverDPLink 0x2f0); a feature is enabled only if all of its constants are found.
- **Target ports only** (`HPDPortMask`).
- **The post-wake check runs inside the controller's work loop (command gate)**, the same serial context as the
  short-pulse and hot-plug handlers; it re-reads the state after entering, writes the cache only when it decides to
  probe, and restores it if the probe fails and the state has not changed.
- **Checks stop on the way into sleep** (0.1.3): `kIOMessageSystemWillSleep` drops the current cycle and blocks new
  ones; `kIOMessageSystemHasPoweredOn` starts a full new cycle, a cancelled sleep resumes checking. Fixes A and B keep
  working in between, they just do not schedule a check.
- The hooks only call the original while the module is not fully enabled; no instruction of Apple's driver is patched.

### 1.6 Tests

- Self test `=2`: after the LSPCON is powered down, Apple's link check considers the link fine; the forced
  RecoverDPLink lights the screen in about 0.7 s — proof that forcing the recovery is necessary.
- Self test `=1`: after powering down and clearing the cache, an injected short pulse makes Apple's driver print
  exactly the sequence of the real failure (`Event remove` → `Returning as HPD is high`); fix B matches and the
  picture is back about 90 ms later.
- Real wakes (original monitor), 0.1.0 / 0.1.1, 11 recorded: 7 of type C lit by the post-wake check about 1.5 s after
  wake; one of type A reconnected about 0.4 s after the fix; one of type B where the display path was already lit,
  recovered by the forced RecoverDPLink; twice Apple's driver recovered by itself (Hot_Plug saw the 0 first) and the
  module correctly stayed out of the way.
- Other monitor: no HPD toggling on wake, and the module never acted.

## 2. USB keyboard frozen after wake (keyboard module)

### 2.1 Symptom and signature

After some sleeps, short or long, the ROG STRIX SCOPE RX stays dark and does not react to keys, while a second keyboard
attached at the same time works. It happened both through a hub and plugged directly into the host, and never under
Windows. While frozen:

- GET_DESCRIPTOR (device descriptor, 18 bytes) works;
- the standard request GET_STATUS is STALLed;
- a software unplug/replug (re-enumeration) recovers it immediately.

The root cause is not established: the keyboard firmware may end up in a bad state under macOS's suspend/resume
sequence, but host suspend timing or power cannot be ruled out.

### 2.2 STALL error codes

Inside the kernel `IOUSBHostDevice::deviceRequest` returns `kUSBHostReturnPipeStalled = 0xe0005000`. The
`0xe000404f` (`kIOUSBPipeStalled`) seen by user-space tools is the legacy code produced by
`AppleUSBHostUserClient::translateIOReturnToLegacy`. A detector that only knows the latter never matches in the
kernel; the module accepts both.

### 2.3 Constraints in IOUSBHostFamily 1.2 (from disassembly)

- `IOUSBHostDevice::reset()` requires the device to be open (`isOpen(0)`) and must not be called on the port's work
  loop thread. The sequence is therefore: open session → reset → close — the same `reset()` that user space
  `ReEnumerateDevice` ends up calling.
- `open` runs in the command gate and fails while a reset is in progress; an ordinary client gets an exclusive
  IOService open. The module uses a plain open and never seizes a device another driver holds exclusively.
- `deviceRequest` blocks only state-changing requests such as SET_ADDRESS / SET_CONFIGURATION; the module only sends
  IN requests (GET_DESCRIPTOR and GET_STATUS).
- The virtual-call slots used (open 0x5d0, close 0x5d8, deviceRequest 0xb38, reset 0xc38 …) are checked by name
  against this Mac's BootKC by `tools/vtcheck.py`.

### 2.4 Flow

1. Two passes, 3 s and 12 s after wake (measured from the wake time): enumerate `IOUSBHostDevice`, select devices with
   a HID keyboard interface (class 3, protocol 1) plus `KeyboardExtraDevices`.
2. Open a session, send GET_DESCRIPTOR and GET_STATUS (500 ms timeout each); if GET_STATUS stalls, ask again 50 ms
   later.
3. Only "complete descriptor + GET_STATUS stalled twice" counts as the defect: `reset()` within the session, then
   close.
4. Verification: wait up to 8 s for a new device object on the same port → `waitQuiet` → confirm it is the same device
   (locationID, VID/PID, serial number, keyboard interface) → reopen → descriptor with matching VID/PID and a 2-byte
   GET_STATUS → Recovered; whether the HID driver attached is recorded separately.
5. A second reset only if it is confirmed to be the same device and it still has the same defect; at most 2 resets
   per device per wake. Pending checks are cancelled when the system goes to sleep, and no reset is started once
   sleep has begun.

### 2.5 Tests

- Repeated forced-reset self tests: each of the three devices re-enumerated in about 0.6 s, identity verified, status
  word 0x2, HID driver attached, no failures.
- Real freezes: 2 of the 11 recorded wakes. Both times GET_STATUS stalled twice with `0xe0005000` 3 s after wake, the same
  device came back after 0.6 s and 1.6 s, and the keyboard was usable again. While frozen it could not wake the machine.
- Sleep duration does not predict the freeze: in one boot, sleeps of 9.4 h, 5 min, 20 min and 10 h were fine, frozen,
  fine and frozen.

### 2.6 Pre-sleep reset (0.1.2, off by default)

The repair in 2.4 cannot help a keyboard to wake the machine. The pre-sleep reset re-enumerates it while the system is
still awake, hoping that a freshly connected keyboard survives the sleep. This is a hypothesis under test, which is why
the option is off by default and `Defects After Sleep Reset` counts the failures.

- **Holding sleep.** On `kIOMessageSystemWillSleep` the root domain calls general-interest clients through
  `IOService::pmTellClientWithResponse` (checked in the 24.6.0 kernel). A handler that sets
  `IOPowerStateChangeNotification.returnValue` to a non-zero time makes the kernel wait for
  `acknowledgeSleepWakeNotification(powerRef)`; with 0 it does not wait. The kernel's own limit for this message is
  30 s even if less was requested, so the module arms its own 8 s timer that acknowledges regardless of the reset. A late acknowledgement carries an old serial
  number and is ignored. USB is still powered at this point, drivers are powered down afterwards.
- **Flow.** The handler only records the reference and starts a thread call. The thread probes each target keyboard,
  resets it, verifies that the same device came back (same checks as 2.4, shorter time limits), gives the system up to
  0.6 s to set the remote-wakeup bit, and acknowledges. Every path ends in the acknowledgement.
- **Limits.** Sleep released after 8 s at the latest, no new reset after 2.5 s, 1 s waiting for a check that is still running, 2 s for the device
  to return and 1.5 s for its drivers. A wake or a cancelled sleep during the work stops further resets.
- The module never sets the remote-wakeup feature itself; it only logs whether the bit is on.

## 3. Offline replay

`tools/replay.py` extracts the logic from the sources between `// @replay-begin <name>` / `// @replay-end <name>`
markers, compiles it against mocked IOKit, USB devices, clock, thread calls, work loop and private fields, and runs 96
scenarios:

- Keyboard (62, of which 30 for the pre-sleep reset): healthy devices untouched, a single STALL untouched, busy devices skipped, malformed descriptors
  never reset, a different device on the port neither credited nor reset again, serial / VID mismatch, missing
  locationID, reset failure, device not returning, per-wake limit, sleep cancellation, an old callback not affecting a
  newer wake, configuration bounds and atomic publication, and more.
- HPD (34): A/B classification (including 2 → 1 not being B), non-target ports untouched, inactive module only calling
  the original, nested context restore, stop on D0 failure, no forced recovery with multiple paths, probe budget and
  cycles, cache restore after a failed probe, read-only self test, no checks on the way into sleep, and more.
