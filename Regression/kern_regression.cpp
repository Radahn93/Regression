//
//  kern_regression.cpp
//  Regression — Lilu plugin（原 HPDFix 0.1.0 与 KBWakeReset 0.1.0 合并）
//
//  两个模块：
//    · HPD 模块（本文件）：修复 AppleIntelCFLGraphicsFramebuffer（板载 LSPCON 走 HDMI）唤醒后偶发黑屏。
//    · 键盘模块（kern_kbd.cpp）：唤醒后检查所有 USB 键盘，对"描述符可读、GET_STATUS 被 STALL"
//      这一缺陷（根因未定：键盘固件或挂起流程）做软件拔插（重新枚举）并核实恢复。
//  系统唤醒通知在插件启动后 5 s 注册，与显卡钩子是否装好无关；唤醒 / 即将睡眠时两个模块各自处理。
//  boot-args：-regressionoff 整体不加载；-regressiondbg 多记日志；-reghpdoff 只关 HPD 模块；
//  -regkboff 只关键盘模块；-reghpdforce 跳过帧缓冲 UUID 白名单（仅用于核对新系统版本）。
//
//  0.1.1（据独立审查修订）：HPD 部分只在已核对的帧缓冲二进制（UUID 白名单）上启用；只作用于目标端口
//  （Info.plist HPDPortMask，默认端口 1 = 板载 LSPCON 的 HDMI）；B 型只在处理前端口状态就是 1 时触发；
//  D0 上电失败即停止；多显示路径时不强制 RecoverDPLink；复查在控制器工作循环内复核状态、按轮次管理额度、
//  只在决定探测时写缓存且探测失败可回退；自检 3 纯读；挂钩未完全启用时包装函数只调原函数。
//
//  0.1.4：支持 macOS 26（26.7.5 / 25G450）。帧缓冲 24.0.5 与 23.0.7 逐函数对比：类大小、所用字段偏移、热插拔 / 短脉冲 /
//  链路恢复的逻辑都没变，只是编译器重排，因此只新增一条白名单和对应的扫描长度；不改任何修复行为。
//
//  0.1.3：即将睡眠时作废进行中的复查，直到唤醒（或入睡取消）才重新安排，不在入睡途中读硬件或发探测。
//
//  ===== HPD 模块 =====
//
//  显示器唤醒时会短暂拉低 HDMI 的 HPD，LSPCON 报 sinkCount 1→0→1。若"变成 0"先被
//  getDisplayStatus（设模式后的状态检查）或连接探测看到，它们把缓存的 sinkCount（fb+0xa014）
//  写成 0、让 LSPCON 断电（D3），却不更新控制器里的端口状态（controller+0x2c28+port*4，
//  1=已连接 2=空转接头）。sinkCount 回到 1 时，短脉冲处理函数调用 invokeHotplugHandler(port)，
//  后者只按端口状态判断：仍是 1 → "Event remove"，HPD 又是高的 → "Returning as HPD is high"，
//  什么都不做。之后分两种情况：
//
//  A 型（12-17 19:21、12-18 07:26/08:13/10:03）：之前的探测已把帧缓冲判为断开（fOnline=0）。
//    修复：把端口状态改成 2 再调用原函数 → 原函数给 LSPCON 上电、按"Event insert"处理并
//    InjectHPD → 探测得到 newOnline 1 ≠ fOnline 0 → 重新连接、设模式。与 12-17 06:57 自己恢复
//    的路径相同。
//
//  B 型（12-17 06:50）：没有探测看到 0，帧缓冲仍认为在线（fOnline=1），但 LSPCON 已断电、
//    链路失效。"按插入处理"对它无效（探测得到 1 = 1，不会设模式）。12-17 06:50:23.9 那次最终
//    是关开显示器后，短脉冲里的链路检查（setAttributeForConnection('dpir') → CheckLinkStatus）
//    报 "Link loss"，苹果自己调用 RecoverDPLink 重新设模式、训练链路才点亮。
//    修复：原函数照常返回后，在同一个短脉冲上下文里给 LSPCON 上电（SetDPPowerState 1），再发
//    'dpir' kIODPEventForceRetrain，走苹果自己的链路检查与恢复；若检查认为链路正常、没有恢复，
//    直接调用 RecoverDPLink。
//
//  C 型（12-18 11:09，HPDFix 上机后第一次真实唤醒）：唤醒时显示器还没准备好，EDID 读失败，
//    帧缓冲放弃点亮并置"睡眠中显示器变了"标记（fb+0xbaf4）；显示器随后回来（短脉冲卡在
//    "Returning"，路径未点亮，B 型的 'dpir' 被拒绝）；WindowServer 唤醒探测时因该标记直接判
//    "No display connected" → 断开，缓存 sinkCount 也被清 0。之后再无事件，一直黑。
//
//  复查（覆盖 C 型，兼做 A/B 的兜底）：系统唤醒后、以及每次 A/B 动作后，每 1.5 s 查一次、共 10 次。
//    端口状态 1、帧缓冲离线（fOnline=0），而在控制器工作循环上用 GetDPSinkCount 读到硬件
//    sinkCount ≥ 1（显示器其实在）→ 把缓存 sinkCount 改成实际值，调用
//    fb->requestProbe(kIOFBUserRequestProbe)——与原状态栏工具第 1 步相同（12-18 07:26 用它点亮过
//    同样的状态），每个端口最多两次。只查出现过短脉冲的端口（LSPCON），不碰没接东西的端口。
//
//  自检：sudo sysctl debug.regression_hpd_test=1 —— 在控制器工作循环上让 LSPCON 断电并把缓存 sinkCount
//    写成 0（重现 06:50 时 getDisplayStatus 做的事），0.6 s 后送入一次短脉冲，看能否自己恢复；
//    =2 —— 同样断电后直接执行 B 型的恢复动作；=3 —— 只读：各端口状态与硬件 sinkCount。
//
//  其他情况一律原样放行。不改磁盘上的苹果驱动文件；通过 Lilu 在运行时挂钩上述两个函数入口。
//  加载时先核对帧缓冲二进制的 UUID（白名单），再在各函数自身范围内核对所用结构偏移：
//  A 型所需的核对失败则整体不启用，B 型 / 复查所需的核对失败则只关闭对应部分。
//
//  AppleIntelCFLGraphicsFramebuffer 23.0.7（macOS 15.8.3）SystemKC 内未滑动地址，仅供对照；
//  运行时一律按符号解析：
//    0x140dbe66  AppleIntelFramebufferController::invokeShortPulseHandler(unsigned int)
//    0x140db218  AppleIntelFramebufferController::invokeHotplugHandler(unsigned int)
//    0x140dc80c  AppleIntelFramebufferController::InjectHPD(AppleIntelFramebuffer*)
//    0x14088d60  AppleIntelFramebufferController::SetDPPowerState(AppleIntelFramebuffer*, u8, AppleIntelDisplayPath*)
//    0x140a5fe0  AppleIntelFramebuffer::setAttributeForConnection(int, unsigned int, unsigned long)
//    0x1408d1b8  AppleIntelFramebufferController::RecoverDPLink(AppleIntelFramebuffer*)
//    0x140bc518  AppleIntelFramebufferController::getWorkLoop()
//    0x1408b810  AppleIntelFramebufferController::GetDPSinkCount(AppleIntelFramebuffer*, AppleIntelDisplayPath*, u8*)
//  24.0.5（macOS 26.7.5）对应地址：短脉冲 0x13e409a4、热插拔 0x13e3fd36、InjectHPD 0x13e4134a、SetDPPowerState 0x13dedcf0、
//    setAttributeForConnection 0x13e0af76、RecoverDPLink 0x13df2126
//

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include "kern_kbd.hpp"
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <stdarg.h>

extern "C" thread_t current_thread(void);

namespace {

// AppleIntelFramebufferController
constexpr uint32_t kOffFbArray    = 0x2c08;  // AppleIntelFramebuffer *fb[4]
constexpr uint32_t kOffPortState  = 0x2c28;  // int32 portState[4]: 0 无, 1 已连接, 2 空转接头
// AppleIntelFramebuffer
constexpr uint32_t kOffOnline     = 0x1e0;   // fOnline (u8)
constexpr uint32_t kOffSinkCache  = 0xa014;  // fDPCDParams.SinkCount (u8)
constexpr uint32_t kOffRecoverCnt = 0xb4f4;  // RecoverDPLink 调用计数 (u32)
constexpr uint32_t kOffPathCount  = 0xb934;  // 显示路径数 (u32)
constexpr uint32_t kOffPaths      = 0xb938;  // AppleIntelDisplayPath *paths[]
// AppleIntelDisplayPath
constexpr uint32_t kOffPathPort   = 0x450;   // 端口号 (u8)

constexpr uint32_t kMaxPorts = 4;
constexpr uint32_t kMaxPaths = 8;
constexpr uint32_t kDefaultTargetMask = 0x2;           // 端口 1：NUC8 板载 LSPCON（HDMI）

// 已核对的帧缓冲二进制：LC_UUID，以及偏移核对的扫描长度（该二进制里各函数到下一符号的距离，只在函数自身范围内找）。
// 系统更新后 UUID 变了，HPD 部分自动停用，键盘部分照常。上面的结构偏移对表里每个版本都成立。
struct VerifiedFb {
	uint8_t uuid[16];
	size_t spanHotplug, spanShortPulse, spanInjectHPD, spanSetAttr, spanRecover;
};
constexpr VerifiedFb kVerifiedFbs[] {
	// AppleIntelCFLGraphicsFramebuffer 23.0.7，macOS 15.8.3（24H241）
	{{0x6A, 0x12, 0x9C, 0x83, 0x8F, 0xE9, 0x34, 0xFD, 0x92, 0x47, 0x7C, 0x48, 0x88, 0xAA, 0xEB, 0x31}, 0xc4e, 0x308, 0x188, 0xe94, 0x2f0},
	// AppleIntelCFLGraphicsFramebuffer 24.0.5，macOS 26.7.5（25G450）
	{{0x3B, 0x89, 0x17, 0x3A, 0x31, 0x98, 0x39, 0x07, 0xA0, 0x52, 0x34, 0x25, 0x0A, 0x03, 0xA9, 0x23}, 0xc6e, 0x308, 0x188, 0xe86, 0x2f0},
};
// -reghpdforce 用于名单外的版本时的扫描长度：取各项最小值
constexpr VerifiedFb kFallbackFb {{}, 0xc4e, 0x308, 0x188, 0xe86, 0x2f0};
constexpr uint32_t kAttrDPIRQ = 0x64706972;           // 'dpir' kConnectionHandleDisplayPortEvent
constexpr uint64_t kDPEventForceRetrain = 3;          // kIODPEventForceRetrain
constexpr IOOptionBits kUserRequestProbe = 0x00000001; // kIOFBUserRequestProbe

constexpr const char *kSymShortPulse = "__ZN31AppleIntelFramebufferController23invokeShortPulseHandlerEj";
constexpr const char *kSymHotplug    = "__ZN31AppleIntelFramebufferController20invokeHotplugHandlerEj";
constexpr const char *kSymInjectHPD  = "__ZN31AppleIntelFramebufferController9InjectHPDEP21AppleIntelFramebuffer";
constexpr const char *kSymSetDPPower = "__ZN31AppleIntelFramebufferController15SetDPPowerStateEP21AppleIntelFramebufferhP21AppleIntelDisplayPath";
constexpr const char *kSymSetAttr    = "__ZN21AppleIntelFramebuffer25setAttributeForConnectionEijm";
constexpr const char *kSymRecover    = "__ZN31AppleIntelFramebufferController13RecoverDPLinkEP21AppleIntelFramebuffer";
constexpr const char *kSymGetWL      = "__ZN31AppleIntelFramebufferController11getWorkLoopEv";
constexpr const char *kSymController = "_gController";
constexpr const char *kSymGetSink    = "__ZN31AppleIntelFramebufferController14GetDPSinkCountEP21AppleIntelFramebufferP21AppleIntelDisplayPathPh";

using t_setDPPower  = int (*)(void *ctrl, void *fb, uint8_t state, void *path);
using t_setAttr     = IOReturn (*)(void *fb, int32_t connectIndex, uint32_t attribute, uintptr_t value);
using t_recover     = int (*)(void *ctrl, void *fb);
using t_getWorkLoop = IOWorkLoop *(*)(void *ctrl);
using t_getSinkCount = int (*)(void *ctrl, void *fb, void *path, uint8_t *count);

const char *pathFB[] {
	"/System/Library/Extensions/AppleIntelCFLGraphicsFramebuffer.kext/Contents/MacOS/AppleIntelCFLGraphicsFramebuffer",
};

KernelPatcher::KextInfo kextFB {
	"com.apple.driver.AppleIntelCFLGraphicsFramebuffer", pathFB, arrsize(pathFB), {true}, {}, KernelPatcher::KextInfo::Unloaded
};

struct State {
	bool active {false};          // A 型修复（挂钩）已启用
	bool linkRestore {false};     // B 型修复已启用
	bool selfTest {false};        // 自检可用
	bool watch {false};           // 复查可用
	bool verbose {false};
	bool forceFb {false};         // -reghpdforce：跳过 UUID 白名单
	bool fbVerified {false};
	char fbUUID[40] {"(not loaded)"};
	uint32_t targetMask {kDefaultTargetMask};
	const char *status {"waiting for AppleIntelCFLGraphicsFramebuffer"};
	mach_vm_address_t orgShortPulse {0};
	mach_vm_address_t orgHotplug {0};
	t_setDPPower setDPPower {nullptr};
	t_setAttr setAttr {nullptr};
	t_recover recover {nullptr};
	t_getWorkLoop getWorkLoop {nullptr};
	t_getSinkCount getSinkCount {nullptr};
	void **gController {nullptr};
	// 当前短脉冲上下文（短脉冲与热插拔都在控制器工作循环上串行执行）
	thread_t spThread {nullptr};
	uint32_t spPort {0xffffffff};
	uint8_t *pendingFb {nullptr};
	uint32_t pendingPort {0};
	uint32_t portMask {0};        // 出现过短脉冲的端口
	// 计数
	uint32_t shortPulses {0};
	uint32_t hotplugTotal {0};
	uint32_t hotplugFromShortPulse {0};
	uint32_t fixA {0};
	uint32_t fixB {0};
	uint32_t recoverRuns {0};
	uint32_t watchdogProbes {0};
	uint32_t probeErrors {0};
	uint32_t cacheReverts {0};
	uint32_t selfTests {0};
	uint32_t wakes {0};
	// 复查（wdLock 保护；wdGen 每次安排递增，旧回调据此放弃）
	thread_call_t wdCall {nullptr};
	IOSimpleLock *wdLock {nullptr};
	uint32_t wdGen {0};
	uint32_t wdChecksLeft {0};
	uint32_t wdProbes[kMaxPorts] {};
	const char *wdWhy {""};
	bool wdAsleep {false};        // 已收到"即将睡眠"、还没收到唤醒 / 入睡取消：不安排复查
	uint32_t wdCancelled {0};     // 因入睡而作废的复查轮数
	// 唤醒通知
	thread_call_t initCall {nullptr};
	uint32_t initTries {0};
	IONotifier *pmNotifier {nullptr};
	// 发布 / 自检
	thread_call_t publishCall {nullptr};
	uint32_t publishTries {0};
	thread_call_t testCall {nullptr};
} g;

// ---------------------------------------------------------------------------------------------
// 日志环（OpenCore 注入的 kext，IOLog 不进统一日志；最近 48 行发布到 ioreg）
// ---------------------------------------------------------------------------------------------

constexpr size_t kLogLines = 48;
constexpr size_t kLogLen = 176;
char logRing[kLogLines][kLogLen];
uint32_t logHead = 0, logCount = 0;
IOSimpleLock *logLock = nullptr;

__attribute__((format(printf, 1, 2)))
void logLine(const char *fmt, ...) {
	char buf[kLogLen];
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	int n = snprintf(buf, sizeof(buf), "%llu.%03llu ", ns / 1000000000ULL, (ns / 1000000ULL) % 1000ULL);
	if (n < 0) n = 0;
	va_list va;
	va_start(va, fmt);
	vsnprintf(buf + n, sizeof(buf) - static_cast<size_t>(n), fmt, va);
	va_end(va);
	if (logLock) {   // 锁分配失败时只走系统日志，不写环
		IOSimpleLockLock(logLock);
		strlcpy(logRing[logHead], buf, kLogLen);
		logHead = (logHead + 1) % kLogLines;
		if (logCount < kLogLines) logCount++;
		IOSimpleLockUnlock(logLock);
	}
	SYSLOG("regression", "hpd: %s", buf);
}

#define NUM(v) OSNumber::withNumber(static_cast<unsigned long long>(v), 32)

void setObj(OSDictionary *d, const char *k, OSObject *o) {
	if (o) { d->setObject(k, o); o->release(); }
}

void publishThread(thread_call_param_t, thread_call_param_t) {
	IOService *svc = ADDPR(selfInstance);
	if (!svc) {
		if (++g.publishTries < 30 && g.publishCall) {
			uint64_t dl;
			clock_interval_to_deadline(2, kSecondScale, &dl);
			thread_call_enter_delayed(g.publishCall, dl);
		}
		return;
	}
	OSDictionary *d = OSDictionary::withCapacity(16);
	if (!d) return;
	setObj(d, "Version", OSString::withCString(xStringify(MODULE_VERSION)));
	setObj(d, "Status", OSString::withCString(g.status));
	setObj(d, "Framebuffer UUID", OSString::withCString(g.fbUUID));
	setObj(d, "Framebuffer Verified", OSNumber::withNumber(g.fbVerified ? 1ULL : 0ULL, 8));
	setObj(d, "Target Port Mask", NUM(g.targetMask));
	setObj(d, "Active", OSNumber::withNumber(g.active ? 1ULL : 0ULL, 8));
	setObj(d, "Link Restore Enabled", OSNumber::withNumber(g.linkRestore ? 1ULL : 0ULL, 8));
	setObj(d, "Self Test Available", OSNumber::withNumber(g.selfTest ? 1ULL : 0ULL, 8));
	setObj(d, "Post Check Enabled", OSNumber::withNumber(g.watch ? 1ULL : 0ULL, 8));
	setObj(d, "Wake Notifications", OSNumber::withNumber(g.pmNotifier ? 1ULL : 0ULL, 8));
	setObj(d, "Wakes Seen", NUM(g.wakes));
	setObj(d, "Short Pulses", NUM(g.shortPulses));
	setObj(d, "Hotplug Calls", NUM(g.hotplugTotal));
	setObj(d, "Hotplug From Short Pulse", NUM(g.hotplugFromShortPulse));
	setObj(d, "Fix A Reconnect", NUM(g.fixA));
	setObj(d, "Fix B Link Restore", NUM(g.fixB));
	setObj(d, "RecoverDPLink Runs", NUM(g.recoverRuns));
	setObj(d, "Watchdog Probes", NUM(g.watchdogProbes));
	setObj(d, "Probe Errors", NUM(g.probeErrors));
	setObj(d, "Cache Reverts", NUM(g.cacheReverts));
	setObj(d, "Post Checks Cancelled", NUM(g.wdCancelled));
	setObj(d, "Self Tests", NUM(g.selfTests));
	OSArray *a = logLock ? OSArray::withCapacity(kLogLines) : nullptr;
	auto copy = logLock ? static_cast<char (*)[kLogLen]>(IOMalloc(sizeof(logRing))) : nullptr;   // 不放栈上（8 KB）
	if (a && copy) {
		uint32_t cnt, head;
		IOSimpleLockLock(logLock);
		cnt = logCount; head = logHead;
		memcpy(copy, logRing, sizeof(logRing));
		IOSimpleLockUnlock(logLock);
		for (uint32_t i = 0; i < cnt; i++) {
			uint32_t idx = (head + kLogLines - cnt + i) % kLogLines;
			if (OSString *s = OSString::withCString(copy[idx])) { a->setObject(s); s->release(); }
		}
		d->setObject("Log", a);
	}
	if (copy) IOFree(copy, sizeof(logRing));
	if (a) a->release();
	svc->setProperty("HPD", d);
	d->release();
}

void schedulePublish() {
	if (g.publishCall) thread_call_enter(g.publishCall);
}

// ---------------------------------------------------------------------------------------------
// 结构访问
// ---------------------------------------------------------------------------------------------

uint8_t *fbFor(void *ctrl, uint32_t port) {
	return *reinterpret_cast<uint8_t **>(static_cast<uint8_t *>(ctrl) + kOffFbArray + port * 8);
}

volatile int32_t *stateFor(void *ctrl, uint32_t port) {
	return reinterpret_cast<volatile int32_t *>(static_cast<uint8_t *>(ctrl) + kOffPortState + port * 4);
}

uint8_t *pathFor(uint8_t *fb, uint32_t port, int32_t &idx) {
	uint32_t n = *reinterpret_cast<uint32_t *>(fb + kOffPathCount);
	if (n > kMaxPaths) n = kMaxPaths;
	for (uint32_t i = 0; i < n; i++) {
		auto p = *reinterpret_cast<uint8_t **>(fb + kOffPaths + i * 8);
		if (p && p[kOffPathPort] == port) { idx = static_cast<int32_t>(i); return p; }
	}
	return nullptr;
}

uint32_t recoverCount(uint8_t *fb) {
	return *reinterpret_cast<volatile uint32_t *>(fb + kOffRecoverCnt);
}

// ---------------------------------------------------------------------------------------------
// 复查（0.1.1）：唤醒后、每次 A/B 动作后，每 1.5 s 一次、共 10 次；只查目标端口里出现过短脉冲的端口。
// 进入控制器工作循环后重新取帧缓冲、复核"端口状态 1 且帧缓冲离线"，读硬件 sinkCount。只有显示器确实在、
// 且本周期还有探测额度时，才把缓存 sinkCount 改成实际值并返回"需要探测"；出门后若帧缓冲已上线就不探测；
// 探测失败时，若缓存仍是我们写的值且状态未变，就改回原值（保留之后短脉冲识别变化的机会）。
// 每次唤醒开始新周期（每端口 2 次探测额度）；周期进行中的 A/B 只延长检查次数、不重置额度。
// 复查代号 wdGen 每次安排都递增：旧回调在门内或出门后发现代号变了就放弃，不动新周期的计数。
// ---------------------------------------------------------------------------------------------

// @replay-begin hpd-watch
constexpr uint32_t kWatchChecks = 10;
constexpr uint32_t kWatchIntervalMs = 1500;
constexpr uint32_t kProbesPerCycle = 2;

void *currentController() { return g.gController ? *g.gController : nullptr; }

void armWatchdog(uint32_t checks, const char *why, bool newCycle) {
	if (!g.wdCall || !g.watch || !g.wdLock) return;
	IOSimpleLockLock(g.wdLock);
	if (g.wdAsleep) {   // 入睡途中、唤醒通知之前的 A/B 动作：不安排，唤醒通知到达时会另开完整的一轮
		IOSimpleLockUnlock(g.wdLock);
		return;
	}
	if (newCycle || g.wdChecksLeft == 0) {
		for (auto &n : g.wdProbes) n = 0;
		g.wdChecksLeft = checks;
	} else if (checks > g.wdChecksLeft) {
		g.wdChecksLeft = checks;
	}
	g.wdWhy = why;
	__atomic_add_fetch(&g.wdGen, 1, __ATOMIC_RELEASE);
	uint64_t dl;
	clock_interval_to_deadline(kWatchIntervalMs, kMillisecondScale, &dl);
	thread_call_enter_delayed(g.wdCall, dl);
	IOSimpleLockUnlock(g.wdLock);
}

// 即将睡眠：作废进行中的一轮、取消定时。代号递增后，已在执行的回调在门内或探测前会发现过期而放弃。不阻塞
void suspendWatchdog() {
	if (!g.wdCall || !g.wdLock) return;
	IOSimpleLockLock(g.wdLock);
	g.wdAsleep = true;
	if (g.wdChecksLeft > 0) {
		g.wdChecksLeft = 0;
		g.wdCancelled++;
	}
	__atomic_add_fetch(&g.wdGen, 1, __ATOMIC_RELEASE);
	thread_call_cancel(g.wdCall);
	IOSimpleLockUnlock(g.wdLock);
}

// 唤醒或入睡取消：允许重新安排。返回此前是否处于入睡状态
bool resumeWatchdog() {
	if (!g.wdLock) return false;
	IOSimpleLockLock(g.wdLock);
	bool was = g.wdAsleep;
	g.wdAsleep = false;
	IOSimpleLockUnlock(g.wdLock);
	return was;
}

enum WdResult : int { kWdNone, kWdStale, kWdNoFb, kWdOnline, kWdNotOurs, kWdNoPath, kWdReadErr, kWdNoSink, kWdBudget, kWdProbe, kWdRead };

struct WdQuery {
	uint32_t gen {0};
	uint32_t port {0};
	bool readOnly {false};      // 自检 3：只读，不改任何东西
	bool allowProbe {false};
	int result {kWdNone};
	int32_t state {0};
	uint8_t online {0};
	uint8_t cache {0};
	uint8_t hw {0};
	uint8_t oldCache {0};
	uint8_t newCache {0};
	bool reverted {false};
	uint8_t *fb {nullptr};      // kWdProbe 时已 retain，调用者负责 release
};

// 在控制器工作循环上执行（与短脉冲 / 热插拔处理串行）
IOReturn wdCheckGated(OSObject *target, void *arg, void *, void *, void *) {
	auto q = static_cast<WdQuery *>(arg);
	if (!q->readOnly && __atomic_load_n(&g.wdGen, __ATOMIC_ACQUIRE) != q->gen) { q->result = kWdStale; return kIOReturnSuccess; }
	uint8_t *fb = fbFor(target, q->port);
	if (!fb) { q->result = kWdNoFb; return kIOReturnSuccess; }
	q->state = *stateFor(target, q->port);
	q->online = fb[kOffOnline];
	q->cache = fb[kOffSinkCache];
	if (!q->readOnly && !(q->state == 1 && q->online == 0)) { q->result = q->online ? kWdOnline : kWdNotOurs; return kIOReturnSuccess; }
	int32_t idx = -1;
	uint8_t *path = pathFor(fb, q->port, idx);
	if (!path) { q->result = kWdNoPath; return kIOReturnSuccess; }
	uint8_t cnt = 0;
	if (g.getSinkCount(target, fb, path, &cnt) != 0) { q->result = kWdReadErr; return kIOReturnSuccess; }
	q->hw = cnt;
	if (q->readOnly) { q->result = kWdRead; return kIOReturnSuccess; }
	if (cnt == 0) { q->result = kWdNoSink; return kIOReturnSuccess; }
	if (!q->allowProbe) { q->result = kWdBudget; return kIOReturnSuccess; }
	q->oldCache = q->cache;
	q->newCache = cnt;
	fb[kOffSinkCache] = cnt;            // 探测前把缓存改成实际值（C 型修复所需）
	reinterpret_cast<OSObject *>(fb)->retain();
	q->fb = fb;
	q->result = kWdProbe;
	return kIOReturnSuccess;
}

// 探测失败或作废时：缓存仍是我们写的值、对象与状态未变，才改回原值
IOReturn wdRevertGated(OSObject *target, void *arg, void *, void *, void *) {
	auto q = static_cast<WdQuery *>(arg);
	uint8_t *fb = fbFor(target, q->port);
	if (fb && fb == q->fb && fb[kOffSinkCache] == q->newCache && fb[kOffOnline] == 0 && *stateFor(target, q->port) == 1) {
		fb[kOffSinkCache] = q->oldCache;
		q->reverted = true;
	}
	return kIOReturnSuccess;
}

void watchdogThread(thread_call_param_t, thread_call_param_t) {
	if (!g.wdLock) return;
	IOSimpleLockLock(g.wdLock);
	uint32_t gen = g.wdGen, left = g.wdChecksLeft;
	uint32_t used[kMaxPorts];
	for (uint32_t p = 0; p < kMaxPorts; p++) used[p] = g.wdProbes[p];
	const char *why = g.wdWhy;
	IOSimpleLockUnlock(g.wdLock);
	if (left == 0) return;
	bool last = left <= 1;
	bool stale = false;
	void *ctrl = currentController();
	IOWorkLoop *wl = ctrl ? g.getWorkLoop(ctrl) : nullptr;
	if (!ctrl || !wl) {
		logLine("check (%s): framebuffer controller not available%s", why, last ? " - check cycle ended" : " - will retry");
	} else {
		uint32_t ports = g.portMask & g.targetMask;
		for (uint32_t p = 0; p < kMaxPorts && !stale; p++) {
			if (!(ports & (1u << p))) continue;
			WdQuery q;
			q.gen = gen;
			q.port = p;
			q.allowProbe = used[p] < kProbesPerCycle;
			wl->runAction(wdCheckGated, static_cast<OSObject *>(ctrl), &q);
			switch (q.result) {
				case kWdStale:
					stale = true;
					break;
				case kWdProbe: {
					IOSimpleLockLock(g.wdLock);
					bool current = g.wdGen == gen;
					if (current) used[p] = ++g.wdProbes[p];
					IOSimpleLockUnlock(g.wdLock);
					if (!current) {
						stale = true;
						wl->runAction(wdRevertGated, static_cast<OSObject *>(ctrl), &q);
						if (q.reverted) g.cacheReverts++;
					} else if (q.fb[kOffOnline] != 0) {
						logLine("check (%s) port %u: framebuffer came online on its own before the probe - not probing", why, p);
					} else {
						g.watchdogProbes++;
						logLine("check (%s) port %u: state=1 and framebuffer offline, but sink present (hw sinkCount=%u) -> requestProbe (try %u)",
						        why, p, q.hw, used[p]);
						IOReturn pr = reinterpret_cast<IOService *>(q.fb)->requestProbe(kUserRequestProbe);
						if (pr != kIOReturnSuccess) {
							g.probeErrors++;
							wl->runAction(wdRevertGated, static_cast<OSObject *>(ctrl), &q);
							if (q.reverted) g.cacheReverts++;
							logLine("check port %u: requestProbe returned 0x%x; cached sinkCount %s", p, pr,
							        q.reverted ? "restored" : "left as is (changed meanwhile)");
						}
					}
					reinterpret_cast<OSObject *>(q.fb)->release();
					break;
				}
				case kWdBudget:
					if (last) logLine("check (%s) port %u: still offline with sink present after %u probes - giving up", why, p, kProbesPerCycle);
					break;
				case kWdOnline:
					if (last) logLine("check (%s) port %u: state=%d online=%u sinkCount=%u", why, p, q.state, q.online, q.cache);
					break;
				default:
					if (last || g.verbose)
						logLine("check (%s) port %u: state=%d online=%u sinkCount=%u hw=%u - nothing to do (%d)", why, p, q.state, q.online, q.cache, q.hw, q.result);
					break;
			}
		}
	}
	if (!stale) {   // 代号变了说明新一轮已安排，不动它的计数
		IOSimpleLockLock(g.wdLock);
		if (g.wdGen == gen && g.wdChecksLeft > 0) {
			g.wdChecksLeft--;
			if (g.wdChecksLeft > 0) {
				uint64_t dl;
				clock_interval_to_deadline(kWatchIntervalMs, kMillisecondScale, &dl);
				thread_call_enter_delayed(g.wdCall, dl);
			}
		}
		IOSimpleLockUnlock(g.wdLock);
	}
	schedulePublish();
}
// @replay-end hpd-watch

// 系统电源通知：唤醒 → 启动复查；即将睡眠 → 停止复查；入睡取消 → 恢复
// @replay-begin hpd-pm
IOReturn pmHandler(void *, void *, UInt32 messageType, IOService *, void *arg, vm_size_t argSize) {
	if (messageType == kIOMessageSystemHasPoweredOn) {
		g.wakes++;
		resumeWatchdog();
		armWatchdog(kWatchChecks, "wake", true);   // HPD 模块未启用时 armWatchdog 直接返回
		kbd::onWake();
	} else if (messageType == kIOMessageSystemWillSleep) {
		suspendWatchdog();
		// 立即返回。只有打开了入睡前重置（默认关）才请内核等一会儿，由键盘模块做完后放行
		auto note = argSize >= sizeof(IOPowerStateChangeNotification) ? static_cast<IOPowerStateChangeNotification *>(arg) : nullptr;
		uint32_t waitUs = kbd::onSleep(note ? note->powerRef : nullptr);
		if (note && waitUs) note->returnValue = waitUs;
	} else if (messageType == kIOMessageSystemWillNotSleep) {
		if (resumeWatchdog()) armWatchdog(kWatchChecks, "sleep cancelled", false);
		kbd::onSleepCancelled();
	}
	return kIOReturnSuccess;
}
// @replay-end hpd-pm

void initThread(thread_call_param_t, thread_call_param_t) {
	if (g.pmNotifier) return;
	auto root = reinterpret_cast<IOService *>(IOService::getPMRootDomain());
	if (root) g.pmNotifier = root->registerInterest(gIOGeneralInterest, pmHandler, nullptr, nullptr);
	if (!g.pmNotifier) {
		if (++g.initTries < 30 && g.initCall) {
			uint64_t dl;
			clock_interval_to_deadline(2, kSecondScale, &dl);
			thread_call_enter_delayed(g.initCall, dl);
		} else {
			logLine("wake notifications could not be registered - no post-wake checks");
			kbd::setWakeNotifications(false, true);
			schedulePublish();
		}
		return;
	}
	// 此时显卡驱动可能还没加载：HPD 复查是否启用在每次唤醒时按 g.watch 判断，这里不报它的状态
	logLine("wake notifications registered (HPD post-check + keyboard module)");
	kbd::setWakeNotifications(true, false);
	schedulePublish();
}

// ---------------------------------------------------------------------------------------------
// B 型恢复：LSPCON 上电 → 'dpir' ForceRetrain（苹果的链路检查与 RecoverDPLink）→ 必要时直接 RecoverDPLink
// 必须在控制器工作循环上下文里调用（短脉冲处理函数内，或 runAction）。
// ---------------------------------------------------------------------------------------------

// @replay-begin hpd-restore
bool restoreLink(void *ctrl, uint8_t *fb, uint32_t port, const char *why) {
	int32_t idx = -1;
	uint8_t *path = pathFor(fb, port, idx);
	if (!path) {
		logLine("%s port %u: no display path for this port - link restore skipped", why, port);
		return false;
	}
	int pr = g.setDPPower(ctrl, fb, 1, path);
	if (pr != 0) {   // 上电失败：后续步骤都依赖它，停止
		logLine("%s port %u: dongle D0 failed (rc %d) - link restore stopped, left to the post-check", why, port, pr);
		return false;
	}
	uint32_t before = recoverCount(fb);
	uint64_t ev = kDPEventForceRetrain;
	IOReturn ar = g.setAttr(fb, idx, kAttrDPIRQ, reinterpret_cast<uintptr_t>(&ev));
	uint32_t after = recoverCount(fb);
	if (after != before) {
		g.recoverRuns++;
		logLine("%s port %u: dongle D0 ok; link check found link loss -> Apple RecoverDPLink ran (dpir rc 0x%x, count %u)", why, port, ar, after);
		return ar == kIOReturnSuccess;
	}
	if (ar != kIOReturnSuccess) {
		// 'dpir' 只对 DP 类型且处于活动状态的路径生效；不满足时不强行恢复
		logLine("%s port %u: dongle D0 ok; dpir rejected (0x%x): display path not lit (or not DP) - left to the post-check", why, port, ar);
		return false;
	}
	// RecoverDPLink 只接收帧缓冲、按其第一条显示路径重设模式：只有单路径且就是这条时才强制
	uint32_t paths = *reinterpret_cast<volatile uint32_t *>(fb + kOffPathCount);
	if (paths != 1 || idx != 0) {
		logLine("%s port %u: link check said OK, but framebuffer has %u display path(s) (this is #%d) - forced RecoverDPLink skipped", why, port, paths, idx);
		return false;
	}
	int rr = g.recover(ctrl, fb);
	g.recoverRuns++;
	logLine("%s port %u: dongle D0 ok; link check said OK -> RecoverDPLink forced, rc 0x%x", why, port, rr);
	return rr == 0;
}
// @replay-end hpd-restore

// ---------------------------------------------------------------------------------------------
// 挂钩
// ---------------------------------------------------------------------------------------------

// @replay-begin hpd-hooks
bool isTargetPort(uint32_t port) { return port < kMaxPorts && (g.targetMask & (1u << port)); }

void wrapShortPulse(void *ctrl, uint32_t port) {
	if (!g.active) {   // 挂钩未完全启用（或部分安装后失败）：只调原函数
		FunctionCast(wrapShortPulse, g.orgShortPulse)(ctrl, port);
		return;
	}
	g.shortPulses++;
	if (port < kMaxPorts) g.portMask |= 1u << port;
	// 保存完整上下文（嵌套时恢复）
	thread_t prevThread = g.spThread;
	uint32_t prevPort = g.spPort;
	uint8_t *prevPendingFb = g.pendingFb;
	uint32_t prevPendingPort = g.pendingPort;
	g.spThread = current_thread();
	g.spPort = port;
	g.pendingFb = nullptr;
	FunctionCast(wrapShortPulse, g.orgShortPulse)(ctrl, port);
	uint8_t *fb = g.pendingFb;
	uint32_t pendingPort = g.pendingPort;
	g.spThread = prevThread;
	g.spPort = prevPort;
	g.pendingFb = prevPendingFb;
	g.pendingPort = prevPendingPort;
	if (fb && pendingPort == port && isTargetPort(port)) {
		restoreLink(ctrl, fb, port, "fix B");
		armWatchdog(kWatchChecks, "fix B", false);
		schedulePublish();
	}
}

void wrapHotplug(void *ctrl, uint32_t port) {
	if (!g.active) {
		FunctionCast(wrapHotplug, g.orgHotplug)(ctrl, port);
		return;
	}
	g.hotplugTotal++;
	bool fromShortPulse = port < kMaxPorts && g.spThread == current_thread() && g.spPort == port;
	bool target = isTargetPort(port);
	uint8_t *fb = (fromShortPulse && target) ? fbFor(ctrl, port) : nullptr;
	if (!fb) {
		FunctionCast(wrapHotplug, g.orgHotplug)(ctrl, port);
		if (g.verbose) {
			logLine("port %u: hotplug (%s) - untouched", port, !fromShortPulse ? "not from short pulse" : (!target ? "not a target port" : "no framebuffer"));
			schedulePublish();
		}
		return;
	}
	g.hotplugFromShortPulse++;
	volatile int32_t *state = stateFor(ctrl, port);
	int32_t st0 = *state;
	unsigned sink0 = fb[kOffSinkCache], online0 = fb[kOffOnline];

	// A 型：端口仍记为已连接、缓存 sinkCount 为 0、帧缓冲已判离线 → 按插入处理。
	// （B 型修复未启用时，对 online0 == 1 也退回 A 型的做法。）
	bool fixA = st0 == 1 && sink0 == 0 && (online0 == 0 || !g.linkRestore);
	if (fixA) {
		*state = 2;
		g.fixA++;
		logLine("fix A port %u: short pulse, state=1 sinkCount=0 online=%u -> state=2 (handled as insert)", port, online0);
	}

	FunctionCast(wrapHotplug, g.orgHotplug)(ctrl, port);

	int32_t st1 = *state;
	unsigned sink1 = fb[kOffSinkCache], online1 = fb[kOffOnline];
	if (fixA) {
		logLine("fix A port %u: after handler state=%d sinkCount=%u online=%u", port, st1, sink1, online1);
		armWatchdog(kWatchChecks, "fix A", false);
	} else if (g.linkRestore && st0 == 1 && online0 == 1 && sink0 == 0 && st1 == 1 && sink1 != 0 && online1 == 1) {
		// B 型（12-17 06:50）：端口一直记为已连接、帧缓冲一直认为在线，但 LSPCON 在缓存 sinkCount 变 0 时已被断电。
		// 处理前端口状态为 2 的是正常插入，交给原驱动（之后有复查兜底）。
		g.pendingFb = fb;
		g.pendingPort = port;
		g.fixB++;
		logLine("fix B port %u: sink back (state 1->1, sinkCount %u->%u) while framebuffer stayed online -> restore link after short pulse",
		        port, sink0, sink1);
	} else {
		logLine("port %u: short pulse hotplug untouched (state %d->%d sinkCount %u->%u online %u->%u)", port, st0, st1, sink0, sink1, online0, online1);
	}
	schedulePublish();
}
// @replay-end hpd-hooks

// ---------------------------------------------------------------------------------------------
// 自检：sudo sysctl debug.regression_hpd_test=1 / 2 / 3（只作用于目标端口）
// ---------------------------------------------------------------------------------------------

// @replay-begin hpd-selftest
IOReturn simPowerDown(OSObject *target, void *portArg, void *, void *, void *) {
	auto port = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(portArg));
	uint8_t *fb = fbFor(target, port);
	int32_t idx = -1;
	uint8_t *path = fb ? pathFor(fb, port, idx) : nullptr;
	if (!path) return kIOReturnNotFound;
	int r = g.setDPPower(target, fb, 2, path);
	if (r != 0) return kIOReturnError;   // 断电失败：不清缓存，自检停止
	fb[kOffSinkCache] = 0;
	return kIOReturnSuccess;
}

IOReturn simShortPulse(OSObject *target, void *portArg, void *, void *, void *) {
	wrapShortPulse(target, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(portArg)));
	return kIOReturnSuccess;
}

IOReturn simRestore(OSObject *target, void *portArg, void *, void *, void *) {
	auto port = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(portArg));
	uint8_t *fb = fbFor(target, port);
	if (!fb) return kIOReturnNotFound;
	return restoreLink(target, fb, port, "self test 2") ? kIOReturnSuccess : kIOReturnError;
}

void testThread(thread_call_param_t, thread_call_param_t param) {
	int type = static_cast<int>(reinterpret_cast<uintptr_t>(param));
	void *ctrl = currentController();
	IOWorkLoop *wl = ctrl ? g.getWorkLoop(ctrl) : nullptr;
	if (!ctrl || !wl) {
		logLine("self test %d: framebuffer controller not available", type);
		schedulePublish();
		return;
	}
	if (type == 3) {   // 只读：不写缓存、不改端口状态、不探测
		g.selfTests++;
		for (uint32_t p = 0; p < kMaxPorts; p++) {
			WdQuery q;
			q.readOnly = true;
			q.port = p;
			bool read = g.watch && ((g.portMask & g.targetMask) & (1u << p));
			if (read) {
				wl->runAction(wdCheckGated, static_cast<OSObject *>(ctrl), &q);
				if (q.result == kWdNoFb) continue;
			} else {
				uint8_t *f = fbFor(ctrl, p);
				if (!f) continue;
				q.state = *stateFor(ctrl, p);
				q.online = f[kOffOnline];
				q.cache = f[kOffSinkCache];
			}
			char hw[24];
			if (q.result == kWdRead) snprintf(hw, sizeof(hw), "%u", q.hw);
			else strlcpy(hw, read ? "read failed" : "not read", sizeof(hw));
			logLine("self test 3 port %u: state=%d online=%u sinkCount=%u hw sinkCount=%s%s", p, q.state, q.online, q.cache, hw,
			        isTargetPort(p) ? ((g.portMask & (1u << p)) ? "" : " [target, no short pulses yet]") : " [not a target port]");
		}
		schedulePublish();
		return;
	}
	// 1 / 2：目标端口里第一个点亮的单路径 DP/LSPCON 端口
	uint32_t port = kMaxPorts;
	for (uint32_t p = 0; p < kMaxPorts; p++) {
		if (!isTargetPort(p)) continue;
		uint8_t *f = fbFor(ctrl, p);
		int32_t idx = -1;
		if (f && *stateFor(ctrl, p) == 1 && f[kOffOnline] == 1 && f[kOffSinkCache] != 0 && pathFor(f, p, idx) && idx == 0 &&
		    *reinterpret_cast<volatile uint32_t *>(f + kOffPathCount) == 1) { port = p; break; }
	}
	if (port == kMaxPorts) {
		logLine("self test %d: no lit single-path target port (mask 0x%x; needs state=1, online=1, sinkCount>=1)", type, g.targetMask);
		schedulePublish();
		return;
	}
	g.selfTests++;
	auto target = static_cast<OSObject *>(ctrl);
	auto portArg = reinterpret_cast<void *>(static_cast<uintptr_t>(port));
	logLine("self test %d port %u: dongle -> D3 and cached sinkCount -> 0 (as getDisplayStatus did at 12-17 06:50)", type, port);
	IOReturn r = wl->runAction(simPowerDown, target, portArg);
	if (r != kIOReturnSuccess) {
		logLine("self test %d port %u: power down failed (0x%x) - self test stopped, nothing else changed", type, port, r);
		schedulePublish();
		return;
	}
	logLine("self test %d port %u: power down ok; waiting 600 ms", type, port);
	IOSleep(600);
	if (currentController() != ctrl) {   // 等待期间控制器换了：不再用旧对象
		logLine("self test %d: controller changed while waiting - stopped", type);
		schedulePublish();
		return;
	}
	if (type == 1) {
		logLine("self test 1 port %u: delivering a short pulse through the hooks", port);
		r = wl->runAction(simShortPulse, target, portArg);
	} else {
		r = wl->runAction(simRestore, target, portArg);
	}
	WdQuery q;
	q.readOnly = true;
	q.port = port;
	if (g.watch) wl->runAction(wdCheckGated, target, &q);
	logLine("self test %d port %u: done rc 0x%x (state=%d sinkCount=%u online=%u)", type, port, r, q.state, q.cache, q.online);
	armWatchdog(3, "self test", false);
	schedulePublish();
}

int testHandler SYSCTL_HANDLER_ARGS {
	int v = 0;
	int err = sysctl_handle_int(oidp, &v, 0, req);
	if (err || !req->newptr) return err;
	if (v < 1 || v > 3) return EINVAL;
	if (!g.active || !g.testCall || !g.gController || !g.getWorkLoop) return ENXIO;
	if (v != 3 && !g.selfTest) return ENXIO;   // 1 / 2 需要 B 型与复查都已核对
	thread_call_enter1(g.testCall, reinterpret_cast<thread_call_param_t>(static_cast<uintptr_t>(v)));
	return 0;
}
// @replay-end hpd-selftest

struct sysctl_oid testOid {
	&sysctl__debug_children, {nullptr}, OID_AUTO, static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED),
	nullptr, 0, "regression_hpd_test", testHandler, "I",
	"Regression HPD self test (target ports only): 1 = simulate 06:50 (dongle D3 + short pulse), 2 = dongle D3 + link restore, 3 = read-only port check", SYSCTL_OID_VERSION, 0
};

// ---------------------------------------------------------------------------------------------
// 加载
// ---------------------------------------------------------------------------------------------

bool hasDisp32(mach_vm_address_t fn, size_t span, mach_vm_address_t lo, mach_vm_address_t hi, uint32_t disp) {
	if (!fn || fn < lo || fn >= hi) return false;
	if (fn + span > hi) span = hi - fn;
	auto p = reinterpret_cast<const uint8_t *>(fn);
	for (size_t i = 0; i + 4 <= span; i++)
		if (p[i] == (disp & 0xff) && p[i + 1] == ((disp >> 8) & 0xff) && p[i + 2] == ((disp >> 16) & 0xff) && p[i + 3] == (disp >> 24))
			return true;
	return false;
}

// 从内存中的 Mach-O 头读 LC_UUID（Lilu 给的 address 即 kmod_info->address，就是该 kext 的 Mach-O 头）
bool readImageUUID(mach_vm_address_t base, size_t size, uint8_t out[16]) {
	struct MH { uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved; };
	if (!base || size < 0x1000) return false;
	auto mh = reinterpret_cast<const MH *>(base);
	if (mh->magic != 0xfeedfacf || mh->ncmds == 0 || mh->ncmds > 512 || mh->sizeofcmds > 0x10000) return false;
	size_t limit = sizeof(MH) + mh->sizeofcmds;
	if (limit > size) return false;
	size_t off = sizeof(MH);
	for (uint32_t i = 0; i < mh->ncmds; i++) {
		if (off + 8 > limit) return false;
		auto lc = reinterpret_cast<const uint32_t *>(base + off);
		uint32_t cmd = lc[0], cmdsize = lc[1];
		if (cmdsize < 8 || (cmdsize & 3) || off + cmdsize > limit) return false;
		if (cmd == 0x1b /* LC_UUID */ && cmdsize >= 24) {
			memcpy(out, reinterpret_cast<const uint8_t *>(base + off + 8), 16);
			return true;
		}
		off += cmdsize;
	}
	return false;
}

const VerifiedFb *findVerifiedFb(const uint8_t uuid[16]) {
	for (auto &k : kVerifiedFbs)
		if (memcmp(k.uuid, uuid, 16) == 0) return &k;
	return nullptr;
}

void readTargetMask() {
	if (IOService *svc = ADDPR(selfInstance))
		if (auto n = OSDynamicCast(OSNumber, svc->getProperty("HPDPortMask"))) {
			uint32_t m = n->unsigned32BitValue() & ((1u << kMaxPorts) - 1);
			g.targetMask = m;
		}
}

mach_vm_address_t solve(KernelPatcher &patcher, size_t index, const char *sym) {
	mach_vm_address_t a = patcher.solveSymbol(index, sym);
	patcher.clearError();
	return a;
}

void onFBLoaded(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (index != kextFB.loadIndex) return;
	static bool once = false;
	if (once) return;
	once = true;

	// 1. 帧缓冲二进制必须是已核对的版本（系统更新后不同 → HPD 部分停用，键盘部分照常）
	uint8_t uuid[16] {};
	bool haveUUID = readImageUUID(address, size, uuid);
	if (haveUUID)
		snprintf(g.fbUUID, sizeof(g.fbUUID), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", uuid[0], uuid[1], uuid[2],
		         uuid[3], uuid[4], uuid[5], uuid[6], uuid[7], uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);
	else
		strlcpy(g.fbUUID, "(unreadable)", sizeof(g.fbUUID));
	const VerifiedFb *known = haveUUID ? findVerifiedFb(uuid) : nullptr;
	const VerifiedFb &fb = known ? *known : kFallbackFb;
	g.fbVerified = known != nullptr;
	if (!g.fbVerified && !g.forceFb) {
		g.status = "framebuffer binary not in the verified list - HPD module off (boot-arg -reghpdforce overrides)";
		logLine("%s; UUID %s", g.status, g.fbUUID);
		schedulePublish();
		return;
	}
	if (!g.fbVerified) logLine("framebuffer UUID %s not verified - continuing because of -reghpdforce", g.fbUUID);
	readTargetMask();
	if (g.targetMask == 0) {
		g.status = "HPDPortMask is 0 - HPD module off";
		logLine("%s", g.status);
		schedulePublish();
		return;
	}

	mach_vm_address_t sp = solve(patcher, index, kSymShortPulse);
	mach_vm_address_t hp = solve(patcher, index, kSymHotplug);
	mach_vm_address_t inj = solve(patcher, index, kSymInjectHPD);
	mach_vm_address_t pw = solve(patcher, index, kSymSetDPPower);
	mach_vm_address_t sa = solve(patcher, index, kSymSetAttr);
	mach_vm_address_t rc = solve(patcher, index, kSymRecover);
	mach_vm_address_t wl = solve(patcher, index, kSymGetWL);
	mach_vm_address_t gc = solve(patcher, index, kSymController);
	mach_vm_address_t gs = solve(patcher, index, kSymGetSink);
	if (!sp || !hp) {
		g.status = "symbols not found - inactive";
		logLine("%s (shortPulse %llx hotplug %llx)", g.status, static_cast<unsigned long long>(sp), static_cast<unsigned long long>(hp));
		schedulePublish();
		return;
	}
	mach_vm_address_t lo = address, hi = address + size;

	// A 型：控制器端口数组 / 端口状态 / 缓存 sinkCount；fOnline 用于区分 A/B
	bool okA = hasDisp32(hp, fb.spanHotplug, lo, hi, kOffFbArray) && hasDisp32(hp, fb.spanHotplug, lo, hi, kOffPortState) &&
	           hasDisp32(hp, fb.spanHotplug, lo, hi, kOffSinkCache) && hasDisp32(sp, fb.spanShortPulse, lo, hi, kOffPortState) &&
	           hasDisp32(sp, fb.spanShortPulse, lo, hi, kOffSinkCache) && hasDisp32(inj, fb.spanInjectHPD, lo, hi, kOffOnline);
	if (!okA) {
		g.status = "structure offsets not found in code (unsupported framebuffer version) - inactive";
		logLine("%s", g.status);
		schedulePublish();
		return;
	}
	// B 型：显示路径数组 / 路径端口号（短脉冲函数里查）、'dpir' 处理（setAttributeForConnection）、RecoverDPLink 计数
	bool okPath = hasDisp32(sp, fb.spanShortPulse, lo, hi, kOffPathCount) && hasDisp32(sp, fb.spanShortPulse, lo, hi, kOffPaths) &&
	              hasDisp32(sp, fb.spanShortPulse, lo, hi, kOffPathPort);
	bool okB = pw && sa && rc && okPath && hasDisp32(sa, fb.spanSetAttr, lo, hi, kAttrDPIRQ) &&
	           hasDisp32(sa, fb.spanSetAttr, lo, hi, kOffPaths) && hasDisp32(rc, fb.spanRecover, lo, hi, kOffRecoverCnt);

	KernelPatcher::RouteRequest reqs[] {
		{kSymShortPulse, wrapShortPulse, g.orgShortPulse},
		{kSymHotplug, wrapHotplug, g.orgHotplug},
	};
	if (!patcher.routeMultiple(index, reqs, arrsize(reqs), address, size)) {
		g.status = "routing failed - inactive";
		logLine("%s (err %d)", g.status, static_cast<int>(patcher.getError()));
		patcher.clearError();
		schedulePublish();
		return;
	}
	if (okB) {
		g.setDPPower = reinterpret_cast<t_setDPPower>(pw);
		g.setAttr = reinterpret_cast<t_setAttr>(sa);
		g.recover = reinterpret_cast<t_recover>(rc);
		g.linkRestore = true;
	}
	if (wl && gc) {
		g.getWorkLoop = reinterpret_cast<t_getWorkLoop>(wl);
		g.gController = reinterpret_cast<void **>(gc);
		// 复查只用路径数组 / 路径端口号和 GetDPSinkCount；不读恢复计数（那只属于 B 型）
		if (gs && okPath) {
			g.getSinkCount = reinterpret_cast<t_getSinkCount>(gs);
			g.watch = true;
		}
		g.selfTest = okB && g.watch;
	}
	g.active = true;
	g.status = g.linkRestore ? "active" : "active (fix A only - link restore offsets not verified)";
	logLine("hooks installed (fb index %lu, UUID %s%s, target ports 0x%x); fix A on; fix B %s; post-check %s; self test %s", index, g.fbUUID,
	        g.fbVerified ? " verified" : " FORCED", g.targetMask, g.linkRestore ? "on" : "OFF", g.watch ? "on" : "OFF",
	        g.selfTest ? "1/2/3" : (g.watch ? "3 only" : "unavailable"));
	schedulePublish();
}

void pluginStart() {
	logLock = IOSimpleLockAlloc();
	g.publishCall = thread_call_allocate(publishThread, nullptr);
	g.wdCall = thread_call_allocate(watchdogThread, nullptr);
	g.wdLock = IOSimpleLockAlloc();
	// 自检里有 600 ms 等待：用普通内核优先级
	g.testCall = thread_call_allocate_with_priority(testThread, nullptr, THREAD_CALL_PRIORITY_KERNEL);
	g.initCall = thread_call_allocate(initThread, nullptr);
	g.verbose = checkKernelArgument("-regressiondbg");
	g.forceFb = checkKernelArgument("-reghpdforce");
	logLine("Regression %s starting%s", xStringify(MODULE_VERSION), g.verbose ? " (verbose)" : "");
	if (checkKernelArgument("-reghpdoff")) {
		g.status = "disabled by -reghpdoff";
		logLine("HPD module %s", g.status);
	} else if (!g.wdLock || !g.wdCall || !g.testCall || !g.initCall || !g.publishCall) {
		g.status = "allocation failed - HPD module off";
		logLine("HPD module %s", g.status);
	} else {
		sysctl_register_oid(&testOid);
		lilu.onKextLoadForce(&kextFB, 1, onFBLoaded, nullptr);
	}
	kbd::start();
	// 唤醒通知两个模块共用：插件启动 5 s 后注册（失败每 2 s 重试，最多 30 次）
	if (g.initCall) {
		uint64_t dl;
		clock_interval_to_deadline(5, kSecondScale, &dl);
		thread_call_enter_delayed(g.initCall, dl);
	}
	if (g.publishCall) {
		uint64_t dl;
		clock_interval_to_deadline(20, kSecondScale, &dl);
		thread_call_enter_delayed(g.publishCall, dl);
	}
}

const char *bootargOff[] { "-regressionoff" };
const char *bootargDebug[] { "-regressiondbg" };
const char *bootargBeta[] { "-regressionbeta" };

} // namespace

PluginConfiguration ADDPR(config) {
	xStringify(PRODUCT_NAME),
	parseModuleVersion(xStringify(MODULE_VERSION)),
	LiluAPI::AllowNormal,
	bootargOff,
	arrsize(bootargOff),
	bootargDebug,
	arrsize(bootargDebug),
	bootargBeta,
	arrsize(bootargBeta),
	KernelVersion::Sequoia,   // 核对过 macOS 15.8.3 与 26.7.5
	KernelVersion::Tahoe,
	pluginStart
};
