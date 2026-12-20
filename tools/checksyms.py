#!/usr/bin/env python3
"""检查 kext 的未定义符号都能在 内核 / IOUSBHostFamily 的已定义导出 或 Lilu 的导出 中解析。
用法：checksyms.py <kext 可执行文件> <Lilu 可执行文件> [BootKC 路径]
退出码：0 全部可解析；1 有缺失；2 输入或工具错误。"""
import os, subprocess, sys
KCTOOLS = os.environ.get('KCTOOLS', os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, KCTOOLS)
if len(sys.argv) < 3:
    print(__doc__); sys.exit(2)
kext, lilu = sys.argv[1], sys.argv[2]
kc = sys.argv[3] if len(sys.argv) > 3 else '/System/Library/KernelCollections/BootKernelExtensions.kc'
for f in (kext, lilu, kc):
    if not os.path.isfile(f):
        print(f'ERROR: not found: {f}'); sys.exit(2)
try:
    from kcextract import entries, entry_symbols
except Exception as e:
    print(f'ERROR: kcextract unavailable ({e})'); sys.exit(2)

def nm(args):
    r = subprocess.run(['nm'] + args, capture_output=True, text=True)
    if r.returncode != 0:
        print(f'ERROR: nm {" ".join(args)} failed: {r.stderr.strip()}'); sys.exit(2)
    return [l.strip() for l in r.stdout.split('\n') if l.strip()]

und = nm(['-u', kext])
if not und:
    print('ERROR: no undefined symbols reported - wrong file?'); sys.exit(2)
d = open(kc, 'rb').read()
E = entries(d)
exp = set()
for en in ('com.apple.kernel', 'com.apple.iokit.IOUSBHostFamily'):
    if en not in E:
        print(f'ERROR: {en} not in {kc}'); sys.exit(2)
    exp |= {n for n, t, s, de, v in entry_symbols(d, E[en][1]) if (t & 0x01) and (t & 0x0e) in (0x0e, 0x02) and not (t & 0x10)}
lilu_syms = {l.split()[-1] for l in nm(['-gU', lilu])}
if not lilu_syms:
    print('ERROR: no exports read from Lilu'); sys.exit(2)
exp |= lilu_syms
missing = [u for u in und if u not in exp]
print(f'undefined: {len(und)} missing: {len(missing)}')
for m in missing: print('  MISSING', m)
sys.exit(1 if missing else 0)
