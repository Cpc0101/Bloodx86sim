#!/usr/bin/env python3
"""End-to-end integration test for Bloodx86sim lightweight Android APK runtime:
- Built-in `--demo` CLI commands (`run-elf`, `run-dex`, `inspect-apk`, `run-apk`, `android-pool`)
- Real `clang --target=aarch64-linux-gnu -fPIC -shared` + `ld.lld` `.so` with `DT_GNU_HASH`
  and `R_AARCH64_RELATIVE` function pointer relocation, packaged in a real `ZIP_DEFLATED` `.apk`
  and executed via Dalvik -> JNI -> native x86-64 JIT!
"""

import os
import shutil
import struct
import subprocess
import tempfile
import unittest
import zipfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "target", "bloodx86sim")


def find_lld():
    for cand in (
        shutil.which("ld.lld"),
        "/usr/lib/llvm-18/bin/ld.lld",
        "/usr/bin/ld.lld",
    ):
        if cand and os.path.exists(cand):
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


def build_test_dex(n_arg: int, add_const: int) -> bytes:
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
        112,
        144,
        156,
        180,
        204,
        236,
    )
    data_sec = bytearray()
    str_offs = []
    for s in strings:
        str_offs.append(data_off + len(data_sec))
        data_sec += uleb128(len(s)) + s + b"\x00"
    while len(data_sec) % 4:
        data_sec.append(0)

    main_code_off = data_off + len(data_sec)
    # const/16 v0, n_arg; invoke-static {v0}, Demo.nativeSum; move-result v1;
    # add-int/lit8 v1, v1, add_const; return v1
    code = struct.pack(
        "<HHHHHHHHH",
        0x0013,
        n_arg & 0xFFFF,
        0x1071,
        2,
        0x0000,
        0x010A,
        0x01D8,
        ((add_const & 0xFF) << 8) | 0x01,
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
    struct.pack_into(
        "<IIIIIIIIIIII",
        dex,
        56,
        8,
        str_ids_off,
        3,
        type_ids_off,
        2,
        proto_ids_off,
        0,
        0,
        3,
        method_ids_off,
        1,
        class_defs_off,
    )
    struct.pack_into("<II", dex, 104, len(data_sec), data_off)
    for i, off in enumerate(str_offs):
        struct.pack_into("<I", dex, str_ids_off + i * 4, off)
    for i, si in enumerate([0, 2, 3]):
        struct.pack_into("<I", dex, type_ids_off + i * 4, si)
    struct.pack_into("<IIIIII", dex, proto_ids_off, 0, 0, 0, 1, 0, 0)
    struct.pack_into("<HHIHHIHHI", dex, method_ids_off, 1, 1, 5, 2, 0, 6, 2, 1, 7)
    struct.pack_into(
        "<IIIIIIII",
        dex,
        class_defs_off,
        2,
        1,
        0xFFFFFFFF,
        0,
        0xFFFFFFFF,
        0,
        class_data_off,
        0,
    )
    dex[data_off:] = data_sec
    struct.pack_into("<I", dex, 8, zlib.adler32(dex[12:]) & 0xFFFFFFFF)
    return bytes(dex)


class AndroidApkIntegration(unittest.TestCase):
    def test_builtin_demos(self):
        out_elf = subprocess.check_output([BIN, "run-elf", "--demo"], text=True)
        self.assertIn("Hello from ARM64 Android ELF on Bloodx86sim!", out_elf)
        self.assertIn("code=0", out_elf)

        out_dex = subprocess.check_output([BIN, "run-dex", "--demo"], text=True)
        self.assertIn("ret_val=50005000", out_dex)

        out_ins = subprocess.check_output([BIN, "inspect-apk", "--demo"], text=True)
        self.assertIn("Java_com_blood_Demo_nativeSum", out_ins)

        out_apk = subprocess.check_output([BIN, "run-apk", "--demo"], text=True)
        self.assertIn("ret_val=50005042", out_apk)
        self.assertIn("jni_calls=1", out_apk)

        out_pool = subprocess.check_output([BIN, "android-pool", "32", "16"], text=True)
        self.assertIn("Pure-Android max instances", out_pool)

    def test_real_clang_arm64_so_in_deflated_apk(self):
        lld = find_lld()
        if not lld or not shutil.which("clang"):
            self.skipTest("clang + ld.lld required to cross-compile real AArch64 .so")

        with tempfile.TemporaryDirectory() as d:
            c_src = os.path.join(d, "jni_demo.c")
            so_path = os.path.join(d, "librealndk.so")
            apk_path = os.path.join(d, "real_clang_demo.apk")

            with open(c_src, "w", encoding="utf-8") as f:
                f.write(
                    """
static int helper_bonus(int x) { return x + 100; }
static int (*volatile fn_ptr)(int) = helper_bonus;

int Java_com_blood_Demo_nativeSum(void *env, void *cls, int n) {
    (void)env; (void)cls;
    int s = 0;
    for (int i = 1; i <= n; i++) s += i;
    return fn_ptr(s);
}
"""
                )

            subprocess.check_call(
                [
                    "clang",
                    "--target=aarch64-linux-gnu",
                    "-O2",
                    "-fPIC",
                    "-shared",
                    "-nostdlib",
                    f"-fuse-ld={lld}",
                    "-Wl,--hash-style=gnu",
                    "-o",
                    so_path,
                    c_src,
                ]
            )
            with open(so_path, "rb") as sf:
                so_bytes = sf.read()
            dex_bytes = build_test_dex(1000, 7)

            with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("AndroidManifest.xml", struct.pack("<II", 0x00080003, 8))
                zf.writestr("classes.dex", dex_bytes)
                zf.writestr("lib/arm64-v8a/librealndk.so", so_bytes)

            ins = subprocess.check_output([BIN, "inspect-apk", apk_path], text=True)
            self.assertIn("lib/arm64-v8a/librealndk.so", ins)
            self.assertIn("Java_com_blood_Demo_nativeSum", ins)

            run = subprocess.check_output([BIN, "run-apk", apk_path], text=True)
            # sum(1..1000)=500500 -> +100 via R_AARCH64_RELATIVE fn_ptr = 500600 -> +7 in Dalvik = 500607
            self.assertIn("ret_val=500607", run)
            self.assertIn("jni_calls=1", run)
            self.assertIn("relocations=1", run)

    def test_multi_so_cross_link_and_jni_env_callbacks(self):
        lld = find_lld()
        if not lld or not shutil.which("clang"):
            self.skipTest("clang + ld.lld required")

        with tempfile.TemporaryDirectory() as d:
            core_c = os.path.join(d, "mathcore.c")
            jni_c = os.path.join(d, "appjni.c")
            core_so = os.path.join(d, "libmathcore.so")
            jni_so = os.path.join(d, "libappjni.so")
            apk_path = os.path.join(d, "multi_so_jni.apk")

            # Library 1: libmathcore.so with __attribute__((constructor)) -> DT_INIT_ARRAY!
            with open(core_c, "w", encoding="utf-8") as f:
                f.write(
                    """
static volatile int g_init_bonus = 0;

__attribute__((constructor))
static void init_mathcore(void) {
    g_init_bonus = 50;
}

int math_combine(int a, int b) {
    return a + b + g_init_bonus;
}
"""
                )

            # Library 2: libappjni.so links against libmathcore.so AND invokes live JNIEnv* callbacks!
            with open(jni_c, "w", encoding="utf-8") as f:
                f.write(
                    """
extern int math_combine(int a, int b);

typedef struct {
    void *fn[232];
} JNINativeInterface;

typedef const JNINativeInterface *JNIEnv;

int Java_com_blood_Demo_nativeSum(JNIEnv *env, void *cls, int n) {
    (void)cls;
    const JNINativeInterface *vt = *env;

    int (*GetVersion)(JNIEnv *) = (int (*)(JNIEnv *))vt->fn[4];
    void *(*NewStringUTF)(JNIEnv *, const char *) = (void *(*)(JNIEnv *, const char *))vt->fn[167];
    int (*GetStringUTFLength)(JNIEnv *, void *) = (int (*)(JNIEnv *, void *))vt->fn[168];
    int (*GetArrayLength)(JNIEnv *, void *) = (int (*)(JNIEnv *, void *))vt->fn[171];
    void *(*NewIntArray)(JNIEnv *, int) = (void *(*)(JNIEnv *, int))vt->fn[176];
    int *(*GetIntArrayElements)(JNIEnv *, void *, unsigned char *) = (int *(*)(JNIEnv *, void *, unsigned char *))vt->fn[187];

    int ver_ok = (GetVersion(env) == 0x00010006) ? 10 : 0;
    void *s = NewStringUTF(env, "Bloodx86sim-JNI"); // length 15
    int slen = GetStringUTFLength(env, s);

    void *arr = NewIntArray(env, 4);
    int alen = GetArrayLength(env, arr); // 4
    int *elems = GetIntArrayElements(env, arr, 0);
    elems[0] = n;
    elems[1] = slen;
    elems[2] = alen;
    elems[3] = ver_ok;

    int acc = elems[0] + elems[1] + elems[2] + elems[3]; // 1000 + 15 + 4 + 10 = 1029
    // Cross-library PLT/GOT call into libmathcore.so (+50 from DT_INIT_ARRAY constructor!):
    return math_combine(acc, 21); // 1029 + 21 + 50 = 1100
}
"""
                )

            subprocess.check_call(
                [
                    "clang", "--target=aarch64-linux-gnu", "-O2", "-fPIC", "-shared",
                    "-nostdlib", f"-fuse-ld={lld}", "-Wl,-soname,libmathcore.so",
                    "-o", core_so, core_c,
                ]
            )
            subprocess.check_call(
                [
                    "clang", "--target=aarch64-linux-gnu", "-O2", "-fPIC", "-shared",
                    "-nostdlib", f"-fuse-ld={lld}", f"-L{d}", "-lmathcore",
                    "-o", jni_so, jni_c,
                ]
            )

            with open(core_so, "rb") as f1, open(jni_so, "rb") as f2:
                core_bytes, jni_bytes = f1.read(), f2.read()
            dex_bytes = build_test_dex(1000, 5) # +5 in Dalvik -> 1105!

            with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("AndroidManifest.xml", struct.pack("<II", 0x00080003, 8))
                zf.writestr("classes.dex", dex_bytes)
                # Put dependent library FIRST to prove topological DT_NEEDED ordering works!
                zf.writestr("lib/arm64-v8a/libappjni.so", jni_bytes)
                zf.writestr("lib/arm64-v8a/libmathcore.so", core_bytes)

            run = subprocess.check_output([BIN, "run-apk", apk_path], text=True)
            self.assertIn("ret_val=1105", run)
            self.assertIn("jni_calls=1", run)
            self.assertIn("jni_env_callbacks=6", run)
            self.assertIn("cross_lib=1", run)
            self.assertIn("ctors=1", run)


if __name__ == "__main__":
    unittest.main()
