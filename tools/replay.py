#!/usr/bin/env python3
"""Regression 0.1.1 离线逻辑回放。用法：python3 tools/replay.py [工程根目录]
按源码中的 @replay-begin/@replay-end 标记提取函数（不依赖行号），用桩替换 IOKit、USB 设备、时钟、
thread_call、工作循环与私有字段，在临时目录编译运行。不链接内核、不碰设备。
覆盖独立审查 replay-final.py 的 29 个场景（按 0.1.1 的结构改写，期望全部满足），外加新增修复的测试。
全部通过退出 0，有失败退出 1，编译或提取失败退出 2。
"""
import subprocess, sys, tempfile
from pathlib import Path

root = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent).resolve()
src = root / 'Regression'

def region(path, name):
    text = path.read_text(encoding='utf-8')
    b, e = f'// @replay-begin {name}\n', f'// @replay-end {name}\n'
    if text.count(b) != 1 or text.count(e) != 1:
        sys.exit(f'marker {name} missing or duplicated in {path.name}')
    i = text.index(b) + len(b); j = text.index(e, i)
    return f'\n#line {text[:i].count(chr(10)) + 1} "{path.name}"\n' + text[i:j] + '\n#line 1 "mock.cpp"\n'

COMMON = r'''
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <cerrno>
#include <vector>
#include <algorithm>
using IOReturn = int32_t;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnNotOpen = (IOReturn)0xe00002cd;
constexpr IOReturn kIOReturnError = (IOReturn)0xe00002bc;
constexpr IOReturn kIOReturnTimeout = (IOReturn)0xe00002d6;
constexpr IOReturn kIOReturnNotFound = (IOReturn)0xe00002f0;
using thread_call_param_t = void *;
struct Call { thread_call_param_t param = nullptr; uint64_t deadline = 0; bool pending = false; };
using thread_call_t = Call *;
uint64_t now = 0;
constexpr uint32_t kMillisecondScale = 1;
void IOSleep(uint32_t ms) { now += ms; }
struct IOLock {}; void IOLockLock(IOLock *) {} void IOLockUnlock(IOLock *) {}
struct IOSimpleLock {}; void IOSimpleLockLock(IOSimpleLock *) {} void IOSimpleLockUnlock(IOSimpleLock *) {}
int logCount = 0; char lastLog[512];
void logLine(const char *fmt, ...) {
	++logCount; va_list va; va_start(va, fmt); vsnprintf(lastLog, sizeof lastLog, fmt, va); va_end(va);
	if (getenv("REPLAY_VERBOSE")) printf("        log: %s\n", lastLog);
}
void schedulePublish() {}
struct sysctl_req { void *newptr; int value; };
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, sysctl_req *req)
int sysctl_handle_int(void *, int *v, int, sysctl_req *req) { if (req->newptr) *v = req->value; return 0; }
int total = 0, failed = 0;
void check(const char *name, bool ok) { ++total; if (!ok) ++failed; printf("%s  %s\n", ok ? "PASS" : "FAIL", name); }
'''

KBD = COMMON + r'''
constexpr size_t kLogLen = 200;   // 与 kern_kbd.cpp 日志环一致
uint64_t mach_absolute_time() { return now; }
void clock_interval_to_absolutetime_interval(uint32_t ms, uint32_t, uint64_t *r) { *r = ms; }
bool thread_call_enter1_delayed(Call *c, thread_call_param_t p, uint64_t dl) { c->param = p; c->deadline = dl; c->pending = true; return true; }
bool thread_call_enter1(Call *c, thread_call_param_t p) { return thread_call_enter1_delayed(c, p, now); }
bool thread_call_cancel(Call *c) { bool w = c->pending; c->pending = false; return w; }
namespace StandardUSB { struct DeviceRequest { uint8_t bmRequestType; uint8_t bRequest; uint16_t wValue; uint16_t wIndex; uint16_t wLength; }; }
enum { kRequestDirectionIn = 1, kRequestTypeStandard = 0, kRequestRecipientDevice = 0 };
inline uint8_t makeDeviceRequestbmRequestType(int d, int t, int r) { return (uint8_t)((d << 7) | (t << 5) | r); }
constexpr uint8_t kDeviceRequestGetStatus = 0, kDeviceRequestGetDescriptor = 6, kDescriptorTypeDevice = 1;
const char *kIOUSBHostDeviceClassName = "IOUSBHostDevice";
struct OSObject { virtual ~OSObject() {} int refs = 1; void retain() { ++refs; } void release() { --refs; } };
struct OSDictionary : OSObject {};
struct OSIterator : OSObject { size_t i = 0; std::vector<OSObject *> items; OSObject *getNextObject() { return i < items.size() ? items[i++] : nullptr; } };
struct IORegistryEntry : OSObject {};
struct IOService : IORegistryEntry { static OSDictionary *serviceMatching(const char *); static OSIterator *getMatchingServices(OSDictionary *); };
#define OSDynamicCast(T, x) dynamic_cast<T *>(x)
struct IOUSBHostDevice;
std::vector<IOUSBHostDevice *> present;
void sleepHook();
struct IOUSBHostDevice : IOService {
	uint32_t loc = 0x14330000; uint16_t vid = 0x0b05, pid = 0x1951; uint64_t id = 1; const char *serial = nullptr;
	bool keyboard = true, busy = false, inactive = false, hid = true;
	int stalls = 0; IOReturn descRc = 0, quietRc = 0, resetRc = 0; uint32_t bd = 18, bs = 2; uint8_t dlen = 18, dtype = 1; int dvid = -1, dpid = -1;
	int opens = 0, held = 0, resets = 0, statusCalls = 0, sleepAtStatusCall = 0;
	IOUSBHostDevice *replacement = nullptr; uint64_t visibleAt = 0; uint32_t appearDelay = 500;
	bool isInactive() { return inactive; }
	uint64_t getRegistryEntryID() { return id; }
	bool open(IOService *, unsigned = 0) { ++opens; if (busy) return false; ++held; return true; }
	void close(IOService *, unsigned = 0) { if (--held < 0) { printf("ABORT close without open\n"); abort(); } }
	IOReturn waitQuiet(uint64_t) { return quietRc; }
	IOReturn reset() {
		if (held != 1) { printf("ABORT reset without an open session\n"); abort(); }
		++resets;
		if (resetRc) return resetRc;
		inactive = true;
		present.erase(std::remove(present.begin(), present.end(), this), present.end());
		if (replacement) { replacement->visibleAt = now + appearDelay; present.push_back(replacement); }
		return kIOReturnSuccess;
	}
	IOReturn deviceRequest(IOService *, StandardUSB::DeviceRequest &q, void *buf, uint32_t &bytes, uint32_t) {
		if (q.bRequest == kDeviceRequestGetDescriptor) {
			uint8_t d[18] = {}; d[0] = dlen; d[1] = dtype;
			uint16_t v = dvid >= 0 ? dvid : vid, p = dpid >= 0 ? dpid : pid;
			d[8] = v & 0xff; d[9] = v >> 8; d[10] = p & 0xff; d[11] = p >> 8;
			memcpy(buf, d, std::min<uint32_t>(bd, 18)); bytes = bd; return descRc;
		}
		++statusCalls;
		if (sleepAtStatusCall && statusCalls == sleepAtStatusCall) sleepHook();
		if (stalls > 0) { --stalls; bytes = 0; return (IOReturn)0xe0005000; }
		uint16_t st = 2; memcpy(buf, &st, 2); bytes = bs; return kIOReturnSuccess;
	}
};
OSDictionary matchDict; OSIterator iterObj;
OSDictionary *IOService::serviceMatching(const char *) { return &matchDict; }
OSIterator *IOService::getMatchingServices(OSDictionary *) {
	iterObj.items.clear(); iterObj.i = 0;
	for (auto d : present) if (now >= d->visibleAt) iterObj.items.push_back(d);
	return &iterObj;
}
IOService selfSvc; bool clientNull = false;
IOService *client() { return clientNull ? nullptr : &selfSvc; }
uint32_t numProp(IORegistryEntry *e, const char *k, uint32_t def) {
	auto d = dynamic_cast<IOUSBHostDevice *>(e); if (!d) return def;
	if (!strcmp(k, "locationID")) return d->loc; if (!strcmp(k, "idVendor")) return d->vid; if (!strcmp(k, "idProduct")) return d->pid; return def;
}
bool strProp(IORegistryEntry *e, const char *k, char *out, size_t len) {
	auto d = dynamic_cast<IOUSBHostDevice *>(e); if (!d || !d->serial || strcmp(k, "USB Serial Number")) return false;
	snprintf(out, len, "%s", d->serial); return true;
}
bool hasKeyboardInterface(IORegistryEntry *e) { auto d = dynamic_cast<IOUSBHostDevice *>(e); return d && d->keyboard; }
bool hidDriverAttached(IORegistryEntry *e) { auto d = dynamic_cast<IOUSBHostDevice *>(e); return d && d->hid; }
void fillName(IORegistryEntry *, char *out, size_t len) { snprintf(out, len, "mock"); }
struct Config;
void readRawConfig(IOService *svc, Config &c);
''' + region(src / 'kern_kbd.cpp', 'kbd') + r'''
struct MockCfg { uint32_t wake = 3000, recheck = 12000, extra = 0; bool nest = false, partialSeen = false; int depth = 0; } mockCfg;
void readRawConfig(IOService *, Config &c) {
	c.wakeDelayMs = mockCfg.wake;
	if (mockCfg.nest && mockCfg.depth == 0) {   // 解析到一半时插入一次读取：不应看到"已就绪但不完整"的配置
		mockCfg.depth++;
		Config seen; bool ready = getConfig(seen);
		if (ready && (seen.wakeDelayMs != (mockCfg.wake < 500 ? 500 : mockCfg.wake) || seen.recheckDelayMs != 12000)) mockCfg.partialSeen = true;
		mockCfg.depth--;
	}
	c.recheckDelayMs = mockCfg.recheck;
	for (uint32_t i = 0; i < mockCfg.extra && i < kMaxExtra; i++) c.extra[i] = Extra {uint16_t(0x1000 + i), 1};
	c.extraCount = mockCfg.extra;
}
void sleepHook() { doSleep(); }
Call wakeC, testC; IOLock L1, L2; IOSimpleLock S1;
IOUSBHostDevice A, B, C;
void init() {
	now = 0; g = State {}; g.cfgLock = &L1; g.workLock = &L2; g.schedLock = &S1; g.wakeCall = &wakeC; g.testCall = &testC; g.enabled = true;
	wakeC = Call {}; testC = Call {}; mockCfg = MockCfg {}; clientNull = false;
	A = IOUSBHostDevice {}; B = IOUSBHostDevice {}; C = IOUSBHostDevice {}; B.id = 2; C.id = 3;
	A.replacement = &B; present.clear(); present.push_back(&A);
}
void noLeak() { if (A.held || B.held || C.held) { printf("ABORT session left open\n"); abort(); } }
void pass(int reason = kWake1) { uint32_t gen = g.wakeGen; runPass(reason, gen, isWakeReason(reason) ? gen : 0x80000001u); noLeak(); }
void runCall(Call &c, void (*fn)(thread_call_param_t, thread_call_param_t)) { c.pending = false; if (c.deadline > now) now = c.deadline; fn(nullptr, c.param); noLeak(); }
uint32_t paramPass(const Call &c) { return (reinterpret_cast<uintptr_t>(c.param) >> 4) & 0xf; }
uint32_t paramGen(const Call &c) { return uint32_t(reinterpret_cast<uintptr_t>(c.param) >> 8); }
int main() {
	// --- 审查 replay-final.py 的 USB 场景（按 0.1.1 改写） ---
	init(); pass(); check("USB healthy device left alone", A.resets == 0 && g.checks == 1);
	init(); A.stalls = 1; pass(); check("USB one STALL then success left alone", !A.resets && !g.defects);
	init(); A.busy = true; pass(); check("USB busy device skipped", !A.resets && g.busy == 1);
	init(); A.stalls = 2; A.bd = 17; pass(); check("USB short descriptor prevents reset", !A.resets);
	init(); A.stalls = 2; pass(kTestCheck); check("USB check-only avoids reset", !A.resets && g.defects == 1);
	init(); A.stalls = 2; pass(); check("USB double STALL then normal return", A.resets == 1 && g.recovered == 1);
	init(); A.stalls = 2; B.loc = 0x14320000; pass(); check("USB do not follow a device on another port", !B.opens && !g.recovered && g.notReturned == 1);
	init(); A.stalls = 2; B.keyboard = false; B.vid = 0x77; B.pid = 0x99; pass();
	check("USB do not credit a different non-keyboard at the same port", !g.recovered && g.identityMismatch == 1 && !B.opens);
	init(); A.stalls = 2; B.keyboard = false; B.vid = 0x77; B.pid = 0x99; B.stalls = 2; pass();
	check("USB no second reset of a different non-keyboard", !B.resets);
	init(); A.stalls = 2; B.busy = true; pass();
	check("USB busy verification stays separate from confirmed non-recovery", B.opens > 0 && g.unverified == 1 && !g.notRecovered && !g.recovered);
	init(); A.stalls = 2; B.descRc = kIOReturnError; pass(); check("USB recovery requires a readable descriptor", !g.recovered && g.notRecovered == 1);
	init(); A.stalls = 2; B.bs = 1; pass(); check("USB recovery requires two status bytes", !g.recovered && g.notRecovered == 1);
	init(); A.stalls = 2; B.quietRc = kIOReturnTimeout; pass();
	check("USB readiness failure must not count as confirmed recovery", !g.recovered && g.unverified == 1 && !B.opens);
	init(); doWake(); now = 1000; { int v = kTestCheck; sysctl_req r {&v, v}; testHandler(nullptr, nullptr, 0, &r); }
	check("USB check at +1s preserves the +3s wake job", wakeC.pending && wakeC.deadline == 3000 && paramPass(wakeC) == 1 && testC.pending);
	init(); doWake(); A.stalls = 2; A.replacement = nullptr; runCall(wakeC, wakeThread);
	printf("      second deadline = %llu ms after wake (first pass ended at %llu)\n", (unsigned long long)wakeC.deadline, (unsigned long long)now);
	check("USB +12s target survives an 8s return timeout", wakeC.pending && wakeC.deadline == 12000 && paramPass(wakeC) == 2);
	// --- 审查的配置场景 ---
	init(); mockCfg.wake = 1; mockCfg.recheck = 1; { Config c; getConfig(c); check("Config minimum delay and recheck spacing", c.wakeDelayMs == 500 && c.recheckDelayMs == 1500); }
	init(); mockCfg.wake = 30000; mockCfg.recheck = 70000; { Config c; getConfig(c); check("Config maximum delay and recheck cap", c.wakeDelayMs == 20000 && c.recheckDelayMs == 60000); }
	init(); mockCfg.recheck = 0; mockCfg.extra = 10; { Config c; getConfig(c); check("Config disabled recheck and limit of 8 extra devices", c.recheckDelayMs == 0 && c.extraCount == 8); }
	init(); mockCfg.wake = 4500; mockCfg.nest = true; { Config c; getConfig(c);
		check("Config ready flag must not expose an unfinished configuration", g.cfgReady && c.wakeDelayMs == 4500 && !mockCfg.partialSeen); }
	// --- 0.1.1 新增 ---
	init(); A.stalls = 2; A.dlen = 9; pass(); check("USB malformed descriptor header prevents reset", !A.resets);
	init(); A.stalls = 2; A.serial = "AAA"; B.serial = "BBB"; pass(); check("USB different serial number is not credited", !g.recovered && g.identityMismatch == 1 && !B.resets);
	init(); A.stalls = 2; B.dvid = 0x1234; pass(); check("USB descriptor VID mismatch is not credited", !g.recovered && g.identityMismatch == 1);
	init(); A.stalls = 2; A.loc = 0; pass(); check("USB missing locationID: no follow-up, recovery unverified", A.resets == 1 && g.unverified == 1 && !B.opens && !g.recovered);
	init(); A.stalls = 2; A.resetRc = kIOReturnError; pass(); check("USB reset error counted, nothing verified", g.resetErrors == 1 && !g.recovered && !B.opens);
	init(); A.stalls = 2; B.hid = false; pass(); check("USB HID driver readiness counted separately", g.recovered == 1 && g.hidReady == 0);
	init(); A.stalls = 2; A.replacement = nullptr; pass(); check("USB device that never returns is counted as not returned", g.notReturned == 1 && !g.recovered);
	init(); A.stalls = 2; B.stalls = 4; B.replacement = &C; C.stalls = 4; pass();
	{ bool p1 = A.resets + B.resets == 2 && g.notRecovered == 1; pass(kWake2);
	  check("USB at most 2 resets per device per wake, none after giving up", p1 && C.resets == 0 && g.skipped == 1); }
	init(); doWake(); uint32_t oldGen = paramGen(wakeC); Call old = wakeC; doSleep(); bool cancelled = !wakeC.pending;
	runCall(old, wakeThread); check("USB sleep cancels pending checks; a late old callback is skipped", cancelled && g.staleSkipped == 1 && g.checks == 0 && oldGen == 1);
	init(); doWake(); Call first = wakeC; doWake(); Call second = wakeC; runCall(first, wakeThread);
	check("USB older wake callback does not touch the newer schedule", g.staleSkipped == 1 && !g.checks && wakeC.pending && wakeC.param == second.param);
	init(); doWake(); A.stalls = 2; A.sleepAtStatusCall = 2; runCall(wakeC, wakeThread);
	check("USB no reset once sleep has begun", !A.resets && g.skipped == 1);
	init(); clientNull = true; doWake(); runCall(wakeC, wakeThread);
	check("USB service not ready: wake check retried", wakeC.pending && (reinterpret_cast<uintptr_t>(wakeC.param) & 0xf) == 1);
	printf("kbd: %d cases, %d passed, %d failed\n", total, total - failed, failed);
	return failed ? 1 : 0;
}
'''

HPD = COMMON + r'''
void clock_interval_to_deadline(uint32_t ms, uint32_t, uint64_t *dl) { *dl = now + ms; }
bool thread_call_enter_delayed(Call *c, uint64_t dl) { c->pending = true; c->deadline = dl; return true; }
bool thread_call_enter1(Call *c, thread_call_param_t p) { c->pending = true; c->param = p; c->deadline = now; return true; }
using thread_t = void *; thread_t current_thread() { return (thread_t)0x1; }
using IOOptionBits = uint32_t; constexpr IOOptionBits kUserRequestProbe = 1;
constexpr uint32_t kOffOnline = 0x1e0, kOffSinkCache = 0xa014, kOffRecoverCnt = 0xb4f4, kOffPathCount = 0xb934;
constexpr uint32_t kMaxPorts = 4, kAttrDPIRQ = 0x64706972; constexpr uint64_t kDPEventForceRetrain = 3;
int probeCalls = 0; IOReturn probeRc = 0;
struct OSObject { int32_t refs; void retain() { ++refs; } void release() { --refs; } };
struct IOService : OSObject { IOReturn requestProbe(IOOptionBits) { ++probeCalls; return probeRc; } };
struct FB { int32_t refs = 1; uint8_t mem[0xc000]; };
FB fbs[kMaxPorts];
uint8_t *fbBytes(uint32_t p) { return reinterpret_cast<uint8_t *>(&fbs[p]); }
struct Controller { int32_t portState[kMaxPorts] = {1, 1, 1, 1}; bool fbPresent[kMaxPorts] = {false, true, false, false}; } controller;
void *ctrlPtr = &controller;
uint8_t *fbFor(void *, uint32_t p) { return (p < kMaxPorts && controller.fbPresent[p]) ? fbBytes(p) : nullptr; }
volatile int32_t *stateFor(void *, uint32_t p) { return &controller.portState[p]; }
uint8_t pathObj[0x500]; bool hasPath = true; int32_t pathIdx = 0;
uint8_t *pathFor(uint8_t *, uint32_t, int32_t &idx) { if (!hasPath) return nullptr; idx = pathIdx; return pathObj; }
int recoverReads = 0;
uint32_t recoverCount(uint8_t *fb) { ++recoverReads; return *reinterpret_cast<uint32_t *>(fb + kOffRecoverCnt); }
bool onlineAtGate = false, rearmAtGate = false;
void armWatchdog(uint32_t, const char *, bool);
struct IOWorkLoop {
	using Action = IOReturn (*)(OSObject *, void *, void *, void *, void *);
	IOReturn runAction(Action a, OSObject *t, void *a0 = nullptr, void *a1 = nullptr, void *a2 = nullptr, void *a3 = nullptr) {
		if (onlineAtGate) { fbBytes(1)[kOffOnline] = 1; onlineAtGate = false; }
		if (rearmAtGate) { rearmAtGate = false; armWatchdog(10, "next", true); }
		return a(t, a0, a1, a2, a3);
	}
} loop;
IOWorkLoop *getWL(void *) { return &loop; }
uint8_t hwSink = 1; int sinkRc = 0;
int getSink(void *, void *, void *, uint8_t *cnt) { *cnt = hwSink; return sinkRc; }
int d0rc = 0, d3rc = 0, setPowerCalls = 0;
int setPower(void *, void *, uint8_t st, void *) { ++setPowerCalls; return st == 1 ? d0rc : d3rc; }
IOReturn dpirRc = 0; int setAttrCalls = 0; bool dpirBumpsCounter = false;
IOReturn setAttrFn(void *fb, int32_t, uint32_t, uintptr_t) {
	++setAttrCalls; if (dpirBumpsCounter) (*reinterpret_cast<uint32_t *>((uint8_t *)fb + kOffRecoverCnt))++; return dpirRc;
}
int recoverCalls = 0; int recoverFn(void *, void *) { ++recoverCalls; return 0; }
int orgSPCalls = 0, orgHPCalls = 0; void (*hpEffect)() = nullptr;
void orgSP(void *, uint32_t) { ++orgSPCalls; }
void orgHP(void *, uint32_t) { ++orgHPCalls; if (hpEffect) hpEffect(); }
#define FunctionCast(type, value) (value)
struct State {
	bool active = true, linkRestore = true, selfTest = true, watch = true, verbose = false;
	void (*orgShortPulse)(void *, uint32_t) = orgSP;
	void (*orgHotplug)(void *, uint32_t) = orgHP;
	int (*setDPPower)(void *, void *, uint8_t, void *) = setPower;
	IOReturn (*setAttr)(void *, int32_t, uint32_t, uintptr_t) = setAttrFn;
	int (*recover)(void *, void *) = recoverFn;
	IOWorkLoop *(*getWorkLoop)(void *) = getWL;
	int (*getSinkCount)(void *, void *, void *, uint8_t *) = getSink;
	void **gController = &ctrlPtr;
	thread_t spThread = nullptr; uint32_t spPort = 0xffffffff; uint8_t *pendingFb = nullptr; uint32_t pendingPort = 0;
	uint32_t portMask = 2, targetMask = 2;
	uint32_t shortPulses = 0, hotplugTotal = 0, hotplugFromShortPulse = 0, fixA = 0, fixB = 0, recoverRuns = 0, watchdogProbes = 0, probeErrors = 0, cacheReverts = 0, selfTests = 0;
	Call *wdCall = nullptr; IOSimpleLock *wdLock = nullptr; uint32_t wdGen = 0, wdChecksLeft = 0, wdProbes[kMaxPorts] = {}; const char *wdWhy = "";
	Call *testCall = nullptr;
} g;
''' + region(src / 'kern_regression.cpp', 'hpd-watch') + region(src / 'kern_regression.cpp', 'hpd-restore') + \
      region(src / 'kern_regression.cpp', 'hpd-hooks') + region(src / 'kern_regression.cpp', 'hpd-selftest') + r'''
Call wd, tc; IOSimpleLock wlk;
uint8_t &online(uint32_t p = 1) { return fbBytes(p)[kOffOnline]; }
uint8_t &cache(uint32_t p = 1) { return fbBytes(p)[kOffSinkCache]; }
uint32_t &pathCount(uint32_t p = 1) { return *reinterpret_cast<uint32_t *>(fbBytes(p) + kOffPathCount); }
void init() {
	now = 0; g = State {}; g.wdCall = &wd; g.wdLock = &wlk; g.testCall = &tc; wd = Call {}; tc = Call {};
	controller = Controller {}; ctrlPtr = &controller; memset(fbs, 0, sizeof fbs); for (auto &f : fbs) f.refs = 1;
	hasPath = true; pathIdx = 0; pathCount() = 1; recoverReads = 0; onlineAtGate = rearmAtGate = false; hwSink = 1; sinkRc = 0;
	probeCalls = 0; probeRc = 0; d0rc = d3rc = 0; setPowerCalls = 0; dpirRc = 0; setAttrCalls = 0; dpirBumpsCounter = false; recoverCalls = 0;
	orgSPCalls = orgHPCalls = 0; hpEffect = nullptr;
}
void fromShortPulse(uint32_t p = 1) { g.spThread = current_thread(); g.spPort = p; }
void runWd() { wd.pending = false; watchdogThread(nullptr, nullptr); }
int main() {
	// --- 审查 replay-final.py 的 HPD 场景（按 0.1.1 改写） ---
	init(); controller.portState[1] = 2; online() = 1; hpEffect = [] { controller.portState[1] = 1; cache() = 1; }; fromShortPulse(); wrapHotplug(ctrlPtr, 1);
	check("HPD state 2 to 1 while online is a normal insertion, left to Apple (no B)", !g.fixB && !g.pendingFb && orgHPCalls == 1);
	init(); controller.portState[1] = 2; fromShortPulse(); wrapHotplug(ctrlPtr, 1);
	check("HPD normal insertion while offline bypasses both A and B", !g.fixA && !g.fixB);
	init(); armWatchdog(10, "wake", true); runWd();
	check("HPD offline and sink present triggers probe", probeCalls == 1 && cache() == 1 && fbs[1].refs == 1 && g.wdChecksLeft == 9);
	init(); armWatchdog(3, "wake", true); runWd(); runWd(); runWd(); check("HPD one check cycle caps probes at two", probeCalls == 2);
	init(); armWatchdog(10, "wake", true); g.wdProbes[1] = 2; runWd(); check("HPD no cache update after probe budget exhausted", !probeCalls && cache() == 0);
	init(); armWatchdog(2, "wake", true); probeRc = kIOReturnError; runWd();
	check("HPD rejected probe restores the cache it wrote", probeCalls == 1 && cache() == 0 && g.probeErrors == 1 && g.cacheReverts == 1);
	init(); armWatchdog(10, "wake", true); ctrlPtr = nullptr; runWd();
	check("HPD missing controller schedules a retry or ends the cycle explicitly", wd.pending && g.wdChecksLeft == 9);
	init(); armWatchdog(10, "wake", true); rearmAtGate = true; runWd();
	check("HPD a previous callback must not consume a new cycle's counters", g.wdChecksLeft == 10 && g.wdProbes[1] == 0 && !probeCalls && cache() == 0);
	init(); testThread(nullptr, reinterpret_cast<void *>(3));
	check("HPD read-only self-test keeps cache, port state and probes untouched", cache() == 0 && controller.portState[1] == 1 && !probeCalls && !setPowerCalls);
	init(); armWatchdog(10, "wake", true); onlineAtGate = true; runWd(); check("HPD no probe if online before gate acquisition", !probeCalls);
	init(); g.linkRestore = false; online() = 1; armWatchdog(1, "wake", true); runWd();
	check("HPD watch alone does not access optional recovery counter", recoverReads == 0);
	// --- 0.1.1 新增 ---
	init(); online() = 1; hpEffect = [] { cache() = 1; }; fromShortPulse(); wrapHotplug(ctrlPtr, 1);
	check("HPD 06:50 pattern (state 1, online, sink back) is classified B", g.fixB == 1 && g.pendingFb == fbBytes(1));
	init(); fromShortPulse(); wrapHotplug(ctrlPtr, 1); check("HPD A pattern handled as insert", g.fixA == 1 && orgHPCalls == 1);
	init(); controller.fbPresent[0] = true; fromShortPulse(0); wrapHotplug(ctrlPtr, 0); check("HPD non-target port left untouched", !g.fixA && orgHPCalls == 1);
	init(); g.active = false; fromShortPulse(); wrapHotplug(ctrlPtr, 1); check("HPD inactive hooks only call the original", !g.fixA && orgHPCalls == 1 && !g.hotplugTotal);
	init(); g.pendingFb = (uint8_t *)0x1234; g.pendingPort = 3; g.spPort = 2; wrapShortPulse(ctrlPtr, 1);
	check("HPD nested short-pulse context fully restored", g.pendingFb == (uint8_t *)0x1234 && g.pendingPort == 3 && g.spPort == 2 && orgSPCalls == 1);
	init(); d0rc = 1; check("HPD D0 failure stops link restore", !restoreLink(ctrlPtr, fbBytes(1), 1, "t") && !setAttrCalls && !recoverCalls);
	init(); pathCount() = 2; restoreLink(ctrlPtr, fbBytes(1), 1, "t"); check("HPD multi-path: forced RecoverDPLink skipped", !recoverCalls);
	init(); restoreLink(ctrlPtr, fbBytes(1), 1, "t"); check("HPD single path, link reported OK: forced RecoverDPLink (control)", recoverCalls == 1);
	init(); dpirBumpsCounter = true; restoreLink(ctrlPtr, fbBytes(1), 1, "t"); check("HPD Apple recovered by itself: not forced again", !recoverCalls && g.recoverRuns == 1);
	init(); online() = 1; cache() = 1; d3rc = 1; testThread(nullptr, reinterpret_cast<void *>(2));
	check("HPD self test: power-down failure leaves cache untouched", cache() == 1 && !setAttrCalls && !recoverCalls);
	init(); g.targetMask = 1; online() = 1; cache() = 1; testThread(nullptr, reinterpret_cast<void *>(2));
	check("HPD self test only on target ports", !g.selfTests && !setPowerCalls);
	init(); armWatchdog(10, "wake", true); g.wdProbes[1] = 2; armWatchdog(10, "fix B", false); bool kept = g.wdProbes[1] == 2;
	g.wdChecksLeft = 0; armWatchdog(10, "fix A", false);
	check("HPD A/B during a cycle extend it without resetting the probe budget", kept && g.wdProbes[1] == 0);
	printf("hpd: %d cases, %d passed, %d failed\n", total, total - failed, failed);
	return failed ? 1 : 0;
}
'''

rc_all = 0
with tempfile.TemporaryDirectory(prefix='regression-replay-') as tmp:
    for name, code in (('kbd', KBD), ('hpd', HPD)):
        cpp = Path(tmp) / f'{name}.cpp'; exe = Path(tmp) / name
        cpp.write_text(code, encoding='utf-8')
        r = subprocess.run(['xcrun', 'clang++', '-std=c++17', '-O1', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', str(cpp), '-o', str(exe)])
        if r.returncode:
            print(f'compile failed: {name}'); sys.exit(2)
        r = subprocess.run([str(exe)])
        if r.returncode not in (0, 1):
            print(f'{name}: test program aborted ({r.returncode})'); sys.exit(2)
        rc_all |= r.returncode
print('REPLAY ' + ('PASSED' if rc_all == 0 else 'FAILED'))
sys.exit(rc_all)
