# Regression 设计说明：原理、逆向结果与实测

[English](DESIGN.md) | 简体中文

本文记录 Regression 两个模块所针对的问题、在苹果驱动里找到的机制、修复动作和安全措施。所有地址、偏移只对
AppleIntelCFLGraphicsFramebuffer 23.0.7（macOS 15.8.3 / 24H241）与 IOUSBHostFamily 1.2 核对过。

## 1. HDMI 唤醒黑屏（HPD 模块）

### 1.1 现象

NUC8i5BEK 的 HDMI 口由核显经板载 LSPCON（MegaChips，DP → HDMI 转换）输出，在帧缓冲里是端口 1（FB1）。
睡眠唤醒后偶发黑屏：系统已醒、显示器有信号输入但不点亮，关开一次显示器才亮。换一台显示器后从不出现。

### 1.2 机制

显示器唤醒时会把 HDMI 的 HPD 拉低 0.5–1 s，LSPCON 照实报告 DPCD sinkCount 1→0→1。
能否自己恢复，取决于**谁先看到 sinkCount 变成 0**：

- 热插拔中断（`invokeHotplugHandler`）自己先看到 0：按"移除"处理，端口状态改为 2（空转接头）；sinkCount 回到 1 时走"插入"，`InjectHPD` → 重新探测 → 点亮。
- 设模式后的状态检查（`getDisplayStatus` 的 "Empty dongle detected"）或唤醒探测先看到 0：它们只把缓存的 sinkCount 改成 0，端口状态仍是 1。sinkCount 回到 1 时，`invokeHotplugHandler` 只按端口状态判断"插入/移除"：状态 1 → "移除"；又因 HPD 为高 → `Returning as HPD is high` 直接返回。之后不再有事件，屏幕一直黑。

新显示器唤醒时 HPD 不抖动，所以不出问题。LSPCON 固件从 1.73 升级到 1.78 后误判照旧；失败日志里 AUX 读写和链路训练都成功，问题出在帧缓冲对这个变化的逻辑处理，不是信号故障。

### 1.3 相关函数与结构（23.0.7；macOS 26.7.5 的 24.0.5 偏移相同）

| 名称 | 说明 |
|---|---|
| `AppleIntelFramebufferController::invokeHotplugHandler(unsigned)` | 热插拔处理；"插入/移除"只看端口状态是否为 1 |
| `AppleIntelFramebufferController::invokeShortPulseHandler(unsigned)` | 短脉冲（HPD 保持高）；sinkCount 与缓存不同才调用热插拔处理 |
| `AppleIntelFramebufferController::InjectHPD(AppleIntelFramebuffer*)` | 通知上层重新探测 |
| `AppleIntelFramebufferController::SetDPPowerState(fb, state, path)` | 转换芯片上电（D0）/断电（D3） |
| `AppleIntelFramebuffer::setAttributeForConnection(int, 'dpir', 3)` | IOGraphics 的 ForceRetrain：检查链路状态，失锁则 RecoverDPLink |
| `AppleIntelFramebufferController::RecoverDPLink(fb)` | 重新设模式与链路训练 |
| `AppleIntelFramebufferController::GetDPSinkCount(fb, path, &n)` | 读硬件 sinkCount |
| 控制器 +0x2c08 | `AppleIntelFramebuffer *fb[4]` |
| 控制器 +0x2c28 | `int32 portState[4]`：0 无，1 已连接，2 空转接头（注意：没接东西的端口也可能是 1） |
| fb +0x1e0 | `fOnline` |
| fb +0xa014 | 缓存的 sinkCount |
| fb +0xb4f4 | RecoverDPLink 调用计数 |
| fb +0xb934 / +0xb938 | 显示路径数 / 路径数组；路径 +0x450 为端口号 |

### 1.4 三种黑屏与对应修复

| 类型 | 卡住时的状态 | 修复 |
|---|---|---|
| A | 短脉冲触发的热插拔里：端口状态 1、缓存 sinkCount 0、帧缓冲已离线 | 调用原函数前把端口状态改为 2，让苹果驱动按"插入"处理 → InjectHPD → 重新连接 |
| B（"06:50 型"） | 同上，但帧缓冲仍在线（state 1→1、sinkCount 0→1）；LSPCON 断过电，链路必须重训，而"插入"后的探测认为没有变化 | 在同一短脉冲上下文里 D0 上电 → `'dpir'` ForceRetrain；若苹果的链路检查认为正常（LSPCON 刚上电时常这样）且只有单条显示路径，强制 RecoverDPLink |
| C | 唤醒时显示器比帧缓冲慢：EDID 读失败 → 帧缓冲按"睡眠中显示器变了"先断开；本应接回来的热插拔事件发生在断开之前且被吞掉 | 唤醒后复查：每 1.5 s 一次、共 10 次；端口状态 1、离线、但硬件 sinkCount ≥ 1 → 把缓存改成真实值并 `requestProbe`，每轮最多 2 次 |

C 型是原显示器真实睡眠后最常见的情况。B 型在真实唤醒中经常被触发，但此时显示路径往往还没点亮，`'dpir'` 被拒绝，模块按设计停下，交给复查。

### 1.5 安全措施（0.1.1）

- **版本绑定**：Lilu 的 `onKextLoadForce` 回调给出的 `address` 就是驱动在内存中的 Mach-O 头（SystemKC 中 kmod_info.address 等于其 fileset 条目的 vmaddr，魔数 `feedfacf`）。加载时从这里读 LC_UUID，与白名单比较，不在名单里 HPD 模块不启用。
- **偏移核对**：在各函数的机器码里查找上述位移常量；扫描范围收紧到"函数起点到下一个符号"（23.0.7 为 hotplug 0xc4e、shortPulse 0x308、InjectHPD 0x188、setAttr 0xe94、RecoverDPLink 0x2f0），全部找到才启用对应功能。
- **只处理目标端口**（`HPDPortMask`）。
- **复查在控制器工作循环（命令门）内执行**：与短脉冲、热插拔处理同一串行上下文；进门后重新读状态，只在决定探测时写缓存，探测失败则在状态未变时改回。
- **入睡时停止复查**（0.1.3）：收到 `kIOMessageSystemWillSleep` 就作废当前一轮并停止安排；`kIOMessageSystemHasPoweredOn` 到达时另开完整的一轮，入睡取消则恢复。期间 A / B 型修复本身照常工作，只是不安排复查。
- 挂钩在模块未完全启用时只调用原函数；不改苹果驱动的任何指令。

### 1.6 实测

- 自检 `=2`：LSPCON 断电后苹果链路检查认为"正常"，强制 RecoverDPLink 后约 0.7 s 点亮——说明强制恢复这一步是必需的。
- 自检 `=1`：断电并清缓存后送入短脉冲，苹果驱动打出与真实失败完全相同的 `Event remove` → `Returning as HPD is high`，B 型判定成立，约 90 ms 后点亮。
- 真实唤醒（原显示器，0.1.0 / 0.1.1，有记录的 11 次）：7 次 C 型在唤醒后约 1.5 s 由复查自动点亮；1 次 A 型，修复后约 0.4 s 重新连接；1 次 B 型，画面通路已点亮，由强制 RecoverDPLink 直接恢复；2 次苹果驱动自己恢复（Hot_Plug 先看到 0），模块正确地没有插手。
- 另一台显示器：唤醒不抖 HPD，模块没有任何误动作。

## 2. USB 键盘唤醒后卡死（键盘模块）

### 2.1 现象与特征

某些睡眠之后（长短都有），ROG STRIX SCOPE RX 灯不亮、按键无反应；同时接着的另一把键盘正常。经 Hub 和直插主机都出现过；Windows 下不出现。卡死时：

- GET_DESCRIPTOR（设备描述符，18 字节）正常；
- 标准请求 GET_STATUS 被 STALL；
- 软件拔插（重新枚举）后立即恢复。

根因未定：可能是键盘固件在 macOS 的挂起/恢复序列下进入异常状态，也不能排除主机挂起时序或供电。

### 2.2 STALL 错误码

内核里 `IOUSBHostDevice::deviceRequest` 返回 `kUSBHostReturnPipeStalled = 0xe0005000`。用户态工具看到的 `0xe000404f`（`kIOUSBPipeStalled`）是 `AppleUSBHostUserClient::translateIOReturnToLegacy` 翻译后的旧码。只认后者的话，内核里的判据永远不会命中；模块两者都认。

### 2.3 IOUSBHostFamily 1.2 的约束（反编译）

- `IOUSBHostDevice::reset()` 要求设备处于打开状态（`isOpen(0)`），且不能在端口工作循环线程上调用。所以顺序是：打开会话 → reset → 关闭，与用户态 `ReEnumerateDevice` 走的是同一个 `reset()`。
- `open` 在命令门内执行，设备正在重置时失败；普通客户端得到的是 IOService 独占打开。模块只用普通 open，不抢占已被别的驱动独占的设备。
- `deviceRequest` 只拦截 SET_ADDRESS / SET_CONFIGURATION 等改变设备状态的请求；模块只发 IN 方向的 GET_DESCRIPTOR 与 GET_STATUS。
- 用到的虚函数槽位（open 0x5d0、close 0x5d8、deviceRequest 0xb38、reset 0xc38 等）由 `tools/vtcheck.py` 对照本机 BootKC 按名字核对。

### 2.4 流程

1. 系统唤醒后 3 s 和 12 s（按唤醒时刻计）各检查一轮：枚举 `IOUSBHostDevice`，选出带 HID 键盘接口（class 3、protocol 1）的设备和 `KeyboardExtraDevices`。
2. 打开会话，发 GET_DESCRIPTOR 与 GET_STATUS（各 500 ms 超时）；GET_STATUS 若 STALL，50 ms 后再问一次。
3. 只有"描述符完整 + GET_STATUS 两次都 STALL"才判为缺陷：在会话中 `reset()`，关闭会话。
4. 核实：8 s 内等同一端口出现新设备对象 → `waitQuiet` → 确认是同一台设备（locationID、VID/PID、序列号、键盘接口）→ 重新打开 → 描述符与 VID/PID、GET_STATUS 2 字节 → Recovered；另记 HID 驱动是否已挂上。
5. 只有确认是同一台且仍有同一缺陷时才再重置；每台设备每次唤醒最多 2 次。进入睡眠时取消未执行的检查，睡眠开始后不再重置。

### 2.5 实测

- 强制重置自检多轮：三台设备每台约 0.6 s 重新枚举，身份核对通过，状态字 0x2，HID 驱动已挂上，无任何失败。
- 真实卡死：有记录的 11 次唤醒里 2 次。两次都是唤醒后 3 s 检查时 GET_STATUS 连续两次 `0xe0005000`，重置后同一台设备分别在 1.6 s、0.6 s 内回来，键盘恢复可用。卡死期间按键叫不醒电脑。
- 与睡眠时长无关：同一次开机里，9.4 小时、5 分钟、20 分钟、10 小时四次睡眠依次为正常、卡死、正常、卡死。

### 2.6 入睡前重置（0.1.2，默认关闭）

2.4 的修复帮不了键盘叫醒电脑。入睡前重置是在系统还醒着时先重新枚举一次，期望刚连上的键盘能撑过这次睡眠。这还是待验证的假设，所以默认关闭，并用 `Defects After Sleep Reset` 统计失败次数。

- **拖住入睡**：系统发 `kIOMessageSystemWillSleep` 时，根电源域经 `IOService::pmTellClientWithResponse` 通知 general interest 的客户端（在 24.6.0 内核里核对过）。回调把 `IOPowerStateChangeNotification.returnValue` 设为非 0，内核就会等 `acknowledgeSleepWakeNotification(powerRef)`；设为 0 则不等。对这条通知，内核自己的上限是 30 s，即使申请得更短也一样，所以模块另设 8 s 定时器，到点无论重置是否完成都放行。迟到的放行带着旧序号，会被忽略。此时 USB 仍有电，驱动在这之后才断电。
- **流程**：回调只记下 powerRef 并启动线程任务。线程逐个检查目标键盘、重置、核实回来的是同一台（判据同 2.4，时限更短），再给系统最多 0.6 s 设置远程唤醒位，然后放行。所有路径最后都会放行。
- **时限**：最迟 8 s 放行；超过 2.5 s 不再发起新的重置；等进行中的检查最多 1 s；等设备回来最多 2 s、等驱动最多 1.5 s。中途被唤醒或入睡被取消就不再重置。
- 模块自己从不设置远程唤醒功能，只在日志里记录该位是否打开。

## 3. 离线回放

`tools/replay.py` 从源码中按 `// @replay-begin <名字>` / `// @replay-end <名字>` 标记抽出逻辑代码，
用模拟的 IOKit、USB 设备、时钟、thread_call、工作循环和私有字段编译运行，覆盖 96 个场景：

- 键盘 62 个（其中 30 个针对入睡前重置）：健康设备不动、单次 STALL 不动、被占用跳过、描述符异常不重置、换了设备不记恢复也不再重置、序列号/VID 不符、无 locationID、重置失败、设备不回来、每次唤醒上限、睡眠取消、旧回调不影响新唤醒、配置边界与原子发布等。
- HPD 34 个：A/B 判定（含 2→1 不算 B）、非目标端口不动、模块未启用只调原函数、嵌套上下文恢复、D0 失败停止、多路径不强制恢复、复查额度与轮次、探测失败回退缓存、自检只读、入睡时停止复查与唤醒后恢复等。
