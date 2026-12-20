# Contributing / 参与贡献

English | [简体中文](#简体中文)

Thanks for helping. Regression was developed on a single machine, so reports from other machines, monitors and
keyboards are the most valuable contribution. Issues and pull requests may be written in English or Chinese.

## Reporting a problem

1. Note your machine, macOS build, Regression and Lilu versions, boot-args, and how you connect the display.
2. Reproduce the problem (sleep / wake), then run
   `ioreg -r -c Regression -l -w0 | grep -E '"(HPD|Keyboard)" ='` right after it.
3. Open a [bug report](../../issues/new/choose) with that output and what you saw (black screen? keyboard dead?
   how long was the sleep? did the screen come back by itself?).
4. **Never post your SMBIOS serial number, MLB, ROM or system UUID.** The ioreg output above does not contain them,
   but a config.plist does.

Security-relevant problems (kernel memory corruption, information leaks) go through [SECURITY.md](SECURITY.md),
not public issues.

## Changing the code

Build with `./build.sh` and run `bash tools/check_all.sh` (see the [README](README.md#build-from-source)). The design
is described in [docs/DESIGN.md](docs/DESIGN.md). Source comments are in Chinese; new comments may be in either
language.

Rules that keep a kernel extension safe:

- **Take facts from Apple's binary.** A new hook, call or offset needs the exact signature, return type and offset
  from the disassembly of the macOS build you test on; say which build in the pull request.
- **Resolve by symbol name, never by fixed address.** Private structure offsets must be verified at load time (see
  `hasDisp32` and `tools/spancheck.py`), and a new framebuffer build must be added to `kVerifiedFbUUIDs` only after
  `tools/spancheck.py` passes on it.
- **Fail safe.** Any unexpected state leaves the module in pass-through so macOS behaves as without it.
- **Touch hardware and driver state only on the framebuffer controller's work loop**, never from a timer thread.
- **Never reset a USB device that is not proven defective**, and never credit a recovery to a different device.
- C++17 kernel subset: no exceptions, no RTTI, no standard library.
- Logic that can be replayed offline goes between `@replay-begin` / `@replay-end` markers, with new scenarios in
  `tools/replay.py`.

## Testing a change

On real hardware, at least:

| Step | Expected |
|---|---|
| boot | `HPD` `Status = active`, `Framebuffer Verified = 1`; `Keyboard` `Wake Notifications = 1` |
| `debug.regression_hpd_test=3` | port lines in `Log`; `Watchdog Probes`, `Probe Errors`, `Cache Reverts` unchanged |
| `debug.regression_kb_test=1`, then `=3` | all keyboards `ok`; after `=3`, `Resets` = `Recovered` = `HID Driver Ready`, all failure counters 0 |
| several sleeps, including a long one | screen comes back without touching the monitor; keyboards `ok` in both wake checks |

## Pull requests

- One topic per pull request; explain the observation that motivated it.
- Update `CHANGELOG.md` and `CHANGELOG.zh-CN.md` under an *Unreleased* heading.
- Update the English and Chinese documentation together.
- `./build.sh` and `bash tools/check_all.sh` must pass (`python3 tools/replay.py .` at minimum on machines without
  the tested macOS build).
- By contributing you agree that your contribution is licensed under the project's
  [BSD 3-Clause License](LICENSE).

---

## 简体中文

感谢参与。Regression 只在一台机器上开发过，所以来自其它机器、显示器和键盘的测试报告是最有价值的贡献。issue 和 Pull Request 用中文或英文都可以。

### 报告问题

1. 写明机器、macOS 版本号、Regression 和 Lilu 版本、boot-args，以及显示器怎么接。
2. 复现问题（睡眠唤醒）后，立刻运行 `ioreg -r -c Regression -l -w0 | grep -E '"(HPD|Keyboard)" ='`。
3. 提交[问题报告](../../issues/new/choose)，附上这段输出和你看到的现象（黑屏？键盘没反应？睡了多久？屏幕是不是自己亮的？）。
4. **不要公开 SMBIOS 序列号、MLB、ROM 或系统 UUID。** 上面的 ioreg 输出里没有这些，但 config.plist 里有。

涉及安全的问题（内核内存损坏、信息泄露）请按 [SECURITY.md](SECURITY.md#简体中文) 私下报告，不要发公开 issue。

### 修改代码

用 `./build.sh` 编译，用 `bash tools/check_all.sh` 检查（见 [README](README.zh-CN.md#从源码编译)）。设计见 [docs/DESIGN.zh-CN.md](docs/DESIGN.zh-CN.md)。源码注释是中文，新注释中英文均可。

保证内核扩展安全的规则：

- **事实取自苹果的二进制。** 新增钩子、调用或偏移，要从你测试的 macOS 版本的反汇编里确认准确的签名、返回类型和偏移，并在 PR 里写明版本。
- **按符号名解析，不用固定地址。** 私有结构偏移必须在加载时核对（见 `hasDisp32` 和 `tools/spancheck.py`）；新的帧缓冲版本要先通过 `tools/spancheck.py`，才能加进 `kVerifiedFbUUIDs`。
- **出错就退回。** 任何意外状态都让模块保持透传，macOS 的表现和没装它一样。
- **硬件和驱动状态只在帧缓冲控制器的工作循环里碰**，不在定时器线程里改。
- **没证明有缺陷的 USB 设备绝不重置**，也绝不把恢复记到另一台设备头上。
- C++17 内核子集：不用异常、RTTI 和标准库。
- 能离线回放的逻辑放在 `@replay-begin` / `@replay-end` 标记之间，并在 `tools/replay.py` 里补场景。

### 测试改动

至少在真机上跑完：

| 步骤 | 预期 |
|---|---|
| 启动 | `HPD` 的 `Status = active`、`Framebuffer Verified = 1`；`Keyboard` 的 `Wake Notifications = 1` |
| `debug.regression_hpd_test=3` | `Log` 里有各端口的读数；`Watchdog Probes`、`Probe Errors`、`Cache Reverts` 不变 |
| `debug.regression_kb_test=1`，再 `=3` | 所有键盘 `ok`；`=3` 之后 `Resets` = `Recovered` = `HID Driver Ready`，各失败计数为 0 |
| 睡眠几次，包括一次长睡眠 | 不碰显示器屏幕就能亮；两次唤醒检查里键盘都是 `ok` |

### Pull Request

- 一个 PR 只做一件事，说明促成它的观察。
- 在 `CHANGELOG.md` 和 `CHANGELOG.zh-CN.md` 的 *Unreleased* 下记录改动。
- 中英文文档一起更新。
- `./build.sh` 和 `bash tools/check_all.sh` 必须通过（没有对应 macOS 版本的机器上，至少 `python3 tools/replay.py .` 要通过）。
- 提交贡献即表示你同意按本项目的 [BSD 3-Clause 许可](LICENSE) 授权你的贡献。
