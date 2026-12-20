#!/usr/bin/env python3
"""核对编译出的虚函数调用槽位与本机 BootKC 中 IOUSBHostDevice vtable 的对应函数。
用法：vtcheck.py <vt.s> [--wrong]（--wrong：故意交换两个期望值，用于证明本检查会失败）
退出码：0 全部一致；1 不一致或缺项；2 输入错误。"""
import os, re, sys
KCTOOLS = os.environ.get('KCTOOLS', os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, KCTOOLS)
from kcextract import entries, entry_symbols, kc_fixups
if len(sys.argv) < 2 or not os.path.isfile(sys.argv[1]):
    print(__doc__); sys.exit(2)
EXPECT = {
    't_open': '__ZN15IOUSBHostDevice4openEP9IOServicejPv',
    't_close': '__ZN15IOUSBHostDevice5closeEP9IOServicej',
    't_req': '__ZN15IOUSBHostDevice13deviceRequestEP9IOServiceRN11StandardUSB13DeviceRequestEPvRjj',
    't_reset': '__ZN15IOUSBHostDevice5resetEv',
    't_children': '__ZNK15IORegistryEntry16getChildIteratorEPK15IORegistryPlane',
    't_getprop': '__ZNK15IORegistryEntry11getPropertyEPKc',
    't_getname': '__ZNK15IORegistryEntry7getNameEPK15IORegistryPlane',
    't_retain': '__ZNK8OSObject6retainEv',
    't_release': '__ZNK8OSObject7releaseEv',
    't_reqprobe': '__ZN9IOService12requestProbeEj',
    't_reginterest': '__ZN9IOService16registerInterestEPK8OSSymbolPFiPvS3_jPS_S3_mES3_S3_',
}
if '--wrong' in sys.argv:
    EXPECT['t_open'], EXPECT['t_close'] = EXPECT['t_close'], EXPECT['t_open']
asm = open(sys.argv[1]).read()
offs, cur = {}, None
for line in asm.split('\n'):
    m = re.match(r'^_(t_\w+):', line)
    if m: cur = m.group(1)
    m = re.search(r'(?:call|jmp)q?\s+\*(0x[0-9a-f]+|\d+)\(%r', line) or re.search(r'movq\s+(0x[0-9a-f]+|\d+)\(%r[a-z0-9]+\), %r', line)
    if m and cur and cur not in offs and cur != 't_quiet': offs[cur] = int(m.group(1), 0)
d = open('/System/Library/KernelCollections/BootKernelExtensions.kc', 'rb').read()
E = entries(d)
syms, a2n = {}, {}
for en in E:
    if not (en == 'com.apple.kernel' or 'USB' in en): continue
    for n, t, s, de, v in entry_symbols(d, E[en][1]):
        if v and (t & 0x0e) == 0x0e:
            syms.setdefault(n, v); a2n.setdefault(v, n)
vt = syms.get('__ZTV15IOUSBHostDevice')
if not vt:
    print('ERROR: __ZTV15IOUSBHostDevice not found'); sys.exit(2)
fix = {slot: tgt for slot, tgt, lvl, fo in kc_fixups(d) if vt <= slot < vt + 0x1000}
bad = 0
for fn, want in EXPECT.items():
    if fn not in offs:
        print(f'MISSING  {fn}: no virtual call found in assembly'); bad += 1; continue
    got = a2n.get(fix.get(vt + 16 + offs[fn]), '?')
    ok = got == want
    bad += not ok
    print(f'{"ok      " if ok else "MISMATCH"} {fn:14s} +{offs[fn]:#06x} -> {got}{"" if ok else "  (expected " + want + ")"}')
quiet = re.search(r'^_t_quiet:.*?(?=^_t_|\Z)', asm, re.S | re.M)
if not quiet or '__ZN9IOService9waitQuietEy' not in quiet.group(0):
    print('MISMATCH t_quiet: expected a direct call to __ZN9IOService9waitQuietEy'); bad += 1
else:
    print('ok       t_quiet        direct call -> __ZN9IOService9waitQuietEy')
sys.exit(1 if bad else 0)
