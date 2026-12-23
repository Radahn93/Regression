#!/bin/bash
#
# Build Regression.kext (HPD module + keyboard module) with Xcode's clang (no Xcode project needed).
#
#   ./build.sh            release build into ./build/Regression.kext
#   ./build.sh debug      adds -DDEBUG (Lilu DBGLOG enabled)
#   DEPS_DIR=... BUILD_DIR=... ./build.sh   use other dependency / output folders
#
# Needs (fetched once into ./deps from github.com/acidanthera):
#   MacKernelSDK  - kernel headers + libkmod for x86_64
#   Lilu          - plugin headers + plugin_start.cpp (tag below should match the Lilu.kext in your EFI)
#
# 用 Xcode 的 clang 编译 Regression.kext；首次运行会把 MacKernelSDK 和 Lilu 1.7.2 克隆到 ./deps。
#
set -euo pipefail
cd "$(dirname "$0")"
export ZERO_AR_DATE=1     # no object-file timestamps in the link -> identical output for identical sources

PRODUCT=Regression
BUNDLE_ID=org.lands.Regression
VERSION=0.1.4
LILU_TAG=${LILU_TAG:-1.7.2}
CONFIG=${1:-release}

ROOT=$(pwd)
DEPS=${DEPS_DIR:-$ROOT/deps}          # override to reuse an existing Lilu / MacKernelSDK checkout
OUT=${BUILD_DIR:-$ROOT/build}
OBJ=$OUT/obj
SRC=$ROOT/$PRODUCT
rm -rf "$OBJ"            # link only the objects built in this run
mkdir -p "$DEPS" "$OBJ"

if [ ! -d "$DEPS/MacKernelSDK/Headers" ]; then
  git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git "$DEPS/MacKernelSDK"
fi
if [ ! -d "$DEPS/Lilu" ]; then
  git clone --depth 1 --branch "$LILU_TAG" https://github.com/acidanthera/Lilu.git "$DEPS/Lilu"
fi

SDK=$DEPS/MacKernelSDK
LILU_API=$(find "$DEPS/Lilu" -name kern_api.hpp -path '*/Headers/*' | head -1)
[ -n "$LILU_API" ] || { echo "Lilu headers not found in $DEPS/Lilu"; exit 1; }
LILU_INC=$(dirname "$(dirname "$LILU_API")")          # .../Lilu  (contains Headers/ and Library/)
PLUGIN_START=$(find "$LILU_INC" -name plugin_start.cpp | head -1)
[ -n "$PLUGIN_START" ] || { echo "plugin_start.cpp not found"; exit 1; }

START_SYM=${PRODUCT}_kern_start
STOP_SYM=${PRODUCT}_kern_stop

CXX="xcrun -sdk macosx clang++"
CC="xcrun -sdk macosx clang"
COMMON=(
  -arch x86_64 -mmacosx-version-min=10.15
  -mkernel -fapple-kext -nostdinc -fno-builtin -fno-common -fno-stack-protector
  -fno-exceptions -fno-rtti -fno-sanitize=vptr
  -O2 -g -Wall -Wno-unused-parameter -Wno-missing-braces -Wno-c++11-narrowing
  -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT
  -DPRODUCT_NAME=$PRODUCT -DMODULE_VERSION=$VERSION -DLILU_KEXTPATCH_SUPPORT=1
  -isystem "$SDK/Headers"
  -I "$LILU_INC" -I "$SRC"
)
[ "$CONFIG" = debug ] && COMMON+=(-DDEBUG=1)

echo "== compile ($CONFIG)"
for f in "$SRC"/*.cpp "$PLUGIN_START"; do
  $CXX -x c++ -std=c++17 "${COMMON[@]}" -c "$f" -o "$OBJ/$(basename "$f" .cpp).o"
done
cat > "$OBJ/${PRODUCT}_info.c" <<EOC
#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
extern kern_return_t ${START_SYM}(kmod_info_t *, void *);
extern kern_return_t ${STOP_SYM}(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(${BUNDLE_ID}, "${VERSION}", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = ${START_SYM};
__private_extern__ kmod_stop_func_t *_antimain = ${STOP_SYM};
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
EOC
$CC -x c -std=gnu11 "${COMMON[@]}" -c "$OBJ/${PRODUCT}_info.c" -o "$OBJ/${PRODUCT}_info.o"

echo "== link"
CC_KEXT=$($CC -print-resource-dir)/lib/darwin/libclang_rt.cc_kext.a
# -Xlinker -S: keep debug symbols (which carry absolute source/object paths) out of the product;
# code and data are unaffected and the output no longer depends on the build path
LINK=($CXX -arch x86_64 -mmacosx-version-min=10.15 -nostdlib -Xlinker -kext -Xlinker -S -L "$SDK/Library/x86_64" -lkmodc++ -lkmod)
if [ -f "$CC_KEXT" ]; then   # explicit branch: bash 3.2 errors on expanding an empty array under set -u
  "${LINK[@]}" "$CC_KEXT" "$OBJ"/*.o -o "$OBJ/$PRODUCT"
else
  "${LINK[@]}" "$OBJ"/*.o -o "$OBJ/$PRODUCT"
fi

echo "== package"
KEXT=$OUT/$PRODUCT.kext
rm -rf "$KEXT"
mkdir -p "$KEXT/Contents/MacOS"
cp "$OBJ/$PRODUCT" "$KEXT/Contents/MacOS/$PRODUCT"
sed "s/__VERSION__/$VERSION/g" "$SRC/Info.plist" > "$KEXT/Contents/Info.plist"
plutil -lint "$KEXT/Contents/Info.plist"

echo "== checks"
file "$KEXT/Contents/MacOS/$PRODUCT"
SYMS=$(nm -m "$KEXT/Contents/MacOS/$PRODUCT")
for want in "(__DATA,__data) external _kmod_info" "(__TEXT,__text) external _${START_SYM}" "(__TEXT,__text) external _${STOP_SYM}"; do
  printf '%s\n' "$SYMS" | grep -qF "$want" || { echo "  missing entry symbol: $want"; exit 1; }
done
echo "  entry symbols: _kmod_info, _${START_SYM}, _${STOP_SYM} ok"
echo "undefined symbols:"
nm -u "$KEXT/Contents/MacOS/$PRODUCT" | sed 's/^/  /'
/usr/bin/python3 - "$KEXT/Contents/Info.plist" <<'PYEOF' || exit 1
import plistlib, re, sys
raw = open(sys.argv[1], "rb").read()
if b"__VERSION__" in raw: sys.exit("  placeholder left in Info.plist")
d = plistlib.loads(raw)
v = lambda s: tuple(int(x or 0) for x in re.match(r"^(\d+)(?:\.(\d+))?(?:\.(\d+))?", s).groups())
if v(d["OSBundleCompatibleVersion"]) > v(d["CFBundleVersion"]): sys.exit("  OSBundleCompatibleVersion > CFBundleVersion")
print("  Info.plist version rules: ok")
PYEOF
echo "OK -> $KEXT"
