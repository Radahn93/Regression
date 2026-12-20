#!/usr/bin/env python3
"""对照本机 SystemKC 中的帧缓冲驱动核对 kern_regression.cpp 里写死的：
  1) UUID 白名单包含本机驱动的 LC_UUID；2) 各扫描长度不超过函数到下一符号的距离；3) 所有偏移在函数范围内命中。
退出码：0 通过；1 不符；2 输入错误。"""
import bisect, os, re, struct, sys
KCTOOLS = os.environ.get('KCTOOLS', os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, KCTOOLS)
from kcextract import entries, entry_symbols, hdr_lcs, segs_of
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))  # 仓库根目录
srcf = os.path.join(root, 'Regression', 'kern_regression.cpp')
src = open(srcf, encoding='utf-8').read()
def const(name):
    m = re.search(r'constexpr\s+\w+\s+' + name + r'\s*=\s*(0x[0-9a-fA-F]+)', src)
    if not m: print(f'ERROR: {name} not found in source'); sys.exit(2)
    return int(m.group(1), 16)
wl = re.search(r'kVerifiedFbUUIDs\[\]\[16\]\s*\{(.*?)\n\};', src, re.S)
uuids = [bytes(int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', row)) for row in re.findall(r'\{([^{}]*)\}', wl.group(1))] if wl else []
d = open('/System/Library/KernelCollections/SystemKernelExtensions.kc', 'rb').read()
E = entries(d); vm, fo = E['com.apple.driver.AppleIntelCFLGraphicsFramebuffer']
ncmds = struct.unpack_from('<I', d, fo + 16)[0]; p = fo + 32; uuid = None
for i in range(ncmds):
    cmd, cs = struct.unpack_from('<II', d, p)
    if cmd == 0x1b: uuid = d[p + 8:p + 24]
    p += cs
bad = 0
print(f'framebuffer LC_UUID {uuid.hex().upper() if uuid else None}; whitelist: {[u.hex().upper() for u in uuids]}')
if not uuid or uuid not in uuids: print('MISMATCH: this machine\'s framebuffer is not in the whitelist'); bad += 1
syms = {n: v for n, t, s, de, v in entry_symbols(d, fo) if v}
text = sorted(v for n, t, s, de, v in entry_symbols(d, fo) if v and (t & 0x0e) == 0x0e)
H, L = hdr_lcs(d, 0); S = segs_of(d, L)
def rd(a, n):
    for s in S:
        if s['vm'] <= a < s['vm'] + s['fs']: o = a - s['vm'] + s['fo']; return d[o:o + n]
fn = {'sp': ('__ZN31AppleIntelFramebufferController23invokeShortPulseHandlerEj', const('kSpanShortPulse')),
      'hp': ('__ZN31AppleIntelFramebufferController20invokeHotplugHandlerEj', const('kSpanHotplug')),
      'inj': ('__ZN31AppleIntelFramebufferController9InjectHPDEP21AppleIntelFramebuffer', const('kSpanInjectHPD')),
      'sa': ('__ZN21AppleIntelFramebuffer25setAttributeForConnectionEijm', const('kSpanSetAttr')),
      'rc': ('__ZN31AppleIntelFramebufferController13RecoverDPLinkEP21AppleIntelFramebuffer', const('kSpanRecover'))}
for k, (name, span) in fn.items():
    a = syms[name]; i = bisect.bisect_right(text, a); dist = text[i] - a
    ok = span <= dist; bad += not ok
    print(f'{"ok      " if ok else "MISMATCH"} span {k:4s} {span:#6x} <= distance to next symbol {dist:#6x}')
checks = [('hp', 'kOffFbArray'), ('hp', 'kOffPortState'), ('hp', 'kOffSinkCache'), ('sp', 'kOffPortState'), ('sp', 'kOffSinkCache'),
          ('inj', 'kOffOnline'), ('sp', 'kOffPathCount'), ('sp', 'kOffPaths'), ('sp', 'kOffPathPort'), ('sa', 'kAttrDPIRQ'),
          ('sa', 'kOffPaths'), ('rc', 'kOffRecoverCnt')]
for f, cname in checks:
    name, span = fn[f]; disp = const(cname)
    ok = struct.pack('<I', disp) in rd(syms[name], span); bad += not ok
    print(f'{"ok      " if ok else "MISSING "} {f:4s} {cname:15s} {disp:#010x}')
sys.exit(1 if bad else 0)
