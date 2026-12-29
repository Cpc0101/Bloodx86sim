"""Small split dyld cache containing two independently callable ARM64 exports."""
from pathlib import Path
import struct
import subprocess
import sys


def cache_fixture(directory):
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    main = directory / "dyld_sim_shared_cache_arm64"
    base, stride = 0x180000000, 0xC000
    for i, lib in enumerate(("A", "B")):
        data = bytearray(stride)
        addr = base + i * stride
        data[:16] = b"dyld_v1   arm64\0"
        struct.pack_into("<II", data, 16, 576, 2)
        data[88:104] = bytes([i + 1]) * 16
        struct.pack_into("<QQ", data, 224, base, 2 * stride)
        struct.pack_into("<QQQII", data, 576, addr, 0x8000, 0, 5, 5)
        struct.pack_into("<QQQII", data, 608, addr + 0x8000, 0x4000, 0x8000, 1, 1)
        if not i:
            struct.pack_into("<II", data, 448, 640, 2)
            for j in range(2):
                struct.pack_into("<QQQII", data, 640 + j * 32, base + stride * j + 0x4000,
                                 0, 0, 704 + j * 8, 0)
            data[704:720] = b"/A.test\0/B.test\0"
            struct.pack_into("<II", data, 392, 768, 1)
            struct.pack_into("<16sQ32s", data, 768, bytes([2]) * 16, stride, b".01")
        # Each image has an RX text range and an R-only trie. Export offsets
        # are relative to the image's mach_header, not to the cache base.
        struct.pack_into("<8I", data, 0x4000, 0xfeedfacf, 0x0100000c, 0, 6, 3, 240, 0, 0)
        struct.pack_into("<II16sQQQQIIII", data, 0x4020, 25, 152, b"__TEXT",
                         addr + 0x4000, 0x4000, 0x4000, 0x4000, 5, 5, 1, 0)
        struct.pack_into("<16s16sQQII", data, 0x4068, b"__text", b"__TEXT",
                         addr + 0x4800, 8, 0x4800, 2)
        struct.pack_into("<II16sQQQQIIII", data, 0x40b8, 25, 72, b"__LINKEDIT",
                         addr + 0x8000, 0x4000, 0x8000, 0x4000, 1, 1, 0, 0)
        symbol = ("_cached_" + lib).encode()
        trie = bytes([0, 1]) + symbol + bytes([0, len(symbol) + 4, 3, 0, 0x80, 0x10, 0])
        struct.pack_into("<4I", data, 0x4100, 0x80000033, 16, 0x8000, len(trie))
        data[0x8000:0x8000 + len(trie)] = trie
        struct.pack_into("<II", data, 0x4800, 0xd2800000 | ((i + 1) << 5), 0xd65f03c0)
        (main if not i else Path(str(main) + ".01")).write_bytes(data)
        (directory / f"{lib}.tbd").write_text(
            "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios-simulator ]\n"
            f"install-name: '/{lib}.test'\nexports:\n"
            "  - targets: [ arm64-ios-simulator ]\n"
            f"    symbols: [ _cached_{lib} ]\n...\n")
    src = directory / "cache.c"
    src.write_text("extern long cached_A(void), cached_B(void);\n"
                   "int main(void) { return cached_A() == 1 && cached_B() == 2 ? 0 : 42; }\n")
    obj = directory / "cache.o"
    program = directory / "cache"
    subprocess.run(["clang", "-target", "arm64-apple-ios17.0-simulator", "-ffreestanding",
                    "-fno-stack-protector", "-Oz", "-c", src, "-o", obj], check=True)
    subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "ios-simulator",
                    "17.0", "17.0", "-o", program, obj, directory / "A.tbd", directory / "B.tbd",
                    "-fixup_chains"], check=True)
    return main, program


if __name__ == "__main__":
    print(*cache_fixture(sys.argv[1]))
