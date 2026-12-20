# Changelog — Regression

English | [简体中文](CHANGELOG.zh-CN.md)

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/).

## [0.1.1] — 2026-12-19

First public release. Revised after two rounds of independent code review (4 high-priority and 6 medium-priority
findings), plus build and verification improvements.

**HPD module**
- Enabled only on a verified framebuffer driver: at load time the driver's LC_UUID is compared with a whitelist; if
  it is not listed, the whole HPD module stays off (boot-arg `-reghpdforce` overrides this, but the offsets must still
  verify).
- Offset verification scans only from the function start to the next symbol.
- New `HPDPortMask` (default 0x2): only the listed ports are handled.
- Fix B triggers only when the port state was already 1 before the call; a 2→1 transition is a normal insertion and
  is left to Apple's driver.
- Fix B link restore stops if D0 power-up fails or `'dpir'` is rejected; RecoverDPLink is never forced when the
  framebuffer has more than one display path.
- The post-wake check re-reads the state inside the framebuffer controller's work loop before acting; the sinkCount
  cache is written only when a probe is actually sent and is restored if the probe is rejected; the probe budget is
  tracked per check cycle, so a callback from an older cycle cannot consume the budget of a newer one; the check no
  longer reads the RecoverDPLink counter.
- Hooks only call the original function while the module is not fully enabled; nested short-pulse contexts are
  saved and restored completely.
- Self test 3 is strictly read-only; self tests 1/2 run only on the first lit, single-path target port and stop if
  power-down fails.
- Loads on macOS 15 (Darwin 24) only.

**Keyboard module**
- Verification after a reset requires the same device: non-zero and equal locationID, equal VID/PID, equal serial
  number when the original had one, still a keyboard, and VID/PID confirmed from the new device descriptor.
- Stricter recovery criteria (complete descriptor, 2-byte GET_STATUS, successful `waitQuiet`); whether the HID driver
  attached is counted separately; outcomes are split into Recovered / Not Recovered / Unverified / Not Returned /
  Identity Mismatch and more.
- The configuration is published atomically on first read; readers never see a half-parsed configuration.
- Wake checks and self tests use separate thread calls; wake checks are scheduled at absolute times (wake time +
  delay); pending checks are cancelled when the system goes to sleep and late callbacks are skipped; no reset once
  sleep has begun.
- At most 2 resets per device per wake (both passes together).
- The device array used by a scan moved from the stack to static storage (used only under the work lock); the
  deepest stack frame dropped from about 2.9 KB to 0.7 KB.

**Build and verification**
- `build.sh` clears intermediate files on every run; with `ZERO_AR_DATE=1` and no debug symbols in the link
  (`-Xlinker -S`), the same sources and toolchain give a byte-identical binary that does not depend on, or contain,
  the build path.
- `build.sh` clones MacKernelSDK and Lilu 1.7.2 into `./deps` on first run; GitHub Actions builds and runs the
  offline replay.
- `tools/check_all.sh` is strict and includes negative tests; new `tools/replay.py` (54 offline scenarios) and
  `tools/spancheck.py`.
- Lilu dependency raised to 1.7.2.

## [0.1.0] — 2026-12-18 (not published)

- Merged from HPDFix 0.1.0 (HDMI black screen after wake) and KBWakeReset 0.1.0 (USB keyboard frozen after wake) and
  renamed Regression.
- HPD module: fix A reconnect, fix B link restore, post-wake check (covers type C), three self tests.
- Keyboard module: no longer tied to one model; every USB keyboard is checked for "descriptor readable, GET_STATUS
  stalled" and re-enumerated and verified only when that matches.
- The STALL code inside the kernel is `0xe0005000` (the `0xe000404f` seen in user space is the translated legacy
  code); both are recognised.

[0.1.1]: https://github.com/Radahn93/Regression/releases/tag/v0.1.1
