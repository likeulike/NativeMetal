#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-build NativeAdrenoMetal.bundle (NativeAdrenoMetalV2) for arm64-apple-ios16.7 (Adreno 630)."""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

PM4_SOURCES = (
    "src/ib_writer.cpp", "src/emitter.cpp", "src/sysmem_3d.cpp",
    "src/gmem_a740.cpp", "src/ubwc_a740.cpp", "src/descriptors_a740.cpp",
)
AIR_SOURCES = (
    "mtlb_parser.cpp", "bitcode_reader.cpp", "air_metadata.cpp",
    "air_to_nir.cpp", "ir3_pipeline.cpp", "air_to_nir_cabi.cpp", "air_cache.cpp",
)
MESA_LIBS = (
    "src/freedreno/ir3/libfreedreno_ir3.a", "src/freedreno/isa/libir3encode.a",
    "src/freedreno/isa/libir3decode.a", "src/freedreno/common/libfreedreno_common.a",
    "src/compiler/nir/libnir.a", "src/compiler/isaspec/libisaspec.a",
    "src/compiler/libcompiler.a", "src/util/libmesa_util.a",
    "src/c11/impl/libmesa_util_c11.a", "src/util/libmesa_util_simd.a",
    "src/util/blake3/libblake3.a",
)
FORBIDDEN_DYLIBS = ("IOKit.framework", "libvulkan", "libzstd", "/opt/homebrew", "/usr/local", "@rpath")


def run(cmd: list[str], **kwargs) -> subprocess.CompletedProcess:
    print("+", " ".join(str(c) for c in cmd), flush=True)
    return subprocess.run([str(c) for c in cmd], check=True, **kwargs)


def read_out(cmd: list[str]) -> str:
    return subprocess.check_output([str(c) for c in cmd], text=True).strip()


def configure_and_build_mesa(mesa_src: Path, mesa_build: Path, sdk: str, triple: str, meson_bin: str) -> None:
    find = lambda tool: read_out(["xcrun", "--sdk", "iphoneos", "--find", tool])
    flags = ["-target", triple, "-isysroot", sdk, "-fstack-protector-strong"]
    cross_file = mesa_build.parent / "mesa-ios16-arm64.cross"
    cross_file.parent.mkdir(parents=True, exist_ok=True)
    cross_file.write_text(
        f"[binaries]\nc = {find('clang')!r}\ncpp = {find('clang++')!r}\nobjc = {find('clang')!r}\n"
        f"ar = {find('ar')!r}\nstrip = {find('strip')!r}\npkg-config = '/usr/bin/false'\n"
        "[host_machine]\nsystem = 'darwin'\ncpu_family = 'aarch64'\ncpu = 'arm64'\nendian = 'little'\n"
        "[properties]\nneeds_exe_wrapper = true\n[built-in options]\n"
        + "".join(f"{k} = {flags!r}\n" for k in ("c_args", "cpp_args", "objc_args", "c_link_args", "cpp_link_args", "objc_link_args")),
        encoding="utf-8",
    )
    env = {k: v for k, v in os.environ.items() if not k.startswith(("IR3_", "FD_MESA_", "NIR_", "MESA_SHADER_", "TU_"))}
    env.update(CC=find("clang"), CXX=find("clang++"), CFLAGS="", CXXFLAGS="", CPPFLAGS="", LDFLAGS="")
    if not (mesa_build / "build.ninja").is_file():
        run([
            meson_bin, "setup", str(mesa_build), str(mesa_src), "--wrap-mode=nodownload", "--cross-file", str(cross_file),
            "-Dgallium-drivers=", "-Dvulkan-drivers=freedreno", "-Dfreedreno-kmds=kgsl", "-Dplatforms=macos", "-Dtools=",
            "-Dglx=disabled", "-Degl=disabled", "-Dgbm=disabled", "-Dopengl=false", "-Dgles1=disabled", "-Dgles2=disabled",
            "-Dllvm=disabled", "-Dshared-glapi=disabled", "-Dxmlconfig=disabled", "-Dshader-cache=disabled",
            "-Dbuild-tests=false", "-Dvideo-codecs=", "-Dvulkan-layers=", "-Dlibunwind=disabled", "-Dlmsensors=disabled",
            "-Dvalgrind=disabled", "-Dexpat=disabled", "-Dzstd=disabled", "-Dbuildtype=release", "-Db_ndebug=true",
        ], env=env)
    run(["ninja", "-C", str(mesa_build), *MESA_LIBS], env=env)
    for rel in MESA_LIBS:
        if not (mesa_build / rel).is_file():
            raise SystemExit(f"Missing built Mesa static library: {mesa_build / rel}")


def verify_bundle(bundle: Path, exe: Path, minos: str) -> tuple[str, str]:
    magic, cputype, cpusubtype, filetype = struct.unpack("<IIII", exe.read_bytes()[:16])
    if magic != 0xFEEDFACF or cputype != 0x0100000C or (cpusubtype & 0xFFFFFF) != 0 or filetype != 8:
        raise SystemExit(f"Bad Mach-O header: {magic:#x} {cputype:#x} {cpusubtype:#x} {filetype}")
    otool_l = read_out(["otool", "-l", str(exe)])
    m_bv = re.search(r"cmd LC_BUILD_VERSION\s+cmdsize \d+\s+platform (\d+)\s+minos (\S+)", otool_l)
    if not m_bv or int(m_bv.group(1)) != 2 or not m_bv.group(2).startswith(minos):
        raise SystemExit(f"Bad LC_BUILD_VERSION: {m_bv.groups() if m_bv else None}")
    otool_L = read_out(["otool", "-L", str(exe)])
    print("=== otool -L ===\n" + otool_L, flush=True)
    for bad in FORBIDDEN_DYLIBS:
        if bad in otool_L:
            raise SystemExit(f"Forbidden dylib dependency {bad!r} found in {exe}")
    run(["codesign", "--verify", "--strict", str(bundle)])
    detail = subprocess.run(["codesign", "--display", "--verbose=4", str(bundle)], capture_output=True, text=True, check=True).stderr
    print("=== codesign -dvv ===\n" + detail, flush=True)
    m_cd = re.search(r"^CDHash=([a-f0-9]{40})$", detail, re.M)
    if not m_cd or not re.search(r"^Page size=4096$", detail, re.M):
        raise SystemExit("Missing 40-hex CDHash or Page size=4096")
    return m_cd.group(1), hashlib.sha256(exe.read_bytes()).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--mesa-src", type=Path, required=True)
    ap.add_argument("--mesa-build", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--meson", default=shutil.which("meson") or "meson")
    ap.add_argument("--minos", default="16.7")
    args = ap.parse_args()
    if sys.platform != "darwin":
        raise SystemExit("build_ios16_bundle.py must run on macOS")
    root = Path(__file__).resolve().parents[1]
    exp_mesa = json.loads((root / "manifests/mesa_pin.json").read_text())["mesa_commit"]
    if read_out(["git", "-C", str(args.mesa_src), "rev-parse", "HEAD"]) != exp_mesa:
        raise SystemExit("Mesa commit mismatch")
    sdk = read_out(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"])
    triple = f"arm64-apple-ios{args.minos}"
    configure_and_build_mesa(args.mesa_src, args.mesa_build, sdk, triple, args.meson)
    cenv = {**os.environ, "IPHONEOS_DEPLOYMENT_TARGET": args.minos}
    run([cenv.get("CARGO", "cargo"), "build", "--manifest-path", str(root / "Cargo.toml"),
         "-p", "native-metal-v2-ffi", "--release", "--target", "aarch64-apple-ios"], env=cenv)
    ffi_a = Path(cenv.get("CARGO_TARGET_DIR") or (root / "target")) / "aarch64-apple-ios/release/libnative_metal_v2_ffi.a"
    od = args.out_dir / "obj"
    od.mkdir(parents=True, exist_ok=True)
    pm4, air, objc = root / "cpp/pm4-a740", root / "cpp/air-to-nir", root / "objc/NativeAdrenoMetalV2"
    cxx = ["xcrun", "--sdk", "iphoneos", "clang++", "-std=c++20", "-O2", "-DNDEBUG", "-target", triple, "-isysroot", sdk, "-fstack-protector-strong"]
    pf = cxx + ["-Wall", "-Wextra", "-Wno-missing-field-initializers", f"-I{root/'schema/include'}", f"-I{pm4/'include'}", f"-I{pm4/'third_party/mesa-registers/generated'}"]
    af = cxx + ["-Wall", "-Wextra", "-DHAVE_FUNC_ATTRIBUTE_PACKED=1", "-DNM_AIR_HAS_MESA=1", "-DUTIL_ARCH_LITTLE_ENDIAN=1",
                "-DUTIL_ARCH_BIG_ENDIAN=0", "-DHAVE_PTHREAD=1", "-DHAVE_TIMESPEC_GET=1", "-DHAVE_STRUCT_TIMESPEC=1", f"-I{air/'include'}", f"-I{air/'src'}"]
    for s in ("include", "src", "src/compiler", "src/compiler/nir", "src/freedreno", "src/freedreno/common", "src/freedreno/ir3"):
        af += ["-isystem", str(args.mesa_src / s)]
    for s in ("src", "src/compiler", "src/compiler/nir", "src/freedreno/ir3", "src/freedreno/isa"):
        af += ["-isystem", str(args.mesa_build / s)]
    of = pf + ["-fobjc-arc", "-Wno-deprecated-declarations", f"-I{objc}", f"-I{air/'include'}"]
    jobs = [(pf + ["-c", str(pm4 / r), "-o", str(od / f"pm4_{Path(r).stem}.o")], od / f"pm4_{Path(r).stem}.o") for r in PM4_SOURCES]
    jobs += [(af + ["-c", str(air / "src" / n), "-o", str(od / f"air_{Path(n).stem}.o")], od / f"air_{Path(n).stem}.o") for n in AIR_SOURCES]
    jobs.append((of + ["-c", str(objc / "NativeAdrenoMetalV2.mm"), "-o", str(od / "NativeAdrenoMetalV2.o")], od / "NativeAdrenoMetalV2.o"))
    with concurrent.futures.ThreadPoolExecutor() as pool:
        objs = list(pool.map(lambda j: (run(j[0]), str(j[1]))[1], jobs))
    bnd = args.out_dir / "NativeAdrenoMetal.bundle"
    if bnd.exists():
        shutil.rmtree(bnd)
    bnd.mkdir(parents=True)
    exe = bnd / "NativeAdrenoMetal"
    run(["xcrun", "--sdk", "iphoneos", "clang++", "-bundle", "-target", triple, "-isysroot", sdk, "-fstack-protector-strong",
         *objs, str(ffi_a), *(str(args.mesa_build / r) for r in MESA_LIBS), "-lz",
         "-framework", "Foundation", "-framework", "Metal", "-framework", "IOSurface", "-framework", "QuartzCore", "-o", str(exe)])
    (bnd / "Info.plist").write_bytes(plistlib.dumps({
        "CFBundleIdentifier": "org.blu-sharky.NativeAdrenoMetal", "CFBundleExecutable": "NativeAdrenoMetal",
        "CFBundlePackageType": "BNDL", "CFBundleVersion": "1", "CFBundleShortVersionString": "1",
        "NSPrincipalClass": "NativeAdrenoMetalDevice", "MinimumOSVersion": args.minos,
    }, fmt=plistlib.FMT_XML))
    run(["codesign", "--force", "--sign", "-", "--pagesize", "4096", "--identifier", "org.blu-sharky.NativeAdrenoMetal", str(bnd)])
    cdhash, sha256 = verify_bundle(bnd, exe, args.minos)
    trust = {"bundle_id": "org.blu-sharky.NativeAdrenoMetal", "principal_class": "NativeAdrenoMetalDevice",
             "target": triple, "cdhash": cdhash, "sha256": sha256, "size_bytes": exe.stat().st_size,
             "git_commit": read_out(["git", "-C", str(root), "rev-parse", "HEAD"]), "mesa_commit": exp_mesa, "vulkan_free": True}
    (args.out_dir / "trust.json").write_text(json.dumps(trust, indent=2) + "\n")
    print("SUCCESS:", json.dumps(trust, indent=2), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
