# 更新日志 — Regression

[English](CHANGELOG.md) | 简体中文

本项目的重要改动都记录在这里。格式参考 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，版本号遵循[语义化版本](https://semver.org/lang/zh-CN/)。

## [0.1.4] — 未发布

**macOS 26**
- 可以在 macOS 26（Darwin 25）加载。白名单加入 macOS 26.7.5（25G450）的 AppleIntelCFLGraphicsFramebuffer 24.0.5，LC_UUID `3B89173A-3198-3907-A052-34250A03A923`。与 23.0.7 逐函数对比：类大小、所用的全部结构偏移、热插拔 / 短脉冲 / 链路恢复的逻辑都没变。
- 扫描长度改为按已核对的二进制分别记录（`kVerifiedFbs`），修复行为没有任何改动。
- 在 macOS 26.7.5 真机上首次运行（2026-12-23）：两次真实睡眠。B 型修复恢复 HDMI 链路 1 次（强制 RecoverDPLink，返回 0）；ROG 键盘在第二次睡眠中卡死，唤醒检查时 0.6 s 内恢复。入睡前重置还没有在 26 上试过。

## [0.1.3] — 未发布

**HPD 模块**
- 系统即将睡眠时作废进行中的唤醒复查，直到唤醒（或入睡取消）才重新安排，不再在入睡途中读硬件或发探测。新增状态字段 `Post Checks Cancelled`。

**键盘模块**
- `Defects After Sleep Reset` 改为每台设备每次唤醒最多记 1 次；此前两轮检查都发现缺陷时会记 2 次。
- boot-arg `regkbsleep` 不是 0–2 时在日志里说明并保持关闭；此前没有任何提示。

**核对**
- 离线回放新增 17 个场景（共 96 个），电源通知入口 `pmHandler` 也纳入回放。

## [0.1.2] — 未发布

**键盘模块**
- 新增入睡前重置，默认关闭：系统即将睡眠时，先把已知会卡死的键盘（或所有键盘）重新枚举并核实，让它有机会仍能叫醒电脑。用 `debug.regression_kb_sleep=1` 或 boot-arg `regkbsleep=1` 打开。最多拖住睡眠 8 s，任何情况下都会放行。实验性功能，能否避免卡死仍在验证。
- 新增 Info.plist 键 `KeyboardSleepResetDevices`、自检 `debug.regression_kb_test=4`（不睡眠的演练），以及入睡前重置的状态字段，包括 `Defects After Sleep Reset`。

**文档**
- 更正：短睡眠后也会卡死，不只是中长时间睡眠；更新真实唤醒的结果（键盘修复与 A、B 型修复都已在真实唤醒中生效）。

**核对**
- 离线回放新增 25 个场景（共 79 个）。

## [0.1.1] — 2026-12-19

第一个公开版本。根据两轮独立代码审阅修订（4 项高优先级、6 项中优先级），外加构建与检查的改进。

**HPD 模块**
- 只在已核对过的帧缓冲驱动上启用：加载时读驱动的 LC_UUID 对照白名单；不在名单里整个 HPD 模块不启用（boot-arg `-reghpdforce` 可越过，但仍要通过偏移核对）。
- 偏移核对的扫描范围收紧到"函数起点到下一个符号"。
- 新增 `HPDPortMask`（默认 0x2），只处理指定端口。
- B 型只在处理前端口状态就是 1 时触发；状态 2→1 是正常插入，交给苹果驱动。
- B 型恢复：D0 上电失败或 `'dpir'` 被拒就停；多显示路径时不强制 RecoverDPLink。
- 唤醒复查在帧缓冲控制器的工作循环内重新读状态再决定；只在真正发探测时才写 sinkCount 缓存，探测被拒则按原条件改回；按轮次管理探测额度，旧一轮回调不消耗新一轮额度；复查不再读 RecoverDPLink 计数。
- 挂钩在模块未完全启用时只调用原函数；短脉冲嵌套时完整保存和恢复上下文。
- 自检 3 改为纯只读；自检 1/2 只在第一个点亮的单路径目标端口上做，断电失败即停。
- 仅在 macOS 15（Darwin 24）加载。

**键盘模块**
- 重置后的核实要求是同一台设备：locationID 非 0 且相同、VID/PID 相同、有序列号时序列号相同、仍带键盘接口，并核对新描述符中的 VID/PID。
- 恢复判定更严格（描述符完整、GET_STATUS 返回 2 字节、`waitQuiet` 成功），HID 驱动是否挂上单独计数；结果分为 Recovered / Not Recovered / Unverified / Not Returned / Identity Mismatch 等。
- 配置首次读取时整体发布，读者不会看到一半的配置。
- 唤醒检查与自检使用两个独立的 thread_call；唤醒检查按"唤醒时刻 + 延迟"的绝对时间安排；进入睡眠时取消未执行的检查，迟到的旧回调直接跳过；睡眠开始后不再重置。
- 每台设备每次唤醒（两轮合计）最多重置 2 次。
- 扫描用的设备数组从栈上移到静态区（只在持有工作锁时使用），最深栈帧从约 2.9 KB 降到 0.7 KB。

**构建与检查**
- `build.sh` 每次清空中间文件；`ZERO_AR_DATE=1` 加上链接时不写调试符号（`-Xlinker -S`），同一份源码、同一工具链编译出的产物逐字节相同，与编译路径无关，也不含本机路径。
- `tools/check_all.sh` 改为严格模式，含反向测试；新增 `tools/replay.py`（54 个离线场景）、`tools/spancheck.py`。
- `build.sh` 首次运行时自动把 MacKernelSDK 与 Lilu 1.7.2 克隆到 `./deps`；新增 GitHub Actions 编译与离线回放。
- Lilu 依赖版本改为 1.7.2。

## [0.1.0] — 2026-12-18（未公开发布）

- 由 HPDFix 0.1.0（HDMI 唤醒黑屏）与 KBWakeReset 0.1.0（USB 键盘唤醒后卡死）合并而来，改名 Regression。
- HPD 模块：A 型重新连接、B 型链路恢复、唤醒后复查（覆盖 C 型）、三项自检。
- 键盘模块：不再只认某一型号，按"描述符可读、GET_STATUS 被 STALL"的特征检查所有 USB 键盘，只在命中时重新枚举并核实。
- 内核中的 STALL 码为 `0xe0005000`（用户态看到的 `0xe000404f` 是翻译后的旧码），两者都识别。

[0.1.1]: https://github.com/Radahn93/Regression/releases/tag/v0.1.1
