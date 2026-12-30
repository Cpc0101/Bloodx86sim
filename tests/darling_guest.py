"""Run Darling with only the Blood translator in an offline x86-64 Linux VM."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import uuid

from guest.cache import cache_fixture
from linux_guest import GUEST, ROOT, app_runtime, prepare, run_guest, system_libs

APP = Path(os.getenv("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
LOADER = Path("darling/libexec/darling/usr/libexec/darling")
LLVM = ("llvm-profdata", "llvm-cov")
COVERAGE = all(shutil.which(tool) for tool in LLVM)
HELLO = "hello from arm64: x86sim 42 -1234567890123 3.250 argc=3"
CASES = {
    "cold": (HELLO, "/Volumes/SystemRoot/fixtures/hello.sim"),
    "warm": (HELLO, "/Volumes/SystemRoot/fixtures/hello.sim"),
    "prefix": (HELLO, "/tmp/in-prefix.sim"),
    "split": ("/A.test", "/B.test"),
    "shards": ("/A.test", "/B.test"),
    "display": ("simfb: frame 1 190x96", "SimFramebuffer", "libsystem_blocks.dylib"),
    "tide": ('"event":"ready"', '"event":"ack"', '"event":"tree"', '"text":"05:00"', '"event":"quit"'),
    "fp16": ("hash 4e29bcb4 cmp 1 0",),
    "fp16v": ("fp16v hash 4896cfc7 maxv 9",),
    "sigmaskprobe": ("blocked: SEGV 1 BUS 1", "inherited child sum 6000", "blocked thread sum 6000"),
    "procident": ("platform rc=4 value=7", "uuid rc=56 own=yes", "PASS"),
    "fused": (" fused\n",),
    "rootvol": ("ok  ",),
    "setattrprobe": ("ok  ",),
    "dualbind": ("127.0.0.1->4 ::1->6", "127.0.0.1->6", "udp 4-then-6"),
}


def populate(root, args):
    prepare(root, args)
    app_runtime(root)
    subprocess.run([sys.executable, ROOT / "tools/install_darling.py", root / "darling",
                    "--from-app", args.app], check=True)
    # Only the private copy is changed. A fallback must be impossible in this test.
    (root / LOADER / "libarm64jit.compat.so").unlink(missing_ok=True)
    (root / "bin/libblood_arm64jit.so").symlink_to("/" + str(LOADER / "libarm64jit.so"))
    binaries = ["darling/bin/darling", "darling/bin/darlingserver", LOADER / "mldr",
                LOADER / "libarm64jit.so", "bin/arm64host", "bin/bloodx86sim"]
    if COVERAGE:
        for tool in LLVM:
            shutil.copyfile(shutil.which(tool), root / "bin" / tool)
            binaries.append("bin/" + tool)
    for lib in system_libs(root / path for path in binaries):
        dest = root / lib.relative_to("/")
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(lib, dest)
    for name in ("hello", *list(CASES)[list(CASES).index("fp16"):]):
        source = args.app / "tests/arm64" / (name + ".sim")
        shutil.copyfile(source, root / "fixtures" / source.name)
    sfb = args.app.resolve() / "host/simfb/arm64/SimFramebuffer.framework"
    subprocess.run(["make", "-C", ROOT / "guest", "all", "display", "test-bundles", "SFB_DIR=" + str(sfb)], check=True)
    libs = root / "fixtures/Frameworks"
    libs.mkdir()
    for name in ("Foundation", "UIKit", "XCTest", "CoreFoundation", "CoreGraphics", "IOSurface", "libobjc.A.dylib", "libunwind.dylib", "libsystem_blocks.dylib", "libxpc.dylib"):
        shutil.copyfile(ROOT / "target/guest" / name, libs / name)
    shutil.copyfile(sfb / "SimFramebuffer", libs / "SimFramebuffer")
    shutil.copyfile(ROOT / "target/guest/display.sim", root / "fixtures/display.sim")
    shutil.copyfile(ROOT / "target/simfb", root / "bin/simfb")
    # Exercise the same Mach-O and control events on the host and under
    # mldr. Compare every BGRA byte, including the new timer and artwork.
    bundle = ROOT / "target/Tide.app"
    app = root / "fixtures/Tide.app"
    tests = root / "fixtures/TideTests.xctest"
    if COVERAGE:
        src = ROOT / "examples/Tide"
        build = [ROOT / "target/bloodx86sim", "app", "build", "--coverage", "-o"]
        subprocess.run([*build, app, "--info-plist", src / "Info.plist", src / "main.m", src / "Coast.m"], check=True)
        subprocess.run([*build, tests, src / "TideTests.m"], check=True)
        bundle = app
    else:
        for dest in (app, tests):
            dest.mkdir()
            for name in (dest.stem, "Info.plist"):
                shutil.copyfile(ROOT / "target" / dest.name / name, dest / name)
    tag = "/bx-tide-" + uuid.uuid4().hex + ".ring"
    ring = Path("/dev/shm" + tag)
    environ = {k: v for k, v in os.environ.items()
               if not k.startswith(("BLOODX86SIM_", "X86SIM_A64_", "SIMULATOR_", "SIMFB_", "BX_UI_"))}
    try:
        subprocess.run([ROOT / "target/bloodx86sim", "exec", "--frame-ring", tag, "--library-path",
                        ROOT / "target/guest", "--app", bundle], env=environ, capture_output=True,
                       input=b"tap 246 123\ntree\nquit\n", check=True, timeout=20)
        pixels = subprocess.check_output([ROOT / "target/simfb", "snapshot", ring], timeout=10)
        if len(pixels) != 390 * 844 * 4:
            raise ValueError("bad Tide reference image")
        (root / "fixtures/tide.bgra").write_bytes(pixels)
    finally:
        ring.unlink(missing_ok=True)
    (root / "fixtures/expected.bgra").write_bytes(
        b"".join(bytes((x, y, 164, 255)) for y in range(96) for x in range(190)))
    # Real Darling + real Blood + a generated split dyld cache. The
    # synthetic cache is not an Apple runtime and contains no Apple code.
    cache, program = cache_fixture(root.parent / "cache")
    directory = root / "runtime/System/Library/Caches/com.apple.dyld"
    directory.mkdir(parents=True)
    for part in (cache, Path(str(cache) + ".01")):
        shutil.copyfile(part, directory / part.name)
    shutil.copyfile(program, root / "fixtures/cache.sim")
    subprocess.run([ROOT / "target/bloodx86sim", "aot", "cache", directory / cache.name,
                    root / "shards", "-j", "2"], check=True)
    shutil.copyfile(GUEST / "linux_init.sh", root / "init")
    shutil.copyfile(GUEST / "darling_test.sh", root / "run-test")


def verify(output):
    if not all(marker in output for marker in ("BX-PIXELS-OK\n", "BX-TIDE-OK\n",
                                                "DARLING-READY\n", "\nBX-GUEST-EXIT 0\n")):
        raise ValueError("Darling guest did not finish successfully")
    report = re.search(r"^BX-TEST-REPORT\n(.*?)^BX-TEST-END$", output, re.M | re.S)
    if not report:
        raise ValueError("missing hosted test results")
    result = json.loads(report.group(1))
    if (result["passed"] != 2 or result["failed"] or [t["name"] for t in result["cases"]] !=
            ["TideTests/testDuration", "TideTests/testStartAndPause"]):
        raise ValueError("wrong hosted XCTest results")
    if COVERAGE:
        lines = result["coverage"]["lines"]
        if len(result["coverage"]["images"]) != 2 or not 0 < lines["covered"] <= lines["executable"]:
            raise ValueError("missing app or test coverage")
        print(f'Darling guest LLVM coverage {lines["covered"]}/{lines["executable"]} lines')
    sections = re.findall(r"^BX-CASE (\w+)\n(.*?)^BX-EXIT (\d+)$", output, re.M | re.S)
    if [name for name, _, _ in sections] != list(CASES):
        raise ValueError("incomplete or duplicate test cases")
    stats = {}
    for name, body, status in sections:
        if int(status) != (7 if name in ("cold", "warm", "prefix") else 0):
            raise ValueError(f"{name}: wrong exit status {status}")
        for expected in CASES[name]:
            if expected not in body:
                raise ValueError(f"{name}: missing {expected!r}")
        if name in ("rootvol", "setattrprobe"):
            if "BAD" in body or body.count("ok  ") != (15 if name == "rootvol" else 4):
                raise ValueError(f"{name}: incorrect filesystem results")
        if name == "fused" and body.count(" fused\n") != 6:
            raise ValueError("fused: expected six fused arithmetic results")
        rows = [json.loads(line) for line in body.splitlines() if line.startswith('{"instructions":')]
        if len(rows) != 1 or rows[0]["instructions"] <= 0:
            raise ValueError(f"{name}: missing Blood translator statistics")
        stats[name] = rows[0]
    if not (stats["cold"]["jit_compiles"] > stats["warm"]["jit_compiles"]
            and stats["cold"]["aot_hits"] == 0 and stats["warm"]["aot_hits"] > 0):
        raise ValueError("warm run did not reuse compiled code")
    if not (stats["split"]["aot_hits"] == 0 and stats["shards"]["aot_hits"] == 2
            and stats["shards"]["shards"] == 2 and stats["shards"]["shards_rejected"] == 0
            and stats["shards"]["jit_compiles"] + 2 == stats["split"]["jit_compiles"]
            and stats["shards"]["instructions"] == stats["split"]["instructions"]):
        raise ValueError("split-cache AOT reuse failed")
    print(f"Darling guest passed {len(stats)} runs, warm AOT hits {stats['warm']['aot_hits']}")


if __name__ == "__main__":
    try:
        run_guest(__doc__, populate, verify, memory=4096, timeout=360, app=APP)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        sys.exit(f"Darling guest: {exc}")
