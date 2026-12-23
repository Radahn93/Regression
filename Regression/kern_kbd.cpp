//
//  kern_kbd.cpp
//  Regression — 键盘模块（0.1.3）
//
//  针对的缺陷（12-18 21:45 在 ROG STRIX SCOPE RX 上抓到）：睡眠恢复后键盘灯不亮、按键无效，
//    · 重置前：GET_DESCRIPTOR（"你是什么设备"）正常，GET_STATUS（最基本的状态查询）被 STALL；
//    · 重新枚举（软件拔插）后：GET_STATUS 恢复正常，键盘恢复。
//  根因未定：可能是设备固件，也不能排除主机挂起时序或供电；直连与经 Hub 都出现过。
//  STALL 的错误码：内核里 IOUSBHostDevice::deviceRequest 返回 kUSBHostReturnPipeStalled = 0xe0005000；
//  用户态看到的 0xe000404f 是 AppleUSBHostUserClient::translateIOReturnToLegacy 翻译后的旧码。两个都认。
//
//  唤醒后的流程：
//    · 唤醒时记下时刻与唤醒代号，按"唤醒时刻 + WakeDelay（3 s）/ + RecheckDelay（12 s）"的绝对时间各查一轮；
//      即将睡眠或新的唤醒开始时，旧代号的检查作废，进行中的检查不再发起重置。自检用独立任务，不顶掉唤醒检查。
//    · 扫描所有带 HID 键盘接口（bInterfaceClass 3 / bInterfaceProtocol 1）的 IOUSBHostDevice 及 KeyboardExtraDevices；
//      只用普通 open（别人独占的设备跳过）；GET_DESCRIPTOR(18 字节) + GET_STATUS(2 字节)，STALL 时 50 ms 后再问一次。
//    · 只有"描述符完整（长度 18、类型 1、实收 18 字节）+ GET_STATUS 两次都 STALL"才判为该缺陷 → 会话中 reset()。
//    · 核实：同一端口出现新设备对象 → waitQuiet → 核对身份（位置非 0、VID/PID、序列号（若有）、键盘资格、
//      描述符里的 VID/PID）→ 与初检相同的严格判据。结果分开计数：恢复 / 未恢复 / 无法核实（忙、未就绪、无位置）/
//      未出现 / 身份不符。身份不符或无法核实时绝不对替代设备重置。仍有同一缺陷才再重置一次。
//    · 每台设备每次唤醒（两轮合计）最多重置 2 次；放弃后本次唤醒不再处理它。
//  另外记录新设备的 HID 键盘接口是否已挂上驱动（"驱动就绪"，仅作参考；能否打字以人工确认为准）。
//
//  入睡前重置（0.1.2，默认关闭）：键盘若在睡眠中卡死，按键就发不出唤醒信号，唤醒后再修也来不及。
//    打开后，系统即将睡眠（kIOMessageSystemWillSleep，此时 USB 仍供电）时先把目标键盘重新枚举一次，
//    并请内核等一下，做完立即放行。内核自己的等待上限是 30 s，所以另设 kSleepHoldMs 的定时器兜底：到点无论
//    重置是否返回都放行，之后不再发起新的重置。迟到的放行会被内核按序号忽略。
//    是否真能避免卡死仍待验证："Defects After Sleep Reset" 记录重置过之后仍然卡死的次数（每台设备每次唤醒最多记 1 次）。
//    模式：0 关；1 只处理已知会卡死的键盘（本次开机抓到过，或列在 KeyboardSleepResetDevices）；2 所有键盘。
//    boot-arg regkbsleep=N 设初值（不是 0-2 时保持关闭并记日志）；sudo sysctl debug.regression_kb_sleep=N 随时切换（重启后回到初值）。
//
//  自检：sudo sysctl debug.regression_kb_test=1  只检查所有键盘，不重置
//                                            =2  检查，有缺陷的重置并核实（与唤醒时相同）
//                                            =3  强制重置所有键盘并核实（测试重置路径，键盘会断开约 1 s）
//                                            =4  演练入睡前重置（不睡眠；模式为 0 时按模式 1 演练）
//  ioreg：Regression 服务的 "Keyboard" 属性。boot-arg -regkboff 关闭本模块。
//

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/usb/IOUSBHostDevice.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <stdarg.h>
#include "kern_kbd.hpp"

namespace kbd {
namespace {

// ---------------------------------------------------------------------------------------------
// 日志环（最近 32 行发布到 ioreg）。锁分配失败时只走系统日志，不写环。
// ---------------------------------------------------------------------------------------------

constexpr size_t kLogLines = 32;
constexpr size_t kLogLen = 200;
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
	if (logLock) {
		IOSimpleLockLock(logLock);
		strlcpy(logRing[logHead], buf, kLogLen);
		logHead = (logHead + 1) % kLogLines;
		if (logCount < kLogLines) logCount++;
		IOSimpleLockUnlock(logLock);
	}
	SYSLOG("regression", "kbd: %s", buf);
}

thread_call_t publishCall = nullptr;
uint32_t publishTries = 0;

void schedulePublish() {
	if (publishCall) thread_call_enter(publishCall);
}

// 设备与配置属性的读取（离线回放里用桩替换，定义在文件后部）
IOService *client();
uint32_t numProp(IORegistryEntry *e, const char *k, uint32_t def);
bool strProp(IORegistryEntry *e, const char *k, char *out, size_t len);
bool hasKeyboardInterface(IORegistryEntry *dev);
bool hidDriverAttached(IORegistryEntry *dev);
void fillName(IORegistryEntry *e, char *out, size_t len);
struct Config;
void readRawConfig(IOService *svc, Config &c);

// @replay-begin kbd
constexpr IOReturn kStallHost   = static_cast<IOReturn>(0xe0005000);   // kUSBHostReturnPipeStalled（内核）
constexpr IOReturn kStallLegacy = static_cast<IOReturn>(0xe000404f);   // kIOUSBPipeStalled（用户态翻译后）
constexpr uint32_t kMaxDevs = 16;
constexpr uint32_t kMaxExtra = 8;
constexpr uint32_t kRequestTimeoutMs = 500;
constexpr uint32_t kMaxResetsPerWake = 2;     // 每台设备每次唤醒（两轮合计）
constexpr uint32_t kServiceRetries = 5;
constexpr uint32_t kMaxKnown = 8;             // 记住的缺陷型号 / 入睡前重置列表上限
constexpr uint32_t kSleepHoldMs = 8000;       // 入睡最多被拖延这么久（holdCall 保证）
constexpr uint32_t kSleepStartMs = 2500;      // 入睡前：超过这个时间不再发起新的重置
constexpr uint32_t kSleepLockMs = 1000;       // 入睡前：等进行中的检查让出工作锁
constexpr uint32_t kRemoteWakeup = 2;         // GET_STATUS 状态字 bit1：允许远程唤醒

// 重置后核实的时间上限
struct Limits {
	uint32_t returnMs;    // 等新设备对象出现
	uint32_t pollMs;
	uint64_t quietNs;     // 等驱动匹配完
	uint32_t openTries;   // 每次间隔 200 ms
};
constexpr Limits kWakeLimits {8000, 250, 5000000000ULL, 10};
constexpr Limits kSleepLimits {2000, 100, 1500000000ULL, 3};

enum Reason : int { kWake1 = 0, kTestCheck = 1, kTestFix = 2, kTestForce = 3, kTestSleep = 4, kWake2 = 5 };

const char *reasonName(int r) {
	switch (r) {
		case kWake1: return "wake check 1";
		case kWake2: return "wake check 2";
		case kTestCheck: return "test 1 (check)";
		case kTestFix: return "test 2 (fix)";
		default: return "test 3 (force)";
	}
}

bool isWakeReason(int r) { return r == kWake1 || r == kWake2; }

struct Extra { uint16_t vid, pid; };

struct Config {
	uint32_t wakeDelayMs {3000};
	uint32_t recheckDelayMs {12000};
	Extra extra[kMaxExtra] {};
	uint32_t extraCount {0};
	Extra sleepDev[kMaxKnown] {};   // 入睡前重置：已知会卡死的型号
	uint32_t sleepDevCount {0};
};

struct Ident {
	uint32_t loc {0};
	uint16_t vid {0}, pid {0};
	bool hasSerial {false};
	char serial[64] {};
};

struct Dev {
	IOUSBHostDevice *dev {nullptr};
	Ident id {};
	uint64_t regId {0};
	char name[40] {};
};

struct ResetRec {
	uint32_t key {0};
	bool used {false};
	uint32_t loc {0};
	uint16_t vid {0}, pid {0};
	uint32_t count {0};
	bool gaveUp {false};
};

struct State {
	bool enabled {false};
	const char *status {"starting"};
	bool wakeNotifications {false};
	// 配置：解析完整后才整体发布
	IOLock *cfgLock {nullptr};
	bool cfgReady {false};
	Config cfg {};
	// 调度
	IOSimpleLock *schedLock {nullptr};
	thread_call_t wakeCall {nullptr};
	thread_call_t testCall {nullptr};
	uint32_t wakeGen {0};
	uint64_t wakeAbs {0};
	bool sleeping {false};
	uint32_t testSeq {0};
	IOLock *workLock {nullptr};
	ResetRec resetLog[kMaxDevs] {};
	// 计数
	uint32_t wakes {0};
	uint32_t passes {0};
	uint32_t checks {0};
	uint32_t defects {0};
	uint32_t resetsDone {0};
	uint32_t recovered {0};
	uint32_t notRecovered {0};
	uint32_t unverified {0};
	uint32_t notReturned {0};
	uint32_t identityMismatch {0};
	uint32_t resetErrors {0};
	uint32_t busy {0};
	uint32_t otherFailures {0};
	uint32_t skipped {0};
	uint32_t hidReady {0};
	uint32_t staleSkipped {0};
	// 入睡前重置（sleepBusy / sleepRef / sleepMode 由 schedLock 保护，其余由 workLock 保护）
	uint32_t sleepMode {0};
	thread_call_t sleepCall {nullptr};
	bool sleepBusy {false};
	void *sleepRef {nullptr};           // 非空 = 还没放行这次入睡
	uint32_t sleepRefGen {0};
	thread_call_t holdCall {nullptr};   // 到点强制放行
	uint32_t sleepTimeouts {0};
	uint32_t sleepResets {0};
	uint32_t sleepReady {0};
	uint32_t sleepSkipped {0};
	uint32_t sleepErrors {0};
	uint32_t sleepHoldMs {0};           // 最近一次实际拖延
	uint32_t defectsAfterReset {0};     // 入睡前重置过、唤醒后仍卡死
	Extra known[kMaxKnown] {};          // 本次开机抓到过缺陷的型号
	uint32_t knownCount {0};
	Ident sleepMark[kMaxKnown] {};      // 最近一次入睡前重置成功的设备
	uint32_t sleepMarkCount {0};
	uint32_t sleepMarkGen {0};
	// 最近一次扫描到的键盘
	char seen[kMaxDevs][80] {};
	uint32_t seenCount {0};
} g;

// ---- 配置 ----

void clampConfig(Config &c) {
	c.wakeDelayMs = c.wakeDelayMs < 500 ? 500 : (c.wakeDelayMs > 20000 ? 20000 : c.wakeDelayMs);
	if (c.recheckDelayMs != 0) {
		uint32_t lo = c.wakeDelayMs + 1000;
		c.recheckDelayMs = c.recheckDelayMs < lo ? lo : (c.recheckDelayMs > 60000 ? 60000 : c.recheckDelayMs);
	}
	if (c.extraCount > kMaxExtra) c.extraCount = kMaxExtra;
	if (c.sleepDevCount > kMaxKnown) c.sleepDevCount = kMaxKnown;
}

// 取配置快照。首次在插件服务就绪后解析：先解析到局部变量、校正，再在锁内整体发布；
// 读者只会看到默认值或完整配置，不会看到一半。
bool getConfig(Config &out) {
	bool logIt = false;
	IOLockLock(g.cfgLock);
	if (!g.cfgReady) {
		if (IOService *svc = client()) {
			Config c;
			readRawConfig(svc, c);
			clampConfig(c);
			g.cfg = c;
			g.cfgReady = true;
			logIt = true;
		}
	}
	bool ready = g.cfgReady;
	out = g.cfg;
	IOLockUnlock(g.cfgLock);
	if (logIt) logLine("config: wake delay %u ms, recheck %u ms, %u extra device(s)", out.wakeDelayMs, out.recheckDelayMs, out.extraCount);
	return ready;
}

bool isExtra(const Config &c, uint16_t vid, uint16_t pid) {
	for (uint32_t i = 0; i < c.extraCount && i < kMaxExtra; i++)
		if (c.extra[i].vid == vid && c.extra[i].pid == pid) return true;
	return false;
}

// ---- 设备枚举 ----

// 返回已 retain 的设备。byLocation 时按 locationID 找（位置 0 一律不跟随，跳过 skipId）。
uint32_t collect(const Config &c, Dev *out, uint32_t max, bool byLocation = false, uint32_t loc = 0, uint64_t skipId = 0) {
	uint32_t n = 0;
	OSDictionary *m = IOService::serviceMatching(kIOUSBHostDeviceClassName);
	if (!m) return 0;
	if (OSIterator *it = IOService::getMatchingServices(m)) {
		while (OSObject *o = it->getNextObject()) {
			auto dev = OSDynamicCast(IOUSBHostDevice, o);
			if (!dev || n >= max || dev->isInactive()) continue;
			uint32_t l = numProp(dev, "locationID", 0);
			uint16_t vid = static_cast<uint16_t>(numProp(dev, "idVendor", 0));
			uint16_t pid = static_cast<uint16_t>(numProp(dev, "idProduct", 0));
			if (byLocation) {
				if (loc == 0 || l != loc || dev->getRegistryEntryID() == skipId) continue;
			} else if (!hasKeyboardInterface(dev) && !isExtra(c, vid, pid)) {
				continue;
			}
			Dev &d = out[n++];
			d = Dev {};
			d.dev = dev;
			dev->retain();
			d.id.loc = l;
			d.id.vid = vid;
			d.id.pid = pid;
			d.id.hasSerial = strProp(dev, "USB Serial Number", d.id.serial, sizeof(d.id.serial)) ||
			                 strProp(dev, "kUSBSerialNumberString", d.id.serial, sizeof(d.id.serial));
			d.regId = dev->getRegistryEntryID();
			fillName(dev, d.name, sizeof(d.name));
		}
		it->release();
	}
	m->release();
	return n;
}

// ---- 请求与判据 ----

bool isStall(IOReturn r) { return r == kStallHost || r == kStallLegacy; }

IOReturn stdRequest(IOUSBHostDevice *dev, IOService *cl, uint8_t request, uint16_t value, void *buf, uint16_t len, uint32_t &bytes) {
	StandardUSB::DeviceRequest q {};
	q.bmRequestType = makeDeviceRequestbmRequestType(kRequestDirectionIn, kRequestTypeStandard, kRequestRecipientDevice);
	q.bRequest = request;
	q.wValue = value;
	q.wIndex = 0;
	q.wLength = len;
	bytes = 0;
	return dev->deviceRequest(cl, q, buf, bytes, kRequestTimeoutMs);
}

// 只用普通 open：别人已经独占的设备不抢
bool openSession(IOUSBHostDevice *dev, IOService *cl, uint32_t tries, uint32_t gapMs) {
	for (uint32_t i = 0; i < tries; i++) {
		if (dev->open(cl)) return true;
		if (i + 1 < tries) IOSleep(gapMs);
	}
	return false;
}

struct Probe {
	IOReturn rd {kIOReturnNotOpen};
	IOReturn rs1 {kIOReturnNotOpen};
	IOReturn rs {kIOReturnNotOpen};
	uint32_t bd {0};
	uint32_t bs {0};
	uint8_t desc[18] {};
	uint16_t status {0};
};

void probe(IOUSBHostDevice *dev, IOService *cl, Probe &p) {
	p.rd = stdRequest(dev, cl, kDeviceRequestGetDescriptor, static_cast<uint16_t>(kDescriptorTypeDevice << 8), p.desc, sizeof(p.desc), p.bd);
	p.rs1 = p.rs = stdRequest(dev, cl, kDeviceRequestGetStatus, 0, &p.status, sizeof(p.status), p.bs);
	if (isStall(p.rs)) {
		IOSleep(50);   // 控制端点的 STALL 在下一个 SETUP 自动清除，再问一次排除偶发
		p.rs = stdRequest(dev, cl, kDeviceRequestGetStatus, 0, &p.status, sizeof(p.status), p.bs);
	}
}

bool descOk(const Probe &p) { return p.rd == kIOReturnSuccess && p.bd == 18 && p.desc[0] == 18 && p.desc[1] == 1; }
uint16_t descVid(const Probe &p) { return static_cast<uint16_t>(p.desc[8] | (p.desc[9] << 8)); }
uint16_t descPid(const Probe &p) { return static_cast<uint16_t>(p.desc[10] | (p.desc[11] << 8)); }
bool isHealthy(const Probe &p) { return descOk(p) && p.rs == kIOReturnSuccess && p.bs == 2; }
bool isDefect(const Probe &p) { return descOk(p) && isStall(p.rs1) && isStall(p.rs); }

// ---- 重置预算（每台设备每次唤醒两轮合计；自检各自独立） ----

ResetRec *budgetRec(uint32_t key, const Dev &d, bool create) {
	ResetRec *free = nullptr;
	for (auto &r : g.resetLog) {
		if (r.used && r.key == key && r.loc == d.id.loc && r.vid == d.id.vid && r.pid == d.id.pid) return &r;
		if (!free && (!r.used || r.key != key)) free = &r;
	}
	if (!create || !free) return nullptr;
	*free = ResetRec {};
	free->used = true;
	free->key = key;
	free->loc = d.id.loc;
	free->vid = d.id.vid;
	free->pid = d.id.pid;
	return free;
}

bool budgetAllows(uint32_t key, const Dev &d) {
	ResetRec *r = budgetRec(key, d, true);
	return r && !r->gaveUp && r->count < kMaxResetsPerWake;
}

void budgetUse(uint32_t key, const Dev &d) {
	if (ResetRec *r = budgetRec(key, d, true)) r->count++;
}

void budgetGiveUp(uint32_t key, const Dev &d) {
	if (ResetRec *r = budgetRec(key, d, true)) r->gaveUp = true;
}

// 入睡已开始，或（唤醒检查时）已有更新的唤醒：不再发起重置
bool shouldAbort(int reason, uint32_t gen) {
	IOSimpleLockLock(g.schedLock);
	bool abort = g.sleeping || (isWakeReason(reason) && gen != g.wakeGen);
	IOSimpleLockUnlock(g.schedLock);
	return abort;
}

// ---- 重置后的核实 ----

enum VerifyResult : int { kVerProbed, kVerNotReturned, kVerNotReady, kVerBusy, kVerIdentity };

struct Verify {
	VerifyResult result {kVerNotReturned};
	IOUSBHostDevice *dev {nullptr};   // kVerProbed 时：已 retain、已 open
	uint64_t regId {0};
	Probe q {};
	bool hid {false};
	const char *why {""};
};

// 身份：同一位置（非 0）、VID/PID 相同、序列号（原设备有时）相同、仍有键盘资格
bool sameIdentity(const Config &c, const Dev &orig, const Dev &cand, const char *&why) {
	if (orig.id.loc == 0 || cand.id.loc != orig.id.loc) { why = "different or missing locationID"; return false; }
	if (cand.id.vid != orig.id.vid || cand.id.pid != orig.id.pid) { why = "different VID:PID"; return false; }
	if (orig.id.hasSerial && (!cand.id.hasSerial || strncmp(orig.id.serial, cand.id.serial, sizeof(orig.id.serial)) != 0)) {
		why = "different serial number";
		return false;
	}
	if (!hasKeyboardInterface(cand.dev) && !isExtra(c, cand.id.vid, cand.id.pid)) { why = "no keyboard interface"; return false; }
	return true;
}

void verifyReturned(const Config &c, const Dev &orig, uint64_t oldId, IOService *cl, Verify &v, const Limits &lim) {
	Dev nd[1] {};
	uint32_t n = 0;
	for (uint32_t t = 0; t < lim.returnMs && n == 0; t += lim.pollMs) {
		IOSleep(lim.pollMs);
		n = collect(c, nd, 1, true, orig.id.loc, oldId);
	}
	if (n == 0) { v.result = kVerNotReturned; v.why = "did not come back in time"; return; }
	IOUSBHostDevice *dev = nd[0].dev;
	v.regId = nd[0].regId;
	// 等组合设备驱动设好配置、HID 驱动匹配完，避免和它们抢会话
	if (dev->waitQuiet(lim.quietNs) != kIOReturnSuccess) {
		v.result = kVerNotReady; v.why = "came back but drivers did not settle in time";
		dev->release();
		return;
	}
	IOSleep(300);
	if (!sameIdentity(c, orig, nd[0], v.why)) { v.result = kVerIdentity; dev->release(); return; }
	if (!openSession(dev, cl, lim.openTries, 200)) { v.result = kVerBusy; v.why = "came back but is busy"; dev->release(); return; }
	probe(dev, cl, v.q);
	if (descOk(v.q) && (descVid(v.q) != orig.id.vid || descPid(v.q) != orig.id.pid)) {
		v.result = kVerIdentity; v.why = "descriptor VID:PID differs";
		dev->close(cl);
		dev->release();
		return;
	}
	v.hid = hidDriverAttached(dev);
	v.dev = dev;
	v.result = kVerProbed;
}

// ---- 已知会卡死的型号 / 入睡前重置过的设备（持有 workLock 时使用） ----

bool inList(const Extra *l, uint32_t n, uint16_t vid, uint16_t pid) {
	for (uint32_t i = 0; i < n && i < kMaxKnown; i++)
		if (l[i].vid == vid && l[i].pid == pid) return true;
	return false;
}

void rememberDefect(const Dev &d) {
	if (inList(g.known, g.knownCount, d.id.vid, d.id.pid) || g.knownCount >= kMaxKnown) return;
	g.known[g.knownCount++] = Extra {d.id.vid, d.id.pid};
}

// 这次唤醒之前的那次入睡里，它是否重置成功（唤醒代号 = 入睡代号 + 1）。查到就取走标记：两轮检查都发现缺陷时，
// 第二次已隔着唤醒后的重置，不再算到入睡前重置头上，每台设备每次唤醒最多记 1 次
bool takeSleepMark(const Dev &d, uint32_t gen) {
	if (g.sleepMarkGen + 1 != gen) return false;
	for (uint32_t i = 0; i < g.sleepMarkCount && i < kMaxKnown; i++)
		if (g.sleepMark[i].loc == d.id.loc && g.sleepMark[i].vid == d.id.vid && g.sleepMark[i].pid == d.id.pid) {
			g.sleepMark[i] = g.sleepMark[--g.sleepMarkCount];
			return true;
		}
	return false;
}

// ---- 单台设备 ----

void handle(const Config &c, Dev &d, int reason, uint32_t gen, uint32_t key, IOService *cl, char *summary, size_t sumLen) {
	const char *why = reasonName(reason);
	char label[64];
	snprintf(label, sizeof(label), "%04x:%04x %s", d.id.vid, d.id.pid, d.name);
	auto addSum = [&](const char *st) {
		size_t used = strnlen(summary, sumLen);
		if (used < sumLen) snprintf(summary + used, sumLen - used, "%s%04x:%04x %s", used ? ", " : "", d.id.vid, d.id.pid, st);
	};

	if (!openSession(d.dev, cl, 3, 100)) {
		g.busy++;
		addSum("busy");
		return;
	}
	Probe p;
	probe(d.dev, cl, p);
	g.checks++;
	bool defect = isDefect(p), healthy = isHealthy(p);
	bool afterReset = defect && isWakeReason(reason) && takeSleepMark(d, gen);
	if (defect) {
		g.defects++;
		rememberDefect(d);
		if (afterReset) g.defectsAfterReset++;
	} else if (!healthy) {
		g.otherFailures++;
	}
	bool want = (defect && reason != kTestCheck) || reason == kTestForce;
	if (healthy && !want) {
		d.dev->close(cl);
		addSum(isStall(p.rs1) ? "ok (1 stall)" : "ok");
		if (isStall(p.rs1))   // 偶发一次 STALL、重问正常：不处理，只记下来供分析
			logLine("%s %s @%08x: GET_STATUS stalled once (0x%x), ok on retry - left alone", why, label, d.id.loc, p.rs1);
		return;
	}
	addSum(defect ? "DEFECT" : (healthy ? "ok" : "failed"));
	logLine("%s %s @%08x: GET_DESCRIPTOR 0x%x len %u, GET_STATUS 0x%x then 0x%x (%u bytes) -> %s%s", why, label, d.id.loc, p.rd, p.bd,
	        p.rs1, p.rs, p.bs, defect ? "DEFECT (descriptor ok, status stalled)" : (healthy ? "ok" : "failed, not the known defect - left alone"),
	        afterReset ? " despite pre-sleep reset" : "");
	if (!want) {
		d.dev->close(cl);
		return;
	}
	if (!budgetAllows(key, d)) {
		d.dev->close(cl);
		g.skipped++;
		logLine("%s %s: reset budget for this wake used up - left alone", why, label);
		return;
	}

	Dev cur = d;            // cur.dev 已打开
	cur.dev->retain();
	for (uint32_t attempt = 1;; attempt++) {
		if (shouldAbort(reason, gen)) {
			cur.dev->close(cl);
			g.skipped++;
			logLine("%s %s: system going to sleep or a newer wake started - reset skipped", why, label);
			break;
		}
		IOReturn rr = cur.dev->reset();   // 要求会话打开期间调用
		cur.dev->close(cl);
		budgetUse(key, d);
		if (rr != kIOReturnSuccess) {
			g.resetErrors++;
			logLine("%s %s: reset %u failed 0x%x", why, label, attempt, rr);
			break;
		}
		g.resetsDone++;
		if (d.id.loc == 0) {
			g.unverified++;
			logLine("%s %s: reset %u ok, no locationID - recovery cannot be verified", why, label, attempt);
			break;
		}
		Verify v;
		verifyReturned(c, d, cur.regId, cl, v, kWakeLimits);
		if (v.result == kVerNotReturned) {
			g.notReturned++;
			logLine("%s %s: reset %u ok, device %s", why, label, attempt, v.why);
			break;
		}
		if (v.result == kVerIdentity) {
			g.identityMismatch++;
			logLine("%s %s: reset %u ok, a device appeared at @%08x but identity not confirmed (%s) - not credited, left alone", why, label,
			        attempt, d.id.loc, v.why);
			break;
		}
		if (v.result != kVerProbed) {
			g.unverified++;
			logLine("%s %s: reset %u ok, recovery not verified: %s", why, label, attempt, v.why);
			break;
		}
		const Probe &q = v.q;
		if (isHealthy(q)) {
			g.recovered++;
			if (v.hid) g.hidReady++;
			logLine("%s %s: reset %u -> re-enumerated (id %llx), descriptor ok, GET_STATUS 0x0 status 0x%x -> recovered; HID driver %s", why, label,
			        attempt, static_cast<unsigned long long>(v.regId), q.status, v.hid ? "attached" : "not attached yet");
			v.dev->close(cl);
			v.dev->release();
			break;
		}
		if (isDefect(q) && attempt < kMaxResetsPerWake && budgetAllows(key, d)) {
			logLine("%s %s: reset %u -> re-enumerated, still stalled (0x%x) - resetting again", why, label, attempt, q.rs);
			cur.dev->release();
			cur.dev = v.dev;   // 仍打开着，进入下一轮
			cur.regId = v.regId;
			continue;
		}
		g.notRecovered++;
		budgetGiveUp(key, d);
		logLine("%s %s: reset %u -> re-enumerated, GET_DESCRIPTOR 0x%x len %u GET_STATUS 0x%x (%u bytes) -> NOT recovered", why, label, attempt,
		        q.rd, q.bd, q.rs, q.bs);
		v.dev->close(cl);
		v.dev->release();
		break;
	}
	cur.dev->release();
}

// ---- 一轮检查 ----

// 扫描用数组放在静态区而不是栈上（约 2 KB）：USB 同步请求本身还要占不少内核栈。只在持有 workLock 时使用
Dev scanDevs[kMaxDevs];

bool runPass(int reason, uint32_t gen, uint32_t key) {
	Config c;
	getConfig(c);
	IOService *cl = client();
	if (!cl) return false;
	IOLockLock(g.workLock);
	g.passes++;
	Dev *devs = scanDevs;
	for (auto &d : scanDevs) d = Dev {};
	uint32_t n = collect(c, devs, kMaxDevs);
	g.seenCount = n;
	for (uint32_t i = 0; i < n; i++)
		snprintf(g.seen[i], sizeof(g.seen[i]), "%04x:%04x %s @%08x", devs[i].id.vid, devs[i].id.pid, devs[i].name, devs[i].id.loc);
	char summary[kLogLen - 24];
	summary[0] = '\0';
	for (uint32_t i = 0; i < n; i++) {
		handle(c, devs[i], reason, gen, key, cl, summary, sizeof(summary));
		devs[i].dev->release();
	}
	logLine("%s: %u keyboard(s)%s%s", reasonName(reason), n, n ? ": " : "", summary);
	IOLockUnlock(g.workLock);
	schedulePublish();
	return true;
}

// ---- 入睡前重置 ----

uint64_t msToAbs(uint32_t ms) {
	uint64_t abs = 0;
	clock_interval_to_absolutetime_interval(ms, kMillisecondScale, &abs);
	return abs;
}

uint32_t msSince(uint64_t t0) {
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	return static_cast<uint32_t>(ns / 1000000ULL);
}

// 还能动手：真入睡时要求仍在这次入睡流程里（没被唤醒打断、还没放行）；演练时要求系统没有开始入睡
bool sleepWindowOpen(uint32_t gen, bool dry) {
	IOSimpleLockLock(g.schedLock);
	bool open = dry ? !g.sleeping : (g.sleeping && gen == g.wakeGen && g.sleepRef && g.sleepRefGen == gen);
	IOSimpleLockUnlock(g.schedLock);
	return open;
}

void preSleepOne(const Config &c, const Dev &d, uint32_t gen, bool dry, uint64_t t0, IOService *cl) {
	const char *why = dry ? "test 4 (pre-sleep drill)" : "pre-sleep";
	char label[64];
	snprintf(label, sizeof(label), "%04x:%04x %s", d.id.vid, d.id.pid, d.name);
	const char *skip = nullptr;
	Probe p;
	if (d.id.loc == 0) skip = "no locationID";
	else if (msSince(t0) >= kSleepStartMs) skip = "out of time";
	else if (!sleepWindowOpen(gen, dry)) skip = "sleep was interrupted";
	else if (!openSession(d.dev, cl, 2, 100)) skip = "busy";
	else {
		probe(d.dev, cl, p);
		if (!descOk(p)) skip = "descriptor not readable";
		else if (msSince(t0) >= kSleepStartMs) skip = "out of time";
		else if (!sleepWindowOpen(gen, dry)) skip = "sleep was interrupted";
		if (skip) d.dev->close(cl);
	}
	if (skip) {
		g.sleepSkipped++;
		logLine("%s %s: not reset (%s)", why, label, skip);
		return;
	}
	IOReturn rr = d.dev->reset();   // 要求会话打开期间调用
	d.dev->close(cl);
	if (rr != kIOReturnSuccess) {
		g.sleepErrors++;
		logLine("%s %s: reset failed 0x%x", why, label, rr);
		return;
	}
	g.sleepResets++;
	Verify v;
	verifyReturned(c, d, d.regId, cl, v, kSleepLimits);
	if (v.result != kVerProbed) {
		g.sleepErrors++;
		logLine("%s %s: reset, but %s (%u ms)", why, label, v.why, msSince(t0));
		return;
	}
	bool ok = isHealthy(v.q);
	uint16_t st = v.q.status;
	v.dev->close(cl);
	// 远程唤醒位由系统的驱动设置，这里只是给它一点时间；会话要关着，不挡驱动
	for (uint32_t i = 0; i < 3 && ok && !(st & kRemoteWakeup) && msSince(t0) + 2000 < kSleepHoldMs && sleepWindowOpen(gen, dry); i++) {
		IOSleep(200);
		if (!openSession(v.dev, cl, 1, 0)) break;
		Probe q;
		probe(v.dev, cl, q);
		v.dev->close(cl);
		ok = isHealthy(q);
		st = q.status;
	}
	v.dev->release();
	if (ok) {
		g.sleepReady++;
		if (!dry && g.sleepMarkCount < kMaxKnown) g.sleepMark[g.sleepMarkCount++] = d.id;
	} else {
		g.sleepErrors++;
	}
	logLine("%s %s: GET_STATUS 0x%x -> reset -> %s, status 0x%x, remote wakeup %s, HID driver %s (%u ms)", why, label, p.rs,
	        ok ? "ok" : "NOT ok", st, (st & kRemoteWakeup) ? "on" : "off", v.hid ? "attached" : "not attached yet", msSince(t0));
}

void preSleepPass(uint32_t gen, uint32_t mode, bool dry) {
	uint64_t t0 = mach_absolute_time();
	Config c;
	getConfig(c);
	IOService *cl = client();
	bool locked = false;
	for (uint32_t t = 0; cl && !(locked = IOLockTryLock(g.workLock)) && t < kSleepLockMs; t += 50) IOSleep(50);
	if (!locked) {
		g.sleepSkipped++;
		logLine("pre-sleep reset skipped: %s", cl ? "a check is still running" : "plugin service not ready");
		return;
	}
	if (!dry) {
		g.sleepMarkCount = 0;
		g.sleepMarkGen = gen;
	}
	for (auto &d : scanDevs) d = Dev {};
	uint32_t n = collect(c, scanDevs, kMaxDevs), hit = 0;
	for (uint32_t i = 0; i < n; i++) {
		const Dev &d = scanDevs[i];
		if (mode >= 2 || inList(g.known, g.knownCount, d.id.vid, d.id.pid) || inList(c.sleepDev, c.sleepDevCount, d.id.vid, d.id.pid)) {
			hit++;
			preSleepOne(c, d, gen, dry, t0, cl);
		}
		d.dev->release();
	}
	if (dry && !hit) logLine("test 4 (pre-sleep drill): no matching keyboard among %u", n);
	if (!dry) g.sleepHoldMs = msSince(t0);
	IOLockUnlock(g.workLock);
}

// 放行这次入睡。sleepThread 与 holdThread 都会调用，只有先取到 ref 的那个真正确认，不会重复
bool releaseSleep(uint32_t gen) {
	IOSimpleLockLock(g.schedLock);
	void *ref = g.sleepRefGen == gen ? g.sleepRef : nullptr;
	if (ref) g.sleepRef = nullptr;
	IOSimpleLockUnlock(g.schedLock);
	if (ref) acknowledgeSleepWakeNotification(ref);
	return ref != nullptr;
}

void holdThread(thread_call_param_t, thread_call_param_t param) {
	if (!releaseSleep(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param)))) return;
	g.sleepTimeouts++;
	logLine("pre-sleep reset overran %u ms - sleep released", kSleepHoldMs);
}

void sleepThread(thread_call_param_t, thread_call_param_t param) {
	uint32_t gen = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param));
	IOSimpleLockLock(g.schedLock);
	uint32_t mode = g.sleepMode;
	IOSimpleLockUnlock(g.schedLock);
	preSleepPass(gen, mode, false);
	schedulePublish();
	thread_call_cancel(g.holdCall);
	releaseSleep(gen);
	IOSimpleLockLock(g.schedLock);
	g.sleepBusy = false;
	IOSimpleLockUnlock(g.schedLock);
}

// ---- 调度 ----

thread_call_param_t wakeParam(uint32_t gen, uint32_t pass, uint32_t tries) {
	return reinterpret_cast<thread_call_param_t>((static_cast<uintptr_t>(gen) << 8) | ((pass & 0xf) << 4) | (tries & 0xf));
}

void wakeThread(thread_call_param_t, thread_call_param_t param) {
	auto v = reinterpret_cast<uintptr_t>(param);
	uint32_t gen = static_cast<uint32_t>(v >> 8), pass = (v >> 4) & 0xf, tries = v & 0xf;
	IOSimpleLockLock(g.schedLock);
	bool stale = gen != g.wakeGen || g.sleeping;
	IOSimpleLockUnlock(g.schedLock);
	if (stale) {
		g.staleSkipped++;
		logLine("wake check %u (wake #%u): superseded by sleep or a newer wake - skipped", pass, gen);
		schedulePublish();
		return;
	}
	if (!runPass(pass == 1 ? kWake1 : kWake2, gen, gen)) {
		IOSimpleLockLock(g.schedLock);
		bool again = tries + 1 < kServiceRetries && gen == g.wakeGen && !g.sleeping;
		if (again) {
			uint64_t dl = mach_absolute_time() + msToAbs(1000);
			thread_call_enter1_delayed(g.wakeCall, wakeParam(gen, pass, tries + 1), dl);
		}
		IOSimpleLockUnlock(g.schedLock);
		logLine("wake check %u: plugin service not ready%s", pass, again ? " - retrying in 1 s" : " - giving up");
		schedulePublish();
		return;
	}
	if (pass == 1) {
		Config c;
		getConfig(c);
		if (c.recheckDelayMs > c.wakeDelayMs) {
			IOSimpleLockLock(g.schedLock);
			if (gen == g.wakeGen && !g.sleeping) {   // 按唤醒时刻算，不随第一轮耗时推后；已过期则立即执行
				uint64_t dl = g.wakeAbs + msToAbs(c.recheckDelayMs);
				thread_call_enter1_delayed(g.wakeCall, wakeParam(gen, 2, 0), dl);
			}
			IOSimpleLockUnlock(g.schedLock);
		}
	}
}

void testThread(thread_call_param_t, thread_call_param_t param) {
	int reason = static_cast<int>(reinterpret_cast<uintptr_t>(param));
	IOSimpleLockLock(g.schedLock);
	uint32_t gen = g.wakeGen;
	uint32_t key = 0x80000000u | (++g.testSeq & 0x7fffffffu);   // 自检的重置预算与唤醒分开
	uint32_t mode = g.sleepMode;
	IOSimpleLockUnlock(g.schedLock);
	if (reason == kTestSleep) {
		preSleepPass(gen, mode ? mode : 1, true);
		schedulePublish();
		return;
	}
	if (!runPass(reason, gen, key)) {
		logLine("%s: plugin service not ready", reasonName(reason));
		schedulePublish();
	}
}

int testHandler SYSCTL_HANDLER_ARGS {
	int val = 0;
	int err = sysctl_handle_int(oidp, &val, 0, req);
	if (err || !req->newptr) return err;
	if (val < kTestCheck || val > kTestSleep) return EINVAL;
	if (!g.enabled || !g.testCall) return ENXIO;
	thread_call_enter1(g.testCall, reinterpret_cast<thread_call_param_t>(static_cast<uintptr_t>(val)));
	return 0;
}

int sleepModeHandler SYSCTL_HANDLER_ARGS {
	int val = static_cast<int>(g.sleepMode);
	int err = sysctl_handle_int(oidp, &val, 0, req);
	if (err || !req->newptr) return err;
	if (val < 0 || val > 2) return EINVAL;
	if (!g.enabled || !g.sleepCall || !g.holdCall) return ENXIO;
	IOSimpleLockLock(g.schedLock);
	g.sleepMode = static_cast<uint32_t>(val);
	IOSimpleLockUnlock(g.schedLock);
	logLine("pre-sleep reset mode set to %d", val);
	schedulePublish();
	return 0;
}

// boot-arg regkbsleep：只接受 0-2。写错时不猜，保持关闭并在日志里说明
void applySleepBootArg(int val) {
	if (val < 0 || val > 2) {
		logLine("boot-arg regkbsleep=%d is not 0, 1 or 2 - ignored, pre-sleep reset stays off", val);
		return;
	}
	g.sleepMode = static_cast<uint32_t>(val);
}

void doWake() {
	g.wakes++;
	if (!g.enabled) return;
	Config c;
	getConfig(c);
	uint64_t delta = msToAbs(c.wakeDelayMs);
	IOSimpleLockLock(g.schedLock);
	uint32_t gen = ++g.wakeGen;
	g.sleeping = false;
	g.wakeAbs = mach_absolute_time();
	thread_call_enter1_delayed(g.wakeCall, wakeParam(gen, 1, 0), g.wakeAbs + delta);
	IOSimpleLockUnlock(g.schedLock);
}

// 入睡被取消（kIOMessageSystemWillNotSleep）。没进入入睡流程时什么也不做，不影响已安排的唤醒检查
void doSleepCancelled() {
	if (!g.enabled) return;
	IOSimpleLockLock(g.schedLock);
	if (g.sleeping) {
		g.sleeping = false;
		g.wakeGen++;
	}
	IOSimpleLockUnlock(g.schedLock);
}

// 在电源管理工作循环上调用，不能阻塞。返回要内核等待的微秒数，0 = 不等；非 0 时由 sleepThread 或 holdThread 放行 ref
uint32_t doSleep(void *ref) {
	if (!g.enabled) return 0;
	IOSimpleLockLock(g.schedLock);
	uint32_t gen = ++g.wakeGen;
	g.sleeping = true;
	bool hold = ref && g.sleepMode != 0 && g.sleepCall && g.holdCall && !g.sleepBusy;
	if (hold) {
		g.sleepBusy = true;
		g.sleepRef = ref;
		g.sleepRefGen = gen;
	}
	IOSimpleLockUnlock(g.schedLock);
	thread_call_cancel(g.wakeCall);
	if (!hold) return 0;
	auto p = reinterpret_cast<thread_call_param_t>(static_cast<uintptr_t>(gen));
	thread_call_enter1_delayed(g.holdCall, p, mach_absolute_time() + msToAbs(kSleepHoldMs));
	thread_call_enter1(g.sleepCall, p);
	return kSleepHoldMs * 1000;
}
// @replay-end kbd

// ---------------------------------------------------------------------------------------------
// 属性读取
// ---------------------------------------------------------------------------------------------

IOService *client() { return ADDPR(selfInstance); }

uint32_t numProp(IORegistryEntry *e, const char *k, uint32_t def) {
	auto n = OSDynamicCast(OSNumber, e->getProperty(k));
	return n ? n->unsigned32BitValue() : def;
}

bool strProp(IORegistryEntry *e, const char *k, char *out, size_t len) {
	auto s = OSDynamicCast(OSString, e->getProperty(k));
	if (!s || s->getLength() == 0) return false;
	strlcpy(out, s->getCStringNoCopy(), len);
	return true;
}

bool isKeyboardInterface(IORegistryEntry *e) {
	return numProp(e, "bInterfaceClass", 0xff) == 3 && numProp(e, "bInterfaceProtocol", 0) == 1;
}

bool hasKeyboardInterface(IORegistryEntry *dev) {
	bool kb = false;
	if (OSIterator *it = dev->getChildIterator(gIOServicePlane)) {
		while (OSObject *o = it->getNextObject()) {
			auto e = OSDynamicCast(IORegistryEntry, o);
			if (e && isKeyboardInterface(e)) { kb = true; break; }
		}
		it->release();
	}
	return kb;
}

// 键盘接口下是否已挂上驱动（HID 驱动匹配完成的参考）
bool hidDriverAttached(IORegistryEntry *dev) {
	bool ok = false;
	if (OSIterator *it = dev->getChildIterator(gIOServicePlane)) {
		while (!ok) {
			OSObject *o = it->getNextObject();
			if (!o) break;
			auto e = OSDynamicCast(IORegistryEntry, o);
			if (!e || !isKeyboardInterface(e)) continue;
			if (OSIterator *ci = e->getChildIterator(gIOServicePlane)) {
				ok = ci->getNextObject() != nullptr;
				ci->release();
			}
		}
		it->release();
	}
	return ok;
}

void fillName(IORegistryEntry *e, char *out, size_t len) {
	if (strProp(e, "USB Product Name", out, len) || strProp(e, "kUSBProductString", out, len)) return;
	strlcpy(out, e->getName(), len);
}

// [{idVendor, idProduct}] 列表
uint32_t readIdList(IOService *svc, const char *key, Extra *out, uint32_t max) {
	uint32_t n = 0;
	auto arr = OSDynamicCast(OSArray, svc->getProperty(key));
	for (unsigned i = 0; arr && i < arr->getCount() && n < max; i++) {
		auto dict = OSDynamicCast(OSDictionary, arr->getObject(i));
		if (!dict) continue;
		auto v = OSDynamicCast(OSNumber, dict->getObject("idVendor"));
		auto p = OSDynamicCast(OSNumber, dict->getObject("idProduct"));
		if (!v || !p) continue;
		out[n].vid = static_cast<uint16_t>(v->unsigned32BitValue());
		out[n].pid = static_cast<uint16_t>(p->unsigned32BitValue());
		n++;
	}
	return n;
}

void readRawConfig(IOService *svc, Config &c) {
	if (auto n = OSDynamicCast(OSNumber, svc->getProperty("KeyboardWakeDelayMs"))) c.wakeDelayMs = n->unsigned32BitValue();
	if (auto n = OSDynamicCast(OSNumber, svc->getProperty("KeyboardRecheckDelayMs"))) c.recheckDelayMs = n->unsigned32BitValue();
	c.extraCount = readIdList(svc, "KeyboardExtraDevices", c.extra, kMaxExtra);
	c.sleepDevCount = readIdList(svc, "KeyboardSleepResetDevices", c.sleepDev, kMaxKnown);
}

// ---------------------------------------------------------------------------------------------
// ioreg 发布（在工作锁空闲时取一致快照；检查进行中就 1 s 后再试）
// ---------------------------------------------------------------------------------------------

#define NUM(v) OSNumber::withNumber(static_cast<unsigned long long>(v), 32)

void setObj(OSDictionary *d, const char *k, OSObject *o) {
	if (o) { d->setObject(k, o); o->release(); }
}

void publishThread(thread_call_param_t, thread_call_param_t) {
	IOService *svc = client();
	if (!svc) {
		if (++publishTries < 30 && publishCall) {
			uint64_t dl;
			clock_interval_to_deadline(2, kSecondScale, &dl);
			thread_call_enter_delayed(publishCall, dl);
		}
		return;
	}
	if (g.workLock && !IOLockTryLock(g.workLock)) {
		uint64_t dl;
		clock_interval_to_deadline(1, kSecondScale, &dl);
		thread_call_enter_delayed(publishCall, dl);
		return;
	}
	State s = g;   // 快照（计数与设备列表）
	if (g.workLock) IOLockUnlock(g.workLock);
	Config c = s.cfg;

	OSDictionary *d = OSDictionary::withCapacity(28);
	if (!d) return;
	setObj(d, "Version", OSString::withCString(xStringify(MODULE_VERSION)));
	setObj(d, "Status", OSString::withCString(s.status));
	setObj(d, "Enabled", OSNumber::withNumber(s.enabled ? 1ULL : 0ULL, 8));
	setObj(d, "Wake Notifications", OSNumber::withNumber(s.wakeNotifications ? 1ULL : 0ULL, 8));
	setObj(d, "Wake Delay ms", NUM(c.wakeDelayMs));
	setObj(d, "Recheck Delay ms", NUM(c.recheckDelayMs));
	setObj(d, "Wakes Seen", NUM(s.wakes));
	setObj(d, "Passes", NUM(s.passes));
	setObj(d, "Checks", NUM(s.checks));
	setObj(d, "Defect Found", NUM(s.defects));
	setObj(d, "Resets", NUM(s.resetsDone));
	setObj(d, "Recovered", NUM(s.recovered));
	setObj(d, "HID Driver Ready", NUM(s.hidReady));
	setObj(d, "Not Recovered", NUM(s.notRecovered));
	setObj(d, "Unverified", NUM(s.unverified));
	setObj(d, "Not Returned", NUM(s.notReturned));
	setObj(d, "Identity Mismatch", NUM(s.identityMismatch));
	setObj(d, "Reset Errors", NUM(s.resetErrors));
	setObj(d, "Busy Skipped", NUM(s.busy));
	setObj(d, "Reset Skipped", NUM(s.skipped));
	setObj(d, "Stale Checks Skipped", NUM(s.staleSkipped));
	setObj(d, "Other Failures", NUM(s.otherFailures));
	setObj(d, "Sleep Reset Mode", NUM(s.sleepMode));
	setObj(d, "Sleep Resets", NUM(s.sleepResets));
	setObj(d, "Sleep Resets Ready", NUM(s.sleepReady));
	setObj(d, "Sleep Reset Skipped", NUM(s.sleepSkipped));
	setObj(d, "Sleep Reset Errors", NUM(s.sleepErrors));
	setObj(d, "Sleep Hold ms", NUM(s.sleepHoldMs));
	setObj(d, "Sleep Hold Timeouts", NUM(s.sleepTimeouts));
	setObj(d, "Defects After Sleep Reset", NUM(s.defectsAfterReset));
	if (OSArray *kl = OSArray::withCapacity(kMaxKnown)) {
		for (uint32_t i = 0; i < s.knownCount && i < kMaxKnown; i++) {
			char id[12];
			snprintf(id, sizeof(id), "%04x:%04x", s.known[i].vid, s.known[i].pid);
			if (OSString *str = OSString::withCString(id)) { kl->setObject(str); str->release(); }
		}
		d->setObject("Defective Models", kl);
		kl->release();
	}
	if (OSArray *kl = OSArray::withCapacity(kMaxDevs)) {
		for (uint32_t i = 0; i < s.seenCount && i < kMaxDevs; i++)
			if (OSString *str = OSString::withCString(s.seen[i])) { kl->setObject(str); str->release(); }
		d->setObject("Keyboards", kl);
		kl->release();
	}
	if (logLock) {
		OSArray *a = OSArray::withCapacity(kLogLines);
		auto copy = static_cast<char (*)[kLogLen]>(IOMalloc(sizeof(logRing)));   // 不放栈上
		if (a && copy) {
			uint32_t cnt, head;
			IOSimpleLockLock(logLock);
			cnt = logCount; head = logHead;
			memcpy(copy, logRing, sizeof(logRing));
			IOSimpleLockUnlock(logLock);
			for (uint32_t i = 0; i < cnt; i++) {
				uint32_t idx = (head + kLogLines - cnt + i) % kLogLines;
				if (OSString *str = OSString::withCString(copy[idx])) { a->setObject(str); str->release(); }
			}
			d->setObject("Log", a);
		}
		if (copy) IOFree(copy, sizeof(logRing));
		if (a) a->release();
	}
	svc->setProperty("Keyboard", d);
	d->release();
}

struct sysctl_oid testOid {
	&sysctl__debug_children, {nullptr}, OID_AUTO, static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED),
	nullptr, 0, "regression_kb_test", testHandler, "I",
	"Regression keyboard test: 1 = check all keyboards, 2 = check and fix the stalled-GET_STATUS defect, 3 = force re-enumerate all keyboards, 4 = drill the pre-sleep reset", SYSCTL_OID_VERSION, 0
};

struct sysctl_oid sleepOid {
	&sysctl__debug_children, {nullptr}, OID_AUTO, static_cast<int>(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED),
	nullptr, 0, "regression_kb_sleep", sleepModeHandler, "I",
	"Regression pre-sleep keyboard reset: 0 = off, 1 = keyboards known to freeze, 2 = all keyboards", SYSCTL_OID_VERSION, 0
};

} // namespace

void start() {
	logLock = IOSimpleLockAlloc();
	publishCall = thread_call_allocate(publishThread, nullptr);
	if (checkKernelArgument("-regkboff")) {
		g.status = "disabled by -regkboff";
		logLine("keyboard module %s", g.status);
	} else {
		g.cfgLock = IOLockAlloc();
		g.workLock = IOLockAlloc();
		g.schedLock = IOSimpleLockAlloc();
		// 同步 USB 请求与秒级等待：用普通内核优先级，而不是 thread_call 默认的高优先级
		g.wakeCall = thread_call_allocate_with_priority(wakeThread, nullptr, THREAD_CALL_PRIORITY_KERNEL);
		g.testCall = thread_call_allocate_with_priority(testThread, nullptr, THREAD_CALL_PRIORITY_KERNEL);
		g.sleepCall = thread_call_allocate_with_priority(sleepThread, nullptr, THREAD_CALL_PRIORITY_KERNEL);   // 失败只影响入睡前重置
		g.holdCall = thread_call_allocate(holdThread, nullptr);   // 默认高优先级：兜底放行要准时
		int mode = 0;
		if (g.sleepCall && g.holdCall && lilu_get_boot_args("regkbsleep", &mode, sizeof(mode))) applySleepBootArg(mode);
		if (g.cfgLock && g.workLock && g.schedLock && g.wakeCall && g.testCall && publishCall) {
			sysctl_register_oid(&testOid);
			sysctl_register_oid(&sleepOid);
			g.enabled = true;
			g.status = "active, waiting for wake notification registration";
			logLine("keyboard module on (defect: descriptor ok + GET_STATUS stalled 0x%x/0x%x)%s", kStallHost, kStallLegacy,
			        logLock ? "" : "; log ring unavailable");
			if (g.sleepMode) logLine("pre-sleep reset mode %u (boot-arg)", g.sleepMode);
		} else {
			g.status = "allocation failed - inactive";
			logLine("keyboard module %s (cfg %d work %d sched %d wake %d test %d publish %d)", g.status, g.cfgLock != nullptr,
			        g.workLock != nullptr, g.schedLock != nullptr, g.wakeCall != nullptr, g.testCall != nullptr, publishCall != nullptr);
		}
	}
	if (publishCall) {
		uint64_t dl;
		clock_interval_to_deadline(20, kSecondScale, &dl);
		thread_call_enter_delayed(publishCall, dl);
	}
}

void onWake() { doWake(); }

uint32_t onSleep(void *ref) { return doSleep(ref); }

void onSleepCancelled() { doSleepCancelled(); }

void setWakeNotifications(bool ok, bool final) {
	g.wakeNotifications = ok;
	if (g.enabled) {
		if (ok) g.status = "active: checks all USB keyboards after wake";
		else if (final) g.status = "wake notifications could not be registered - no automatic checks";
	}
	if (ok) logLine("wake notifications registered");
	else if (final) logLine("wake notifications could not be registered - only manual tests will run");
	schedulePublish();
}

} // namespace kbd
