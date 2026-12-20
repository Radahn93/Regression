# 打印 IOUSBHostDevice vtable 指定偏移处的函数名：python3 vtslot.py 0xbb0 0x740 ...
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from kcextract import entries, entry_symbols, kc_fixups
d = open('/System/Library/KernelCollections/BootKernelExtensions.kc', 'rb').read()
E = entries(d)
syms, a2n = {}, {}
for en in E:
    if not (en == 'com.apple.kernel' or 'USB' in en): continue
    for n, t, s, de, v in entry_symbols(d, E[en][1]):
        if v and (t & 0x0e) == 0x0e:
            syms.setdefault(n, v); a2n.setdefault(v, n)
vt = syms['__ZTV15IOUSBHostDevice']
fix = {slot: tgt for slot, tgt, lvl, fo in kc_fixups(d) if vt <= slot < vt + 0x1000}
for a in sys.argv[1:]:
    o = int(a, 0); t = fix.get(vt + 16 + o)
    print(hex(o), hex(t) if t else None, a2n.get(t, '?'))
