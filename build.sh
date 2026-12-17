#!/usr/bin/env bash
# Build FM1EXXL for the Force / MPC OS Gen1 (armv7-a hard-float, glibc <= 2.31) and Gen2 (aarch64). ARM only, no desktop build.
#   ./build.sh            the plugin (skin + fm1exxl.so) into build/package/
#   ARCH=aarch64 ./build.sh   the Gen2 (64-bit) plugin into build/package-aarch64/
#   ./build.sh engines    also the engine files from the vendored .rfm1 modules (RFM1_DIR, default engines_src/rfm1)
# Needs: python3 + Pillow + Playwright/Chrome (skin art), Zig (pip install ziglang), w2c2 for engines (W2C2=...).
set -euo pipefail
cd "$(dirname "$0")"
MPC_VST="${MPC_VST:-$PWD/third_party/mpc-vst-plugins}"
ZIG="${ZIG:-python3 -m ziglang}"
NAME="L'Cronx - VST - FM1EXXL"
python3 tools/gen.py
python3 tools/factory.py >/dev/null
python3 tools/editor.py >/dev/null
if [ "${1:-}" = "engines" ]; then python3 tools/make_engines.py "${RFM1_DIR:-engines_src/rfm1}" dist/engines; fi
rm -rf build/skin
SHADOW_TITLE_FONT="$PWD/art/fonts/TitilliumWeb-SemiBold.ttf" SHADOW_ART="$MPC_VST/tools/html_art.py" python3 "$MPC_VST/tools/gen_vst.py" vst.json
ARCH="${ARCH:-armv7}"   # armv7 (Force, Gen1 MPCs) or aarch64 (Gen2: MPC Live III, XL, One G2, Key 37 G2; glibc <= 2.36 here, the device has 2.39)
if [ "$ARCH" = aarch64 ]; then
  TGT="-target aarch64-linux-gnu.2.36 -ffp-contract=off"; BD=build/arm64
else
  TGT="-target arm-linux-gnueabihf.2.31 -mcpu=generic+v7a+vfp3d16-d32-neon+thumb2 -ffp-contract=off"; BD=build/arm
fi
mkdir -p "$BD"
COMMON="-O2 -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections -DNDEBUG -Wall -Wshadow -Wno-unused-function"
$ZIG c++ $TGT $COMMON -std=gnu++17 -fno-exceptions -fno-rtti -Isrc -Ibuild -I"$MPC_VST/wrapper" -c src/fm1exxl.cc -o $BD/fm1exxl.o
$ZIG cc $TGT $COMMON -std=gnu11 -Isrc -c src/screens_ovl.c -o $BD/screens_ovl.o
$ZIG cc $TGT $COMMON -std=gnu11 -Isrc -c src/frame_hook.c -o $BD/frame_hook.o
$ZIG cc $TGT $COMMON -std=gnu11 -Isrc -c src/rfm1_wasm.c -o $BD/rfm1_wasm.o
$ZIG cc $TGT $COMMON -std=gnu11 -w -c src/wasm3_unity.c -o $BD/wasm3.o   # .rfm1 files run directly (wasm3, MIT)
$ZIG cc $TGT $COMMON -std=gnu11 -w -Ibuild -c "$MPC_VST/wrapper/vst2_wrap.c" -o $BD/vst2_wrap.o
printf '{\n  global: VSTPluginMain;\n  local: *;\n};\n' > $BD/exports.map
$ZIG c++ $TGT -shared -fPIC -Wl,--no-undefined -Wl,--version-script=$BD/exports.map -Wl,--gc-sections -Wl,-s \
  $BD/fm1exxl.o $BD/screens_ovl.o $BD/frame_hook.o $BD/rfm1_wasm.o $BD/wasm3.o $BD/vst2_wrap.o -lm -ldl -lpthread -o $BD/fm1exxl.so
# the thread bodies must be in the binary (a compiler dropping code after undefined behaviour is what broke XYZ 0.0.1)
for s in "FM1EXXL screens starting" "FM1EXXL's page found" "fm1x_engine" "PLACES" "frame mode" "rfm1_labels_epoch"; do
  grep -q "$s" $BD/fm1exxl.so || { echo "missing in fm1exxl.so: $s"; exit 1; }
done
PKGROOT=build/package; [ "$ARCH" = aarch64 ] && PKGROOT=build/package-aarch64
PKG="$PKGROOT/$NAME"
rm -rf "$PKGROOT" && mkdir -p "$PKG/fm1exxl/user"
cp -r "build/skin/$NAME/." "$PKG/"
cp $BD/fm1exxl.so "$PKG/"
cp layout/screens.txt "$PKG/fm1exxl/screens.txt"
[ "${1:-}" = "engines" ] && python3 tools/credits.py "${EFM_DIR:-../src_efm/repo}" >/dev/null || true
echo "-> $PKG"
