#!/usr/bin/env python3
"""Regression 离线逻辑回放。用法：python3 tools/replay.py [工程根目录]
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
struct IOLock { bool taken = false; }; void IOLockLock(IOLock *) {} void IOLockUnlock(IOLock *) {}
bool IOLockTryLock(IOLock *l) { return !l->taken; }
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
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *r) { *r = t * 1000000ULL; }
int acks = 0; void *ackRef = nullptr; uint64_t ackAt = 0;
IOReturn acknowledgeSleepWakeNotification(void *ref) { ++acks; ackRef = ref; ackAt = now; return 0; }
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
void sleepHook(); void wakeHook(); void hangHook();
struct IOUSBHostDevice : IOService {
	uint32_t loc = 0x14330000; uint16_t vid = 0x0b05, pid = 0x1951; uint64_t id = 1; const char *serial = nullptr;
	bool keyboard = true, busy = false, inactive = false, hid = true;
	int stalls = 0; IOReturn descRc = 0, quietRc = 0, resetRc = 0; uint32_t bd = 18, bs = 2; uint8_t dlen = 18, dtype = 1; int dvid = -1, dpid = -1;
	int opens = 0, held = 0, resets = 0, statusCalls = 0, sleepAtStatusCall = 0, wakeAtStatusCall = 0, noWakeBit = 0; bool hang = false; uint32_t requestMs = 0;
	IOUSBHostDevice *replacement = nullptr; uint64_t visibleAt = 0; uint32_t appearDelay = 500;
	bool isInactive() { return inactive; }
	uint64_t getRegistryEntryID() { return id; }
	bool open(IOService *, unsigned = 0) { ++opens; if (busy) return false; ++held; return true; }
	void close(IOService *, unsigned = 0) { if (--held < 0) { printf("ABORT close without open\n"); abort(); } }
	IOReturn waitQuiet(uint64_t) { return quietRc; }
	IOReturn reset() {
		if (held != 1) { printf("ABORT reset without an open session\n"); abort(); }
		++resets;
		if (hang) hangHook();
		if (resetRc) return resetRc;
		inactive = true;
		present.erase(std::remove(present.begin(), present.end(), this), present.end());
		if (replacement) { replacement->visibleAt = now + appearDelay; present.push_back(replacement); }
		return kIOReturnSuccess;
	}
	IOReturn deviceRequest(IOService *, StandardUSB::DeviceRequest &q, void *buf, uint32_t &bytes, uint32_t) {
		now += requestMs;
		if (q.bRequest == kDeviceRequestGetDescriptor) {
			uint8_t d[18] = {}; d[0] = dlen; d[1] = dtype;
			uint16_t v = dvid >= 0 ? dvid : vid, p = dpid >= 0 ? dpid : pid;
			d[8] = v & 0xff; d[9] = v >> 8; d[10] = p & 0xff; d[11] = p >> 8;
			memcpy(buf, d, std::min<uint32_t>(bd, 18)); bytes = bd; return descRc;
		}
		++statusCalls;
		if (sleepAtStatusCall && statusCalls == sleepAtStatusCall) sleepHook();
		if (wakeAtStatusCall && statusCalls == wakeAtStatusCall) wakeHook();
		if (stalls > 0) { --stalls; bytes = 0; return (IOReturn)0xe0005000; }
		uint16_t st = 2; if (noWakeBit > 0) { --noWakeBit; st = 0; } memcpy(buf, &st, 2); bytes = bs; return kIOReturnSuccess;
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
struct MockCfg { uint32_t wake = 3000, recheck = 12000, extra = 0, sleepDevs = 1; bool nest = false, partialSeen = false; int depth = 0; } mockCfg;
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
	for (uint32_t i = 0; i < mockCfg.sleepDevs && i < kMaxKnown; i++) c.sleepDev[i] = Extra {0x0b05, uint16_t(0x1951 + i)};
	c.sleepDevCount = mockCfg.sleepDevs;
}
void sleepHook() { doSleep(nullptr); }
void wakeHook() { doWake(); }
Call wakeC, testC, sleepC, holdC; int refObj;
void hangHook() { if (holdC.pending) { holdC.pending = false; now = holdC.deadline; holdThread(nullptr, holdC.param); } now += 12000; } IOLock L1, L2; IOSimpleLock S1;
IOUSBHostDevice A, B, C;
void init() {
	now = 0; g = State {}; g.cfgLock = &L1; g.workLock = &L2; g.schedLock = &S1; g.wakeCall = &wakeC; g.testCall = &testC; g.sleepCall = &sleepC; g.holdCall = &holdC; g.enabled = true;
	L1 = IOLock {}; L2 = IOLock {}; sleepC = Call {}; holdC = Call {}; acks = 0; ackRef = nullptr; ackAt = 0; for (auto &d : scanDevs) d = Dev {};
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
	init(); doWake(); uint32_t oldGen = paramGen(wakeC); Call old = wakeC; doSleep(nullptr); bool cancelled = !wakeC.pending;
	runCall(old, wakeThread); check("USB sleep cancels pending checks; a late old callback is skipped", cancelled && g.staleSkipped == 1 && g.checks == 0 && oldGen == 1);
	init(); doWake(); Call first = wakeC; doWake(); Call second = wakeC; runCall(first, wakeThread);
	check("USB older wake callback does not touch the newer schedule", g.staleSkipped == 1 && !g.checks && wakeC.pending && wakeC.param == second.param);
	init(); doWake(); A.stalls = 2; A.sleepAtStatusCall = 2; runCall(wakeC, wakeThread);
	check("USB no reset once sleep has begun", !A.resets && g.skipped == 1);
	init(); clientNull = true; doWake(); runCall(wakeC, wakeThread);
	check("USB service not ready: wake check retried", wakeC.pending && (reinterpret_cast<uintptr_t>(wakeC.param) & 0xf) == 1);
	// --- 0.1.2：入睡前重置 ---
	auto ackedOk = [] { return acks == 1 && ackRef == &refObj && !g.sleepBusy && !holdC.pending && !g.sleepRef && ackAt <= kSleepHoldMs; };
	init(); check("SLEEP off by default: no hold, no reset, nothing to acknowledge", doSleep(&refObj) == 0 && !sleepC.pending && !acks && g.sleeping);
	init(); g.sleepMode = 1; { uint32_t us = doSleep(&refObj); runCall(sleepC, sleepThread);
	  check("SLEEP mode 1 resets a listed keyboard, verifies it, then releases sleep", us == 8000000 && A.resets == 1 && g.sleepResets == 1 && g.sleepReady == 1 && ackedOk()); }
	init(); g.sleepMode = 1; check("SLEEP notification without a reference is never held", doSleep(nullptr) == 0 && !sleepC.pending);
	init(); g.sleepMode = 1; A.pid = 0x9999; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP mode 1 leaves other keyboards alone and still releases", !A.resets && !A.opens && ackedOk());
	init(); g.sleepMode = 1; mockCfg.sleepDevs = 0; doWake(); A.stalls = 2; runCall(wakeC, wakeThread); doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP mode 1 learns a model once it has shown the defect", g.knownCount == 1 && B.resets == 1 && acks == 1);
	init(); g.sleepMode = 2; mockCfg.sleepDevs = 0; C.keyboard = false; C.loc = 5; present.push_back(&C); doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP mode 2 resets every keyboard but nothing else", A.resets == 1 && !C.opens && ackedOk());
	init(); g.sleepMode = 1; A.replacement = nullptr; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP device that does not return: counted, released in time", g.sleepErrors == 1 && !g.sleepReady && ackedOk());
	init(); g.sleepMode = 1; A.resetRc = kIOReturnError; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP reset error: counted, released", g.sleepErrors == 1 && !g.sleepResets && ackedOk());
	init(); g.sleepMode = 1; A.busy = true; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP busy keyboard skipped, released", g.sleepSkipped == 1 && !A.resets && ackedOk());
	init(); g.sleepMode = 1; A.descRc = kIOReturnError; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP unreadable descriptor: left alone, released", g.sleepSkipped == 1 && !A.resets && ackedOk());
	init(); g.sleepMode = 1; L2.taken = true; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP running check does not block sleep", g.sleepSkipped == 1 && !A.opens && ackedOk() && ackAt <= 1100);
	init(); g.sleepMode = 1; clientNull = true; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP plugin service missing: released at once", ackedOk() && ackAt == 0);
	init(); g.sleepMode = 1; A.wakeAtStatusCall = 1; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP interrupted by a wake: no reset, wake check stays scheduled", !A.resets && g.sleepSkipped == 1 && ackedOk() && wakeC.pending && !g.sleeping);
	init(); g.sleepMode = 1; doSleep(&refObj); check("SLEEP second notification while busy is not held", doSleep(&refObj) == 0);
	{ init(); g.sleepMode = 2; std::vector<IOUSBHostDevice> v(12); std::vector<IOUSBHostDevice> r(12); present.clear();
	  for (int i = 0; i < 12; i++) { v[i].loc = r[i].loc = 100 + i; v[i].id = 100 + i; r[i].id = 200 + i; r[i].appearDelay = 0; v[i].appearDelay = 900; v[i].requestMs = r[i].requestMs = 40; v[i].replacement = &r[i]; present.push_back(&v[i]); }
	  doSleep(&refObj); runCall(sleepC, sleepThread); int n = 0; for (auto &d : v) n += d.resets;
	  printf("      12 slow keyboards: %d reset, %u skipped, released after %llu ms\n", n, g.sleepSkipped, (unsigned long long)ackAt);
	  check("SLEEP many slow keyboards: stops in time and releases", n >= 1 && n < 12 && g.sleepSkipped == 12u - n && ackedOk()); present.clear(); }
	init(); g.sleepMode = 1; B.noWakeBit = 2; doSleep(&refObj); runCall(sleepC, sleepThread);
	check("SLEEP waits briefly for the remote-wakeup bit", B.statusCalls == 3 && g.sleepReady == 1 && ackedOk());
	init(); g.sleepMode = 1; doSleep(&refObj); runCall(sleepC, sleepThread); doWake(); B.stalls = 2; B.replacement = &C; runCall(wakeC, wakeThread);
	check("SLEEP freeze despite the reset is counted and still repaired", g.defectsAfterReset == 1 && B.resets == 1 && g.recovered == 1);
	// --- 0.1.3：同一次唤醒两轮都发现缺陷，"入睡前重置过仍卡死"只记 1 次；下一次睡眠重新计 ---
	{ init(); g.sleepMode = 1; doSleep(&refObj); runCall(sleepC, sleepThread); doWake(); IOUSBHostDevice D; D.id = 4; B.stalls = 2; B.replacement = &C; C.replacement = &D;
	  runCall(wakeC, wakeThread); uint32_t afterFirst = g.defectsAfterReset; C.stalls = 2; runCall(wakeC, wakeThread);
	  printf("      two checks of one wake both found the defect: Defect Found %u, Defects After Sleep Reset %u\n", g.defects, g.defectsAfterReset);
	  check("SLEEP one wake counts a freeze after the reset once per device", afterFirst == 1 && g.defects == 2 && g.defectsAfterReset == 1 && C.resets == 1);
	  IOUSBHostDevice E; E.id = 5; D.replacement = &E; acks = 0; doSleep(&refObj); runCall(sleepC, sleepThread); doWake(); E.stalls = 2; IOUSBHostDevice F; F.id = 6; E.replacement = &F; runCall(wakeC, wakeThread);
	  check("SLEEP a freeze after the next pre-sleep reset is counted again", D.resets == 1 && g.defectsAfterReset == 2); present.clear(); }
	{ init(); g.sleepMode = 2; IOUSBHostDevice X, Y, Z; X.loc = Y.loc = Z.loc = 0x14320000; X.pid = Y.pid = Z.pid = 7; X.id = 7; Y.id = 8; Z.id = 9; X.replacement = &Y; Y.replacement = &Z; present.push_back(&X);
	  doSleep(&refObj); runCall(sleepC, sleepThread); doWake(); B.stalls = 2; B.replacement = &C; Y.stalls = 2; runCall(wakeC, wakeThread);
	  check("SLEEP two keyboards frozen after the reset are both counted", g.defectsAfterReset == 2 && !g.sleepMarkCount); present.clear(); }
	init(); g.sleepMode = 1; doSleep(&refObj); runCall(sleepC, sleepThread); doWake(); B.stalls = 2; pass(kTestCheck); uint32_t markKept = g.sleepMarkCount; B.stalls = 2; B.replacement = &C; runCall(wakeC, wakeThread);
	check("SLEEP a manual test does not use up the mark", markKept == 1 && g.defectsAfterReset == 1);
	init(); g.sleepMode = 1; doSleep(&refObj); runCall(sleepC, sleepThread); g.sleepMode = 0; doWake(); doSleep(&refObj); doWake(); B.stalls = 2; B.replacement = &C; runCall(wakeC, wakeThread);
	check("SLEEP freeze after a later sleep without reset is not blamed on it", g.defects == 1 && !g.defectsAfterReset);
	init(); g.sleepMode = 2; A.hang = true; C.loc = 0x14320000; C.pid = 7; { IOUSBHostDevice D; D.loc = C.loc; D.pid = 7; D.id = 9; C.replacement = &D; present.push_back(&C);
	  doSleep(&refObj); runCall(sleepC, sleepThread);
	  check("SLEEP a reset that hangs: sleep released at 8 s, acknowledged once, no further reset", ackedOk() && ackAt == 8000 && g.sleepTimeouts == 1 && A.resets == 1 && !C.resets); present.clear(); }
	init(); g.sleepMode = 1; doSleep(&refObj); Call lateHold = holdC; runCall(sleepC, sleepThread); doWake(); doSleep(&refObj); runCall(lateHold, holdThread);
	check("SLEEP an old release timer does not touch a newer sleep", acks == 1 && g.sleepRef == &refObj && !g.sleepTimeouts);
	init(); doWake(); doSleepCancelled(); bool kept = wakeC.pending && g.wakeGen == 1; doSleep(nullptr); doSleepCancelled(); A.stalls = 2; pass(kTestFix);
	check("SLEEP cancelled sleep clears the sleeping state, pending wake checks untouched", kept && !g.sleeping && A.resets == 1);
	init(); g.sleepMode = 1; doSleep(&refObj); doSleepCancelled(); runCall(sleepC, sleepThread);
	check("SLEEP cancelled before the reset starts: no reset, still released", !A.resets && ackedOk());
	init(); { int v = kTestSleep; sysctl_req r {&v, v}; int e = testHandler(nullptr, nullptr, 0, &r); runCall(testC, testThread);
	  check("SLEEP drill (test 4) resets without touching sleep state", !e && A.resets == 1 && !acks && !g.sleeping && !g.sleepMarkCount && !g.wakeGen); }
	init(); { int v = 1; sysctl_req r {&v, 2}, bad {&v, 3}; int e1 = sleepModeHandler(nullptr, nullptr, 0, &r), e2 = sleepModeHandler(nullptr, nullptr, 0, &bad);
	  check("SLEEP mode switch accepts 0-2 only", !e1 && e2 == EINVAL && g.sleepMode == 2); }
	// --- 0.1.3：boot-arg regkbsleep 的取值 ---
	{ bool okVals = true, badVals = true;
	  for (int v : {0, 1, 2}) { init(); logCount = 0; applySleepBootArg(v); okVals = okVals && g.sleepMode == uint32_t(v) && logCount == 0; }
	  for (int v : {3, 10, -1, 0x41424344}) { init(); logCount = 0; applySleepBootArg(v); badVals = badVals && g.sleepMode == 0 && logCount == 1 && strstr(lastLog, "ignored"); }
	  check("Boot-arg regkbsleep 0-2 is applied silently", okVals); check("Boot-arg regkbsleep outside 0-2 stays off and is logged", badVals); }
	init(); mockCfg.sleepDevs = 20; { Config c; getConfig(c); check("Config limit of 8 pre-sleep models", c.sleepDevCount == 8); }
	printf("kbd: %d cases, %d passed, %d failed\n", total, total - failed, failed);
	return failed ? 1 : 0;
}
'''

HPD = COMMON + r'''
void clock_interval_to_deadline(uint32_t ms, uint32_t, uint64_t *dl) { *dl = now + ms; }
bool thread_call_enter_delayed(Call *c, uint64_t dl) { c->pending = true; c->deadline = dl; return true; }
bool thread_call_enter1(Call *c, thread_call_param_t p) { c->pending = true; c->param = p; c->deadline = now; return true; }
bool thread_call_cancel(Call *c) { bool w = c->pending; c->pending = false; return w; }
using UInt32 = uint32_t; using vm_size_t = size_t;
constexpr UInt32 kIOMessageSystemWillSleep = 0xe0000280, kIOMessageSystemWillNotSleep = 0xe0000290, kIOMessageSystemHasPoweredOn = 0xe0000300;
struct IOPowerStateChangeNotification { void *powerRef; unsigned long returnValue, stateNumber, stateFlags; };
namespace kbd { int wakes = 0, sleeps = 0, cancels = 0; void *ref = nullptr; uint32_t hold = 0;
	void onWake() { ++wakes; } uint32_t onSleep(void *r) { ++sleeps; ref = r; return hold; } void onSleepCancelled() { ++cancels; } }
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
bool onlineAtGate = false, rearmAtGate = false, sleepAtGate = false, sleepAfterGate = false;
void sendPM(UInt32 msg);
void armWatchdog(uint32_t, const char *, bool);
struct IOWorkLoop {
	using Action = IOReturn (*)(OSObject *, void *, void *, void *, void *);
	IOReturn runAction(Action a, OSObject *t, void *a0 = nullptr, void *a1 = nullptr, void *a2 = nullptr, void *a3 = nullptr) {
		if (onlineAtGate) { fbBytes(1)[kOffOnline] = 1; onlineAtGate = false; }
		if (rearmAtGate) { rearmAtGate = false; armWatchdog(10, "next", true); }
		if (sleepAtGate) { sleepAtGate = false; sendPM(kIOMessageSystemWillSleep); }
		IOReturn rc = a(t, a0, a1, a2, a3);
		if (sleepAfterGate) { sleepAfterGate = false; sendPM(kIOMessageSystemWillSleep); }
		return rc;
	}
} loop;
IOWorkLoop *getWL(void *) { return &loop; }
uint8_t hwSink = 1; int sinkRc = 0;
int sinkReads = 0;
int getSink(void *, void *, void *, uint8_t *cnt) { ++sinkReads; *cnt = hwSink; return sinkRc; }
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
	Call *wdCall = nullptr; IOSimpleLock *wdLock = nullptr; uint32_t wdGen = 0, wdChecksLeft = 0, wdProbes[kMaxPorts] = {}; const char *wdWhy = ""; bool wdAsleep = false; uint32_t wdCancelled = 0, wakes = 0;
	Call *testCall = nullptr;
} g;
''' + region(src / 'kern_regression.cpp', 'hpd-watch') + region(src / 'kern_regression.cpp', 'hpd-restore') + \
      region(src / 'kern_regression.cpp', 'hpd-hooks') + region(src / 'kern_regression.cpp', 'hpd-selftest') + \
      region(src / 'kern_regression.cpp', 'hpd-pm') + r'''
Call wd, tc; IOSimpleLock wlk;
uint8_t &online(uint32_t p = 1) { return fbBytes(p)[kOffOnline]; }
uint8_t &cache(uint32_t p = 1) { return fbBytes(p)[kOffSinkCache]; }
uint32_t &pathCount(uint32_t p = 1) { return *reinterpret_cast<uint32_t *>(fbBytes(p) + kOffPathCount); }
void init() {
	now = 0; g = State {}; g.wdCall = &wd; g.wdLock = &wlk; g.testCall = &tc; wd = Call {}; tc = Call {};
	controller = Controller {}; ctrlPtr = &controller; memset(fbs, 0, sizeof fbs); for (auto &f : fbs) f.refs = 1;
	hasPath = true; pathIdx = 0; pathCount() = 1; recoverReads = sinkReads = 0; onlineAtGate = rearmAtGate = sleepAtGate = sleepAfterGate = false; kbd::wakes = kbd::sleeps = kbd::cancels = 0; kbd::ref = nullptr; kbd::hold = 0; hwSink = 1; sinkRc = 0;
	probeCalls = 0; probeRc = 0; d0rc = d3rc = 0; setPowerCalls = 0; dpirRc = 0; setAttrCalls = 0; dpirBumpsCounter = false; recoverCalls = 0;
	orgSPCalls = orgHPCalls = 0; hpEffect = nullptr;
}
void fromShortPulse(uint32_t p = 1) { g.spThread = current_thread(); g.spPort = p; }
IOPowerStateChangeNotification note;
void sendPM(UInt32 msg) { note = {(void *)0x10003, 0, 0, 0}; pmHandler(nullptr, nullptr, msg, nullptr, &note, sizeof note); }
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
	// --- 0.1.3：即将睡眠时停止复查（经电源通知入口） ---
	init(); sendPM(kIOMessageSystemHasPoweredOn); bool armed = wd.pending && g.wdChecksLeft == 10; sendPM(kIOMessageSystemWillSleep); bool stopped = !wd.pending && !g.wdChecksLeft; runWd();
	check("HPD sleep cancels a running check cycle; a late callback reads and probes nothing", armed && stopped && !sinkReads && !probeCalls && cache() == 0 && !wd.pending && g.wdCancelled == 1);
	init(); sendPM(kIOMessageSystemHasPoweredOn); sleepAtGate = true; runWd();
	check("HPD sleep arriving before the gated check: no read, no probe, cycle not rescheduled", !sinkReads && !probeCalls && cache() == 0 && !wd.pending && fbs[1].refs == 1);
	init(); sendPM(kIOMessageSystemHasPoweredOn); sleepAfterGate = true; runWd();
	check("HPD sleep arriving between check and probe: no probe, cache restored", sinkReads == 1 && !probeCalls && cache() == 0 && g.cacheReverts == 1 && !wd.pending && fbs[1].refs == 1);
	init(); sendPM(kIOMessageSystemWillSleep); fromShortPulse(); wrapHotplug(ctrlPtr, 1);
	check("HPD fix A while going to sleep still works but schedules no check", g.fixA == 1 && orgHPCalls == 1 && !wd.pending && !g.wdChecksLeft);
	controller.portState[1] = 1;   // 苹果的插入处理会把状态从 2 改回 1
	sendPM(kIOMessageSystemHasPoweredOn); runWd();
	check("HPD wake after sleep starts a full new cycle", g.wakes == 1 && kbd::wakes == 1 && g.wdChecksLeft == 9 && probeCalls == 1 && wd.pending);
	init(); sendPM(kIOMessageSystemHasPoweredOn); runWd(); runWd(); sendPM(kIOMessageSystemWillSleep); sendPM(kIOMessageSystemWillSleep); sendPM(kIOMessageSystemHasPoweredOn);
	check("HPD repeated sleep messages are harmless; probe budget is fresh after the wake", g.wdCancelled == 1 && g.wdChecksLeft == 10 && !g.wdProbes[1] && wd.pending);
	init(); sendPM(kIOMessageSystemHasPoweredOn); sendPM(kIOMessageSystemWillSleep); sendPM(kIOMessageSystemWillNotSleep);
	check("HPD cancelled sleep resumes the checks", kbd::cancels == 1 && wd.pending && g.wdChecksLeft == 10);
	init(); sendPM(kIOMessageSystemHasPoweredOn); runWd(); uint32_t genKept = g.wdGen; sendPM(kIOMessageSystemWillNotSleep);
	check("HPD vetoed idle sleep (no WillSleep before) does not disturb a running cycle", g.wdGen == genKept && g.wdChecksLeft == 9 && g.wdProbes[1] == 1);
	init(); g.watch = false; sendPM(kIOMessageSystemWillSleep); sendPM(kIOMessageSystemHasPoweredOn); bool idle = !wd.pending; g.watch = true; armWatchdog(10, "fix A", false);
	check("HPD module not ready during a sleep: nothing scheduled then, normal afterwards", idle && wd.pending);
	init(); g.wdCall = nullptr; g.wdLock = nullptr; sendPM(kIOMessageSystemWillSleep); sendPM(kIOMessageSystemWillNotSleep); sendPM(kIOMessageSystemHasPoweredOn);
	check("HPD module off: keyboard module still gets every message", kbd::sleeps == 1 && kbd::cancels == 1 && kbd::wakes == 1);
	init(); kbd::hold = 8000000; sendPM(kIOMessageSystemWillSleep); bool held = note.returnValue == 8000000 && kbd::ref == (void *)0x10003; kbd::hold = 0; sendPM(kIOMessageSystemWillSleep);
	check("HPD hold request is passed to the kernel only when the keyboard module asks", held && note.returnValue == 0);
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
