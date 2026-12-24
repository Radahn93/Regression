# Regression

[English](README.md) | 简体中文

[![License: BSD-3-Clause](https://img.shields.io/badge/license-BSD--3--Clause-blue.svg)](LICENSE)
![macOS 15 / 26, x86_64](https://img.shields.io/badge/macOS-15%20%7C%2026%20x86__64-lightgrey.svg)
![Lilu plugin](https://img.shields.io/badge/Lilu-plugin-orange.svg)
![Status: experimental](https://img.shields.io/badge/status-experimental-yellow.svg)

**Regression** 是一个 Lilu 插件，在内核里修复 Intel NUC8i5BEK（macOS 15 / 26）的两个睡眠唤醒问题：

- **HPD 模块**：板载 LSPCON 走 HDMI 时，唤醒后偶发黑屏。显示器唤醒时会让 HDMI 的 HPD 抖一下，苹果帧缓冲驱动在这个抖动里把"显示器回来"误判成"移除"，或者先断开、之后再没有事件把它接回来。模块在这些情况下补上重新连接、链路恢复或一次探测。
- **键盘模块**：唤醒后检查所有 USB 键盘。若某台键盘"设备描述符能读、但 GET_STATUS 被 STALL"，就对它做一次软件拔插（重新枚举）并核实恢复。正常的键盘不会被动。

两个模块都只在唤醒和热插拔时工作，不需要状态栏工具或其他常驻程序。不改磁盘上的苹果驱动文件；运行时通过 Lilu 挂钩帧缓冲驱动的两个函数。

> [!WARNING]
> 实验性的内核扩展，只在一台机器上开发和测试过。HPD 模块依赖两个特定版本帧缓冲驱动的私有结构。试用前请先把能用的 EFI 备份到 U 盘。

## 目录

- [适用范围](#适用范围)
- [安装](#安装)
- [配置](#配置)
- [boot-args](#boot-args)
- [入睡前重置](#入睡前重置实验性默认关闭)
- [查看状态](#查看状态)
- [自检](#自检)
- [从源码编译](#从源码编译)
- [检查](#检查)
- [已验证的组合](#已验证的组合)
- [局限](#局限)
- [仓库结构](#仓库结构)
- [参与贡献](#参与贡献)
- [致谢](#致谢)
- [许可证](#许可证)

原理、逆向结果和实测记录见 [docs/DESIGN.zh-CN.md](docs/DESIGN.zh-CN.md)。

## 适用范围

- **HPD 模块写死了 AppleIntelCFLGraphicsFramebuffer 23.0.7（macOS 15.8.3 / 24H241）和 24.0.5（macOS 26.7.5 / 25G450）的私有结构偏移。** 加载时读驱动的 LC_UUID 对照白名单，不在名单里就自动停用（键盘模块照常工作）。其他系统版本需要先用 `tools/spancheck.py` 核对偏移，再把新 UUID 和扫描长度加进 `Regression/kern_regression.cpp` 的 `kVerifiedFbs`。
- HPD 模块只针对"核显 → 板载 LSPCON → HDMI"这条路径（NUC8 的端口 1，`HPDPortMask` 默认 0x2）。走 USB-C / 雷电出 DP 不经过 LSPCON，不需要它。
- 键盘模块与机型无关，只用 IOUSBHostFamily 的公开接口。主要在 macOS 15 上测试；在 macOS 26 上目前有记录的键盘恢复为 1 次。
- 在 macOS 15 和 26（Darwin 24、25）加载，macOS 26.7.5 目前只做过初步真机测试。

## 安装

1. 备份 EFI。
2. 从 [Releases](../../releases) 下载 `Regression-x.y.z-RELEASE.zip`，或[自己编译](#从源码编译)。
3. 把 `Regression.kext` 放进 `EFI/OC/Kexts/`。
4. config.plist → `Kernel → Add`，排在 Lilu 和 WhateverGreen 之后（现成条目见 [examples/Kernel-Add-snippet.plist](examples/Kernel-Add-snippet.plist)）：

| 键 | 值 |
|---|---|
| BundlePath | `Regression.kext` |
| ExecutablePath | `Contents/MacOS/Regression` |
| PlistPath | `Contents/Info.plist` |
| MinKernel / MaxKernel | `24.0.0` / `25.99.99` |
| Arch | `x86_64` |
| Enabled | `true` |

5. 重启。

要求：Lilu ≥ 1.7.2；IOUSBHostFamily 1.2（系统自带）。用 `-regressionoff` 可以整体关闭。建议先放在 U 盘的 EFI 里测试，确认无误再放进内部 ESP。

## 配置

Info.plist → `IOKitPersonalities` → `org.lands.Regression`：

| 键 | 默认 | 说明 |
|---|---|---|
| `HPDPortMask` | 2 | HPD 模块处理的端口（位掩码，低 4 位）；0 = 关闭 HPD 修复 |
| `KeyboardWakeDelayMs` | 3000 | 唤醒后第一次检查，500–20000 |
| `KeyboardRecheckDelayMs` | 12000 | 唤醒后第二次检查，至少比第一次晚 1000，最多 60000；0 = 不做 |
| `KeyboardExtraDevices` | 空 | 额外要检查的设备（没有键盘接口的也行）：`[{idVendor, idProduct}]`，十进制，最多 8 个 |
| `KeyboardSleepResetDevices` | 0b05:1951 | 已知会卡死的型号，供入睡前重置的模式 1 使用；格式同上，最多 8 个。模式为 0 时不起作用 |

一次最多检查 16 台设备。

## boot-args

| 参数 | 作用 |
|---|---|
| `-regressionoff` | 整个 kext 不工作 |
| `-regressiondbg` | HPD 模块多记日志 |
| `-reghpdoff` | 只关 HPD 模块 |
| `-reghpdforce` | 帧缓冲驱动不在白名单时也启用 HPD 模块（仍要通过偏移核对；仅用于核对新系统版本） |
| `-regkboff` | 只关键盘模块 |
| `regkbsleep=N` | 入睡前重置键盘：0 = 关（默认），1 = 已知会卡死的键盘，2 = 所有键盘；其他值会被忽略并记入日志 |

## 入睡前重置（实验性，默认关闭）

键盘如果在睡眠*过程中*卡死，按键就叫不醒电脑，唤醒后再修也来不及。打开这个选项后，系统即将睡眠时会先把目标键盘重新枚举一次，让它以刚插上的状态入睡。能否真正避免卡死仍在验证。

```sh
sudo sysctl debug.regression_kb_sleep=1   # 到下次重启前有效；设为 0 即关闭
```

要一直打开，在 boot-args 里加 `regkbsleep=1`。模式 1 处理 `KeyboardSleepResetDevices` 里的型号，以及本次开机以来出现过该缺陷的型号。入睡会推迟一次重置的时间，通常不到 1 s；超过 2.5 s 不再发起新的重置；另有定时器兜底，即使重置卡住，最迟 8 s 也会放行睡眠。

## 查看状态

```sh
ioreg -r -c Regression -l -w0 | grep -E '"(HPD|Keyboard)" ='
```

**HPD**：Status、Active、Framebuffer UUID、Framebuffer Verified（1 = 在白名单）、Target Port Mask、Wakes Seen、Short Pulses、Hotplug Calls、Fix A Reconnect、Fix B Link Restore、RecoverDPLink Runs、Watchdog Probes、Probe Errors、Cache Reverts、Post Checks Cancelled（因入睡而作废的复查轮数）、Self Tests、Log（最近 32 行）。

**Keyboard**：

| 字段 | 含义 |
|---|---|
| Status、Wake Notifications | 模块状态；是否已注册唤醒通知 |
| Wakes Seen、Passes、Checks | 收到的唤醒通知、检查轮数、检查次数 |
| Keyboards | 最近一次扫描到的设备 |
| Defect Found、Resets | 发现缺陷次数、重置次数 |
| Recovered | 重置后确认同一台设备回来且状态查询正常 |
| HID Driver Ready | 其中 HID 驱动也已挂上的次数 |
| Not Recovered | 同一台设备回来了，但仍不正常 |
| Unverified | 无法核实（例如设备没有 locationID） |
| Not Returned | 8 s 内没有回来 |
| Identity Mismatch | 同一端口回来的不是同一台设备 |
| Reset Errors | `reset()` 返回失败 |
| Busy Skipped | 设备被其他驱动独占，跳过 |
| Reset Skipped | 达到每次唤醒 2 次的上限，或检查期间开始睡眠 |
| Stale Checks Skipped | 过期的检查回调（已有更新的唤醒或已进入睡眠） |
| Other Failures | 不属于该缺陷的其他失败 |
| Sleep Reset Mode | 0 / 1 / 2，见上文 |
| Sleep Resets、Sleep Resets Ready | 入睡前重置次数；其中核实正常后才放行睡眠的次数 |
| Sleep Reset Skipped、Sleep Reset Errors | 没有做（被占用、超时、被唤醒打断等）；做了但没核实成功 |
| Sleep Hold ms | 最近一次入睡被推迟的时间 |
| Sleep Hold Timeouts | 重置太久、由 8 s 定时器放行的次数 |
| Defects After Sleep Reset | 入睡前重置过、那次睡眠后仍然卡死的次数 |
| Defective Models | 本次开机以来出现过该缺陷的型号 |
| Log | 最近 32 行日志 |

键盘日志示例：

```
265.118 wake check 1: 3 keyboard(s): 046a:c124 ok, 1532:0098 ok, 0b05:1951 ok
128.109 test 3 (force) 046a:c124 CHERRY Wireless Device: reset 1 -> re-enumerated (id 1000010ca), descriptor ok, GET_STATUS 0x0 status 0x2 -> recovered; HID driver attached
```

## 自检

```sh
# HPD 模块
sudo sysctl debug.regression_hpd_test=3   # 只读：各端口状态与硬件 sinkCount，不改任何东西
sudo sysctl debug.regression_hpd_test=2   # 目标端口 LSPCON 断电后直接做 B 型恢复（屏幕黑约 0.7 s）
sudo sysctl debug.regression_hpd_test=1   # 目标端口 LSPCON 断电后送一次短脉冲，走完整流程

# 键盘模块
sudo sysctl debug.regression_kb_test=1    # 只检查所有键盘，不重置
sudo sysctl debug.regression_kb_test=2    # 检查，有缺陷的重置并核实（与唤醒时相同）
sudo sysctl debug.regression_kb_test=3    # 强制重置所有键盘并核实（键盘、鼠标会断开约 1 s）
sudo sysctl debug.regression_kb_test=4    # 演练入睡前重置，不睡眠（模式为 0 时按模式 1 演练）
```

sysctl 显示 `0 -> 0` 是正常的：这个开关只触发一次测试，不保存数值。结果看上面的 ioreg。

## 从源码编译

需要 Xcode 或命令行工具，以及 git。

```sh
./build.sh            # 首次运行会把 acidanthera/MacKernelSDK 和 Lilu 1.7.2 克隆到 ./deps
./build.sh debug      # 同上，打开 Lilu 的 DBGLOG
```

产物在 `build/Regression.kext`。`DEPS_DIR=`、`BUILD_DIR=` 可以改依赖和输出目录。同一份源码、同一工具链编译出的产物逐字节相同，与编译路径无关。GitHub Actions 会编译每次推送并跑离线回放，推送 `v*` 标签时把 zip 附到 Release（[`.github/workflows/build.yml`](.github/workflows/build.yml)）。

## 检查

```sh
bash tools/check_all.sh                                   # 编译 + 通用检查
LILU_KEXT=/path/to/Lilu.kext bash tools/check_all.sh      # 另外核对外部符号
bash tools/check_all.sh --efi /path/to/EFI [--sync-efi]   # 另外核对（或先更新）某个 EFI 里的 kext 与 config
```

任何一步不符即以非零退出，并包含反向测试（故意给错的输入必须被判失败）：

| 项 | 内容 |
|---|---|
| 编译 | 本项目源码零警告 |
| 符号 | 未定义符号都能在内核 / IOUSBHostFamily 的已定义导出或 Lilu 导出中解析（`tools/checksyms.py`） |
| 虚函数槽位 | 编译出的 IOUSBHostDevice / IOService 虚函数调用偏移与本机 BootKC 的 vtable 按名字逐一对上（`tools/vt.cpp` + `tools/vtcheck.py`） |
| 类名 | 系统 KC 里没有同名类 |
| kmod / Info.plist | 名称、版本、依赖、配置键 |
| 帧缓冲 | 本机驱动 UUID 在白名单、扫描范围不越过下一个符号、12 个偏移都在范围内（`tools/spancheck.py`） |
| 离线回放 | 从源码中按 `@replay-begin/@replay-end` 标记抽出逻辑，用模拟的 IOKit / USB / 时钟 / 工作循环跑 96 个场景（`tools/replay.py`） |
| EFI（可选） | kext 与构建逐字节相同；config 条目、加载顺序、内核范围；ocvalidate（设置 `OCVALIDATE`） |

## 已验证的组合

| 项 | 值 |
|---|---|
| 机器 | Intel NUC8i5BEK（i5-8259U，Iris Plus 655），SMBIOS Macmini8,1 |
| 系统 | macOS 15.8.3（24H241），Darwin 24.6.0；macOS 26.7.5（25G450），Darwin 25.6.0（初步测试） |
| 帧缓冲驱动 | AppleIntelCFLGraphicsFramebuffer 23.0.7（macOS 15.8.3），LC_UUID `6A129C83-8FE9-34FD-9247-7C4888AAEB31`；24.0.5（macOS 26.7.5），LC_UUID `3B89173A-3198-3907-A052-34250A03A923` |
| USB | IOUSBHostFamily 1.2 |
| Lilu / WhateverGreen | 1.7.2 / 1.7.1 |
| 显示器 | ASUS VG27AQ1A（HDMI，经板载 LSPCON） |
| 键盘 | ROG STRIX SCOPE RX（0b05:1951）、CHERRY 无线接收器（046a:c124）、Razer DeathAdder Essential（1532:0098，带键盘协议接口） |

实测（0.1.0 / 0.1.1，macOS 15.8.3，同一台显示器）：有记录的真实唤醒 11 次。7 次 C 型黑屏都在唤醒后约 1.5 s 由复查自动点亮，A 型、B 型修复各救回 1 次，2 次苹果驱动自己恢复。ROG 键盘在睡眠中卡死 2 次，都在唤醒后 3 s 检出、重新枚举，5 s 内恢复可用。0.1.2 新增的入睡前重置尚未在真机上证明有效。

初步实测（0.1.4，macOS 26.7.5）：有记录的真实睡眠 3 次。B 型修复恢复 HDMI 链路 1 次，唤醒后复查点亮 C 型黑屏 1 次。ROG 键盘在第二次睡眠中卡死，唤醒检查时 0.6 s 内恢复。第三次睡眠（9 小时）首次使用入睡前重置：推迟入睡 0.5 s，唤醒后键盘正常。只有一次，还不能证明它能避免卡死。

## 局限

- 键盘在睡眠中卡死时，按键叫不醒电脑：用鼠标唤醒，约 3 秒后键盘模块恢复它。
- 键盘模块只处理"描述符可读、GET_STATUS 被 STALL"这一种卡死；键盘以别的方式失灵时日志会显示 `ok`。
- 暗唤醒（维护唤醒）时同样会检查一遍，只发两个只读的标准请求，没有缺陷就不动。
- 黑屏与键盘卡死的根因都没有最终确定；本 kext 是在内核里绕过症状。
- 系统更新后帧缓冲驱动的 UUID 一般会变，HPD 模块会自动停用，需要重新核对。

## 仓库结构

```
Regression/           kext 源码
  kern_regression.cpp   Lilu 入口、HPD 模块（挂钩、复查、自检、偏移与 UUID 核对）、唤醒通知
  kern_kbd.cpp/.hpp     键盘模块
  Info.plist
build.sh              命令行编译（不需要 Xcode 工程）
tools/                check_all.sh（上机前检查）、replay.py（离线回放）、spancheck.py / vtcheck.py / checksyms.py（核对）、
                      kcextract.py（读内核集合）、kmodaddr.py / vtslot.py（辅助）
docs/                 DESIGN：原理、逆向结果与实测，中英文
examples/             OpenCore Kernel → Add 条目
```

## 参与贡献

欢迎问题报告、其它机器上的测试结果和 Pull Request，中文或英文都可以。请先读 [CONTRIBUTING.md](CONTRIBUTING.md#简体中文)。安全问题请按 [SECURITY.md](SECURITY.md#简体中文) 私下报告，不要发公开 issue。本项目遵守[行为准则](CODE_OF_CONDUCT.md#简体中文)。

## 致谢

- 由 [Radahn93](https://github.com/Radahn93) 与 Anthropic 的 AI 模型 Claude 合作完成：Radahn93 确定方向，并在真机上测试每一个版本；Claude 做逆向分析、编写代码和文档，并执行核对。
- 两轮独立代码审阅指出的问题促成了 0.1.1。
- [Lilu](https://github.com/acidanthera/Lilu) 与 [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK)，作者 acidanthera。

## 许可证

BSD 3-Clause，见 [LICENSE](LICENSE)。

与 Apple、Intel、ASUS 均无关联，也未获其认可。Apple、macOS 等是其各自所有者的商标。使用风险自负。
