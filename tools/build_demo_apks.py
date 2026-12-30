#!/usr/bin/env python3
"""Build pre-packaged showcase Android .apk files for Bloodx86sim Studio:
  1. BloodDemo.apk  - built-in zero-dependency DEX + ARM64 ELF .so + binary AXML manifest
  2. MultiSoJni.apk - real clang aarch64-linux-gnu 2-.so cross-linked JNI APK (when clang+ld.lld exist)
"""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
BLOOD = ROOT / "target/bloodx86sim"
OUT_DIR = ROOT / "target/demo_apks"


def find_lld():
    for cand in (
        shutil.which("ld.lld"),
        "/usr/lib/llvm-18/bin/ld.lld",
        "/usr/bin/ld.lld",
    ):
        if cand and Path(cand).is_file():
            return cand
    return None


def uleb128(v: int) -> bytes:
    out = bytearray()
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            break
    return bytes(out)


def build_axml_manifest(package: str, version_name: str, min_sdk: int, target_sdk: int, main_activity: str, perm: str) -> bytes:
    """Build a minimal valid Android binary AXML manifest decoded by pkg/android_rt/axml.blood."""
    strings = [
        "http://schemas.android.com/apk/res/android",
        "manifest",
        "package",
        package,
        "versionName",
        version_name,
        "uses-sdk",
        "minSdkVersion",
        "targetSdkVersion",
        "uses-permission",
        "name",
        perm,
        "application",
        "activity",
        main_activity,
    ]
    # String pool (UTF-16LE, RES_STRING_POOL_TYPE = 0x0001)
    offsets = []
    str_blob = bytearray()
    for s in strings:
        offsets.append(len(str_blob))
        u16 = s.encode("utf-16le")
        str_blob += struct.pack("<H", len(s)) + u16 + b"\x00\x00"
    while len(str_blob) % 4:
        str_blob.append(0)
    sp_header_size = 28
    strings_start = sp_header_size + len(strings) * 4
    sp_size = strings_start + len(str_blob)
    sp = bytearray()
    sp += struct.pack("<HHIIIII", 0x0001, sp_header_size, sp_size, len(strings), 0, 0, strings_start)
    sp += struct.pack("<I", 0)  # stylesStart
    for off in offsets:
        sp += struct.pack("<I", off)
    sp += str_blob

    def start_elem(name_idx: int, attrs: list) -> bytes:
        # attrs: list of (ns_idx, name_idx, raw_str_idx, val_type, val_data)
        chunk_size = 36 + len(attrs) * 20
        buf = bytearray()
        buf += struct.pack("<HHIIIIIIHHHHHH",
                           0x0102, 16, chunk_size, 1, 0xFFFFFFFF,
                           0xFFFFFFFF, name_idx,
                           20, 20, len(attrs), 0, 0, 0, 0)
        for ns_i, n_i, raw_i, vtype, vdata in attrs:
            buf += struct.pack("<IIIHBB I", ns_i, n_i, raw_i, 8, 0, vtype, vdata)
        return bytes(buf)

    def end_elem(name_idx: int) -> bytes:
        return struct.pack("<HHIIIIII", 0x0103, 16, 24, 1, 0xFFFFFFFF, 0xFFFFFFFF, name_idx, 0)[:24]

    NS = 0
    NO_NS = 0xFFFFFFFF
    T_STR = 0x03
    T_INT = 0x10

    body = bytearray()
    body += start_elem(1, [
        (NO_NS, 2, 3, T_STR, 3),
        (NS, 4, 5, T_STR, 5),
    ])
    body += start_elem(6, [
        (NS, 7, 0xFFFFFFFF, T_INT, min_sdk),
        (NS, 8, 0xFFFFFFFF, T_INT, target_sdk),
    ])
    body += end_elem(6)
    body += start_elem(9, [
        (NS, 10, 11, T_STR, 11),
    ])
    body += end_elem(9)
    body += start_elem(12, [])
    body += start_elem(13, [
        (NS, 10, 14, T_STR, 14),
    ])
    body += end_elem(13)
    body += end_elem(12)
    body += end_elem(1)

    total = 8 + len(sp) + len(body)
    return struct.pack("<HHI", 0x0003, 8, total) + bytes(sp) + bytes(body)


def build_multi_so_dex(n_arg: int, add_const: int) -> bytes:
    strings = [
        b"I",
        b"II",
        b"Landroid/util/Log;",
        b"Lcom/blood/Demo;",
        b"V",
        b"i",
        b"main",
        b"nativeSum",
    ]
    str_ids_off, type_ids_off, proto_ids_off, method_ids_off, class_defs_off, data_off = (
        112, 144, 156, 180, 204, 236,
    )
    data_sec = bytearray()
    str_offs = []
    for s in strings:
        str_offs.append(data_off + len(data_sec))
        data_sec += uleb128(len(s)) + s + b"\x00"
    while len(data_sec) % 4:
        data_sec.append(0)

    main_code_off = data_off + len(data_sec)
    code = struct.pack(
        "<HHHHHHHHH",
        0x0013, n_arg & 0xFFFF,
        0x1071, 2, 0x0000,
        0x010A,
        0x01D8, ((add_const & 0xFF) << 8) | 0x01,
        0x010F,
    )
    data_sec += struct.pack("<HHHHII", 4, 0, 1, 0, 0, len(code) // 2) + code
    while len(data_sec) % 4:
        data_sec.append(0)

    class_data_off = data_off + len(data_sec)
    data_sec += uleb128(0) + uleb128(0) + uleb128(2) + uleb128(0)
    data_sec += uleb128(1) + uleb128(9) + uleb128(main_code_off)
    data_sec += uleb128(1) + uleb128(0x109) + uleb128(0)
    while len(data_sec) % 4:
        data_sec.append(0)

    file_size = data_off + len(data_sec)
    dex = bytearray(file_size)
    dex[0:8] = b"dex\n035\x00"
    struct.pack_into("<III", dex, 32, file_size, 112, 0x12345678)
    struct.pack_into("<IIIIIIIIIIII", dex, 56,
                     8, str_ids_off, 3, type_ids_off, 2, proto_ids_off,
                     0, 0, 3, method_ids_off, 1, class_defs_off)
    struct.pack_into("<II", dex, 104, len(data_sec), data_off)
    for i, off in enumerate(str_offs):
        struct.pack_into("<I", dex, str_ids_off + i * 4, off)
    for i, si in enumerate([0, 2, 3]):
        struct.pack_into("<I", dex, type_ids_off + i * 4, si)
    struct.pack_into("<IIIIII", dex, proto_ids_off, 0, 0, 0, 1, 0, 0)
    struct.pack_into("<HHIHHIHHI", dex, method_ids_off, 1, 1, 5, 2, 0, 6, 2, 1, 7)
    struct.pack_into("<IIIIIIII", dex, class_defs_off,
                     2, 1, 0xFFFFFFFF, 0, 0xFFFFFFFF, 0, class_data_off, 0)
    dex[data_off:] = data_sec
    struct.pack_into("<I", dex, 8, zlib.adler32(dex[12:]) & 0xFFFFFFFF)
    return bytes(dex)


def build_multi_so_apk(out_path: Path):
    lld = find_lld()
    if not lld or not shutil.which("clang"):
        print("skip MultiSoJni.apk (no clang / ld.lld)", file=sys.stderr)
        return
    with tempfile.TemporaryDirectory(prefix="bx-apk-") as d:
        tmp = Path(d)
        core_c = tmp / "mathcore.c"
        jni_c = tmp / "appjni.c"
        core_so = tmp / "libmathcore.so"
        jni_so = tmp / "libappjni.so"
        core_c.write_text(
            "static volatile int g_init_bonus = 0;\n"
            "__attribute__((constructor))\n"
            "static void init_mathcore(void) { g_init_bonus = 50; }\n"
            "int math_combine(int a, int b) { return a + b + g_init_bonus; }\n",
            encoding="utf-8",
        )
        jni_c.write_text(
            "extern int math_combine(int a, int b);\n"
            "typedef struct { void *fn[232]; } JNINativeInterface;\n"
            "typedef const JNINativeInterface *JNIEnv;\n"
            "int Java_com_blood_Demo_nativeSum(JNIEnv *env, void *cls, int n) {\n"
            "  (void)cls;\n"
            "  const JNINativeInterface *vt = *env;\n"
            "  int (*GetVersion)(JNIEnv *) = (int (*)(JNIEnv *))vt->fn[4];\n"
            "  void *(*NewStringUTF)(JNIEnv *, const char *) = (void *(*)(JNIEnv *, const char *))vt->fn[167];\n"
            "  int (*GetStringUTFLength)(JNIEnv *, void *) = (int (*)(JNIEnv *, void *))vt->fn[168];\n"
            "  int (*GetArrayLength)(JNIEnv *, void *) = (int (*)(JNIEnv *, void *))vt->fn[171];\n"
            "  void *(*NewIntArray)(JNIEnv *, int) = (void *(*)(JNIEnv *, int))vt->fn[176];\n"
            "  int *(*GetIntArrayElements)(JNIEnv *, void *, unsigned char *) = (int *(*)(JNIEnv *, void *, unsigned char *))vt->fn[187];\n"
            "  int ver_ok = (GetVersion(env) == 0x00010006) ? 10 : 0;\n"
            "  void *s = NewStringUTF(env, \"Bloodx86sim-JNI\");\n"
            "  int slen = GetStringUTFLength(env, s);\n"
            "  void *arr = NewIntArray(env, 4);\n"
            "  int alen = GetArrayLength(env, arr);\n"
            "  int *elems = GetIntArrayElements(env, arr, 0);\n"
            "  elems[0] = n; elems[1] = slen; elems[2] = alen; elems[3] = ver_ok;\n"
            "  return math_combine(elems[0] + elems[1] + elems[2] + elems[3], 21);\n"
            "}\n",
            encoding="utf-8",
        )
        subprocess.check_call([
            "clang", "--target=aarch64-linux-gnu", "-O2", "-fPIC", "-shared",
            "-nostdlib", f"-fuse-ld={lld}", "-Wl,-soname,libmathcore.so",
            "-o", str(core_so), str(core_c),
        ])
        subprocess.check_call([
            "clang", "--target=aarch64-linux-gnu", "-O2", "-fPIC", "-shared",
            "-nostdlib", f"-fuse-ld={lld}", f"-L{tmp}", "-lmathcore",
            "-o", str(jni_so), str(jni_c),
        ])
        axml = build_axml_manifest(
            "com.blood.multisojni", "2.1.0", 24, 34,
            "com.blood.Demo", "android.permission.INTERNET",
        )
        dex = build_multi_so_dex(1000, 5)
        with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("AndroidManifest.xml", axml)
            zf.writestr("classes.dex", dex)
            zf.writestr("lib/arm64-v8a/libappjni.so", jni_so.read_bytes())
            zf.writestr("lib/arm64-v8a/libmathcore.so", core_so.read_bytes())
        print(f"Wrote MultiSoJni APK: {out_path} ({out_path.stat().st_size} bytes)")


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    subprocess.check_call([str(BLOOD), "build-demo-apk", str(OUT_DIR / "BloodDemo.apk")])
    build_multi_so_apk(OUT_DIR / "MultiSoJni.apk")


if __name__ == "__main__":
    main()
