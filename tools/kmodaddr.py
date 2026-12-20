# 核对：KC 中帧缓冲驱动的 kmod_info.address 是否等于其 fileset 条目的 Mach-O 头地址，并读 LC_UUID；同时给出相关函数到下一符号的距离
import os, sys, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from kcextract import entries, entry_symbols, hdr_lcs, segs_of
kc = '/System/Library/KernelCollections/SystemKernelExtensions.kc'
d = open(kc, 'rb').read()
E = entries(d)
name = 'com.apple.driver.AppleIntelCFLGraphicsFramebuffer'
vm, fo = E[name]
print('fileset entry vmaddr', hex(vm), 'fileoff', hex(fo))
magic, cpu, sub, ft, ncmds, sz, flags, res = struct.unpack_from('<IiiIIIII', d, fo)
print('header magic', hex(magic), 'filetype', ft, 'ncmds', ncmds)
p = fo + 32; uuid = None
for i in range(ncmds):
    cmd, cs = struct.unpack_from('<II', d, p)
    if cmd == 0x1b: uuid = d[p+8:p+24]
    p += cs
print('LC_UUID', uuid.hex().upper() if uuid else None)
syms = entry_symbols(d, fo)
ks = [s for s in syms if s[0] == '_kmod_info']
print('_kmod_info', [hex(s[4]) for s in ks])
H, L = hdr_lcs(d, 0); S = segs_of(d, L)
def vm2fo(a):
    for s in S:
        if s['vm'] <= a < s['vm'] + s['fs']: return a - s['vm'] + s['fo']
if ks:
    ko = vm2fo(ks[0][4])
    raw = struct.unpack_from('<Q', d, ko + 156)[0]
    print('kmod_info.address raw', hex(raw), ' low30+base:', hex(min(s['vm'] for s in S if s['name'] != '__LINKEDIT') + (raw & ((1 << 30) - 1))))
    print('kmod name', d[ko+16:ko+80].split(b'\0')[0])
# 函数长度（到下一符号）
text = sorted(v for n, t, s, de, v in syms if v and (t & 0x0e) == 0x0e)
want = {'__ZN31AppleIntelFramebufferController23invokeShortPulseHandlerEj': 'shortPulse', '__ZN31AppleIntelFramebufferController20invokeHotplugHandlerEj': 'hotplug',
        '__ZN31AppleIntelFramebufferController9InjectHPDEP21AppleIntelFramebuffer': 'InjectHPD', '__ZN21AppleIntelFramebuffer25setAttributeForConnectionEijm': 'setAttr',
        '__ZN31AppleIntelFramebufferController13RecoverDPLinkEP21AppleIntelFramebuffer': 'RecoverDPLink'}
import bisect
for n, t, s, de, v in syms:
    if n in want:
        i = bisect.bisect_right(text, v)
        print(f'{want[n]:14s} {hex(v)} -> next symbol +{hex(text[i] - v) if i < len(text) else "?"}')
