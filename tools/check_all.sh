#!/bin/bash
# Pre-flight checks (strict: any mismatch makes the script exit non-zero) / 上机前全面检查（严格模式）
#   bash tools/check_all.sh                               build + generic checks / 编译 + 通用检查
#   bash tools/check_all.sh --efi <EFI dir>               also check Regression.kext and config.plist in that EFI
#   bash tools/check_all.sh --efi <EFI dir> --sync-efi    copy the build into that EFI first, then check
# Environment / 环境变量:
#   DEPS_DIR    dependency folder (default ./deps)
#   LILU_KEXT   Lilu.kext used for the symbol check (defaults to the one in --efi; skipped if neither)
#   OCVALIDATE  ocvalidate executable (optional, only with --efi)
set -euo pipefail
cd "$(dirname "$0")/.."

VERSION=$(sed -n 's/^VERSION=//p' build.sh)
BUNDLE_ID=$(sed -n 's/^BUNDLE_ID=//p' build.sh)
LILU_MIN=1.7.2
MIN_KERNEL=${MIN_KERNEL:-24.0.0}
MAX_KERNEL=${MAX_KERNEL:-25.99.99}
K=build/Regression.kext; BIN=$K/Contents/MacOS/Regression
SDK=${DEPS_DIR:-deps}/MacKernelSDK
KCTOOLS=$(pwd)/tools; export KCTOOLS

EFI=""; SYNC=0
while [ $# -gt 0 ]; do
  case "$1" in
    --efi) EFI=${2:?--efi needs a directory}; shift 2 ;;
    --sync-efi) SYNC=1; shift ;;
    -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
    *) echo "unknown option: $1"; exit 2 ;;
  esac
done
[ "$SYNC" = 1 ] && [ -z "$EFI" ] && { echo "--sync-efi needs --efi <dir>"; exit 2; }
LILU=${LILU_KEXT:-}
[ -z "$LILU" ] && [ -n "$EFI" ] && LILU=$EFI/OC/Kexts/Lilu.kext
mkdir -p build

FAILS=0; SKIPS=0
ok()   { echo "   ok    $*"; }
bad()  { echo "   FAIL  $*"; FAILS=$((FAILS + 1)); }
skip() { echo "   skip  $*"; SKIPS=$((SKIPS + 1)); }
step() { echo "== $*"; }
expect_exit() {   # expect_exit <期望码> <说明> <命令...>
  local want=$1 what=$2; shift 2
  local rc=0; "$@" > build/last.txt 2>&1 || rc=$?
  if [ "$rc" = "$want" ]; then ok "$what (exit $rc)"; else bad "$what: exit $rc, expected $want"; sed 's/^/         /' build/last.txt | tail -15; fi
}
plist() { /usr/libexec/PlistBuddy -c "Print :$2" "$1" 2>/dev/null || echo "<missing>"; }

step "1. build"
if ./build.sh > build/build.log 2>&1; then ok "build.sh"; else bad "build.sh failed"; tail -20 build/build.log; exit 1; fi
W=$(grep -c 'Regression/kern_.*warning' build/build.log || true); ER=$(grep -c 'error:' build/build.log || true)
if [ "$W" = 0 ] && [ "$ER" = 0 ]; then ok "no warnings/errors in our sources"; else bad "warnings=$W errors=$ER"; fi

if [ "$SYNC" = 1 ]; then
  step "1b. sync kext into $EFI"
  EK=$EFI/OC/Kexts/Regression.kext
  rm -rf "$EK.new" && cp -R "$K" "$EK.new" && rm -rf "$EK" && mv "$EK.new" "$EK" && ok "copied $K -> $EK"
fi

step "2. symbols (kernel / IOUSBHostFamily / Lilu)"
if [ -n "$LILU" ] && [ -f "$LILU/Contents/MacOS/Lilu" ]; then
  expect_exit 0 "all undefined symbols resolve" python3 tools/checksyms.py "$BIN" "$LILU/Contents/MacOS/Lilu"
  tail -1 build/last.txt | sed 's/^/         /'
else
  skip "no Lilu.kext given (set LILU_KEXT or use --efi)"
fi
UND=$(nm -u "$BIN")   # 先存进变量：管道里 grep -q 提前退出会让 nm 收到 SIGPIPE，在 pipefail 下误报
for s in _thread_call_allocate_with_priority _clock_interval_to_absolutetime_interval _IOLockTryLock __ZN9IOService9waitQuietEy _acknowledgeSleepWakeNotification; do
  if grep -qx "$s" <<< "$UND"; then ok "uses $s"; else bad "$s not referenced"; fi
done
expect_exit 2 "negative: missing kext path is rejected" python3 tools/checksyms.py /nonexistent "$BIN"

step "3. vtable slots (against this Mac's BootKC)"
if xcrun -sdk macosx clang++ -x c++ -std=c++17 -arch x86_64 -mmacosx-version-min=10.15 -mkernel -fapple-kext -nostdinc \
  -fno-builtin -fno-exceptions -fno-rtti -O2 -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
  -isystem "$SDK/Headers" -S tools/vt.cpp -o build/vt.s; then ok "vt.cpp compiled"; else bad "vt.cpp did not compile"; fi
expect_exit 0 "slots match BootKC IOUSBHostDevice vtable" python3 tools/vtcheck.py build/vt.s
sed 's/^/         /' build/last.txt
expect_exit 1 "negative: swapped expectation is detected" python3 tools/vtcheck.py build/vt.s --wrong

step "4. class name conflicts"
if python3 - <<'PY'
import os, sys
sys.path.insert(0, os.environ['KCTOOLS'])
from kcextract import entries, entry_symbols
hits = []
for kc in ['/System/Library/KernelCollections/BootKernelExtensions.kc', '/System/Library/KernelCollections/SystemKernelExtensions.kc']:
    d = open(kc, 'rb').read()
    for en, (vm, fo) in entries(d).items():
        hits += [(en, n) for n, t, s, de, v in entry_symbols(d, fo) if '10Regression' in n]
print('         hits:', hits)
sys.exit(1 if hits else 0)
PY
then ok "no 10Regression symbols in BootKC/SystemKC"; else bad "class name conflict"; fi

step "5. kmod_info and entry points"
NMM=$(nm -m "$BIN")
for s in "(__DATA,__data) external _kmod_info" "_Regression_kern_start" "_Regression_kern_stop"; do
  if grep -qF "$s" <<< "$NMM"; then ok "has $s"; else bad "missing $s"; fi
done
KM=$(python3 - "$BIN" <<'PY'
import subprocess, sys
b = sys.argv[1]
addr = int([l for l in subprocess.run(['nm', b], capture_output=True, text=True).stdout.split('\n') if l.endswith(' _kmod_info')][0].split()[0], 16)
d = open(b, 'rb').read()
for sg in subprocess.run(['otool', '-l', b], capture_output=True, text=True).stdout.split('Load command'):
    if 'LC_SEGMENT_64' not in sg: continue
    f = dict(l.split(None, 1) for l in sg.strip().split('\n')[1:] if len(l.split(None, 1)) == 2)
    vm, vs, fo = int(f['vmaddr'], 16), int(f['vmsize'], 16), int(f['fileoff'])
    if vm <= addr < vm + vs:
        o = addr - vm + fo
        print(d[o+16:o+80].split(b'\0')[0].decode(), d[o+80:o+144].split(b'\0')[0].decode())
PY
)
if [ "$KM" = "$BUNDLE_ID $VERSION" ]; then ok "kmod = $KM"; else bad "kmod = '$KM', expected '$BUNDLE_ID $VERSION'"; fi

step "6. Info.plist"
P=$K/Contents/Info.plist
chk() { local v; v=$(plist "$P" "$1"); if [ "$v" = "$2" ]; then ok "$1 = $v"; else bad "$1 = $v, expected $2"; fi; }
chk CFBundleExecutable Regression
chk CFBundleIdentifier "$BUNDLE_ID"
chk CFBundleVersion "$VERSION"
chk CFBundleShortVersionString "$VERSION"
chk OSBundleRequired Root
chk OSBundleLibraries:as.vit9696.Lilu "$LILU_MIN"
chk OSBundleLibraries:com.apple.iokit.IOUSBHostFamily 1.2
chk "IOKitPersonalities:$BUNDLE_ID:HPDPortMask" 2
for k in KeyboardWakeDelayMs KeyboardRecheckDelayMs KeyboardExtraDevices KeyboardSleepResetDevices; do
  if [ "$(plist "$P" "IOKitPersonalities:$BUNDLE_ID:$k")" != "<missing>" ]; then ok "personality has $k"; else bad "personality lacks $k"; fi
done
if plutil -lint "$P" > /dev/null; then ok "plutil -lint"; else bad "Info.plist does not lint"; fi

step "7. framebuffer offsets, scan lengths, UUID whitelist (against this Mac's SystemKC)"
expect_exit 0 "spancheck" python3 tools/spancheck.py
sed 's/^/         /' build/last.txt

step "8. offline replay"
expect_exit 0 "replay (kbd + hpd)" python3 tools/replay.py .
grep -E 'cases|FAIL' build/last.txt | sed 's/^/         /'

if [ -z "$EFI" ]; then
  step "9. EFI"; skip "no --efi given"
else
  step "9. EFI contents ($EFI)"
  EK=$EFI/OC/Kexts/Regression.kext
  if cmp -s "$BIN" "$EK/Contents/MacOS/Regression"; then ok "EFI binary identical to build"; else bad "EFI binary differs from build (use --sync-efi)"; fi
  if cmp -s "$K/Contents/Info.plist" "$EK/Contents/Info.plist"; then ok "EFI Info.plist identical to build"; else bad "EFI Info.plist differs from build"; fi
  EXTRA=$( (cd "$EK" && find . -type f ! -name Regression ! -name Info.plist) || true)
  if [ -z "$EXTRA" ]; then ok "no stray files in EFI kext"; else bad "stray files: $EXTRA"; fi
  cp "$BIN" build/neg.bin && printf '\x00' >> build/neg.bin
  if cmp -s build/neg.bin "$EK/Contents/MacOS/Regression"; then bad "negative: cmp did not detect a changed binary"; else ok "negative: cmp detects a changed binary"; fi
  LV=$(plist "$EFI/OC/Kexts/Lilu.kext/Contents/Info.plist" CFBundleVersion)
  if python3 -c "import sys; a=[int(x) for x in sys.argv[1].split('.')]; b=[int(x) for x in sys.argv[2].split('.')]; sys.exit(0 if a>=b else 1)" "$LV" "$LILU_MIN" 2>/dev/null; then
    ok "Lilu in EFI $LV >= $LILU_MIN"; else bad "Lilu in EFI is $LV, need >= $LILU_MIN"; fi

  step "10. config.plist"
  C=$EFI/OC/config.plist
  if plutil -lint "$C" > /dev/null; then ok "plutil -lint"; else bad "config.plist does not lint"; fi
  if python3 - "$C" "$VERSION" "$MIN_KERNEL" "$MAX_KERNEL" <<'PY'
import plistlib, sys
c = plistlib.load(open(sys.argv[1], 'rb')); ver, mn, mx = sys.argv[2:5]
add = c['Kernel']['Add']; idx = {k['BundlePath']: i for i, k in enumerate(add)}
errs = []
if 'Regression.kext' not in idx: errs.append('no Regression.kext entry')
else:
    r = add[idx['Regression.kext']]
    want = {'Enabled': True, 'ExecutablePath': 'Contents/MacOS/Regression', 'PlistPath': 'Contents/Info.plist', 'MinKernel': mn, 'MaxKernel': mx, 'Arch': 'x86_64'}
    errs += [f'{k}={r.get(k)!r}, expected {v!r}' for k, v in want.items() if r.get(k) != v]
    if idx.get('Lilu.kext', 99) >= idx['Regression.kext']: errs.append('Lilu.kext is not loaded before Regression.kext')
    if sum(1 for k in add if k['BundlePath'] == 'Regression.kext') != 1: errs.append('Regression.kext listed more than once')
    print(f'         index {idx["Regression.kext"]}: {r.get("Comment")} [{r.get("MinKernel")} .. {r.get("MaxKernel")}]')
for e in errs: print('         ' + e)
sys.exit(1 if errs else 0)
PY
  then ok "Kernel->Add entry for Regression"; else bad "Kernel->Add entry for Regression"; fi
  if [ -n "${OCVALIDATE:-}" ]; then
    expect_exit 0 "ocvalidate" "$OCVALIDATE" "$C"; tail -1 build/last.txt | sed 's/^/         /'
  else
    skip "ocvalidate (set OCVALIDATE)"
  fi
fi

echo
if [ "$FAILS" = 0 ]; then echo "ALL CHECKS PASSED ($VERSION, $SKIPS skipped)"; else echo "$FAILS CHECK(S) FAILED ($SKIPS skipped)"; fi
exit $(( FAILS > 0 ))
