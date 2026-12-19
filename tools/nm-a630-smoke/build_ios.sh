#!/bin/sh
# Build nm-a630-smoke for Xiaomi Mi MIX 3 (perseus, arm64-apple-ios16.7, no PAC)
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
IOS_MIN=${IOS_MIN:-16.7}
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
OUT="$ROOT/tools/nm-a630-smoke/out"
mkdir -p "$OUT"
cargo build --release --manifest-path "$ROOT/Cargo.toml" --target aarch64-apple-ios -p native-metal-v2-ffi
PM4="$ROOT/cpp/pm4-a740"
OBJS=""
for f in ib_writer emitter sysmem_3d gmem_a740 ubwc_a740 descriptors_a740; do
  xcrun --sdk iphoneos clang++ -std=c++20 -O2 -arch arm64 -miphoneos-version-min="$IOS_MIN" \
    -isysroot "$SDK" -I"$ROOT/schema/include" -I"$PM4/include" -I"$PM4/third_party/mesa-registers/generated" -I"$PM4/third_party/mesa-registers" \
    -c "$PM4/src/$f.cpp" -o "$OUT/$f.o"
  OBJS="$OBJS $OUT/$f.o"
done
xcrun --sdk iphoneos clang -std=c11 -O2 -arch arm64 -miphoneos-version-min="$IOS_MIN" \
  -isysroot "$SDK" -I"$ROOT/schema/include" -I"$ROOT/objc/NativeAdrenoMetalV2" \
  -c "$ROOT/tools/nm-a630-smoke/nm_a630_smoke.c" -o "$OUT/nm_a630_smoke.o"
xcrun --sdk iphoneos clang++ -arch arm64 -miphoneos-version-min="$IOS_MIN" -isysroot "$SDK" \
  "$OUT/nm_a630_smoke.o" $OBJS \
  "$ROOT/target/aarch64-apple-ios/release/libnative_metal_v2_ffi.a" \
  -o "$OUT/nm-a630-smoke"
codesign --force --sign - --pagesize 4096 --identifier org.unixnu.nma630smoke --entitlements "$ROOT/tools/nm-a630-smoke/entitlements.plist" "$OUT/nm-a630-smoke"
echo "built $OUT/nm-a630-smoke (arm64-apple-ios$IOS_MIN)"

xcrun --sdk iphoneos clang -std=c11 -O2 -arch arm64 -miphoneos-version-min="$IOS_MIN" -DNM_A630_SMOKE_BUNDLE \
  -isysroot "$SDK" -I"$ROOT/schema/include" -I"$ROOT/objc/NativeAdrenoMetalV2" \
  -c "$ROOT/tools/nm-a630-smoke/nm_a630_smoke.c" -o "$OUT/nm_a630_smoke_bundle.o"
xcrun --sdk iphoneos clang++ -bundle -arch arm64 -miphoneos-version-min="$IOS_MIN" -isysroot "$SDK" \
  "$OUT/nm_a630_smoke_bundle.o" $OBJS \
  "$ROOT/target/aarch64-apple-ios/release/libnative_metal_v2_ffi.a" \
  -o "$OUT/NativeAdrenoMetal-smoke"
codesign --force --sign - --pagesize 4096 --identifier org.blu-sharky.NativeAdrenoMetal "$OUT/NativeAdrenoMetal-smoke"
echo "built $OUT/NativeAdrenoMetal-smoke (MH_BUNDLE)"
