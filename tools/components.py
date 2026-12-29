"""Inventory pinned x86Sim guest binaries and exercise an actual Metal backend."""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
APP = Path(os.environ.get("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
ARM64, X64 = 0x100000C, 0x1000007
SHIMS = {
    "simshim": "compat/libsimshim.dylib",
    "simfb": "SimFramebuffer.framework/SimFramebuffer",
    "simhid": "SimulatorHID.framework/SimulatorHID",
    "simax": "libsimax.dylib",
    "simaudio": "libsimaudio.dylib",
    "simnet": "libsimnet.dylib",
    "simcam": "libsimcam.dylib",
    "simmotion": "libsimmotion.dylib",
    "simswt": "libsimswt.dylib",
    "simbg": "libsimbg.dylib",
    "xcrt": "libxcrtshim.dylib",
    **{name: name for name in ("bluetoothsim", "coremlc", "fpsim2host", "fseventsd", "ideagent",
                              "indigohid", "iosurfaced", "metalhostd", "mmhost", "netconfig",
                              "nisimhost", "openurl", "pairsimhost", "simbridge")},
}


def macho(path, arch):
    with path.open("rb") as f:
        head = f.read(32)
    magic, cpu, _, filetype, count, size, _, _ = struct.unpack("<8I", head)
    if (magic != 0xFEEDFACF or cpu != arch or filetype not in (2, 6, 8)
            or count == 0 or count * 8 > size or size > path.stat().st_size - 32):
        raise ValueError(f"invalid Mach-O header or architecture in {path}")
    return "arm64 Mach-O" if arch == ARM64 else "x86_64 Mach-O"


def elf(path):
    with path.open("rb") as f:
        head = f.read(64)
    if len(head) != 64 or head[:6] != b"\x7fELF\x02\x01" or head[18:20] != b"\x3e\x00":
        raise ValueError(f"expected an x86-64 ELF image in {path}")
    return "x86_64 ELF"


def inspect(app):
    version = (app / "VERSION").read_text().strip()
    host = app / "host"
    loader = app / "darling/libexec/darling/usr/libexec/darling"
    files = {host / name / "arm64" / filename: ARM64 for name, filename in SHIMS.items()}
    files.update({
        host / "idroid/arm64-iphoneos/idroid-installd": ARM64,
        host / "simhost/simhost": X64, loader / "arm64host": X64,
        loader / "libarm64jit.so": None, app / "darling/bin/darlingserver": None,
        app / "linux/mtlvk/target/release/mtlvk": None, app / "bin/ikernel": None,
    })
    binaries = []
    for path, arch in files.items():
        kind = macho(path, arch) if arch else elf(path)
        binaries.append({"path": str(path.relative_to(app)), "format": kind, "bytes": path.stat().st_size})
    return {"root": str(app), "version": version, "binaries": binaries}


def gpu_test(gpu, source, app, cpu):
    env = os.environ.copy()
    if cpu:
        driver = app / "linux/mtlvk/target/vrooom"
        icd = driver / "vrooom_icd.json"
        if not icd.is_file():
            raise FileNotFoundError(f"missing CPU Vulkan driver {icd}")
        env["VK_DRIVER_FILES"] = env["VK_ICD_FILENAMES"] = str(icd)
        env["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, [str(driver), env.get("LD_LIBRARY_PATH")]))
    listing = subprocess.check_output([gpu, "--list-gpus"], env=env, timeout=30, text=True)
    devices = json.loads(listing)
    if not any(d.get("usable") for d in devices):
        raise RuntimeError(f"no usable Vulkan devices in {listing}")
    print(listing, flush=True)
    for args in (["selftest"], ["selftest-compute", source / "tests/metal/shaders/probe_metallib.h"]):
        subprocess.run([gpu, *args], env=env, check=True, timeout=120)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", default=APP, type=Path)
    parser.add_argument("--gpu", type=Path, help="run this mtlvk backend's image and compute tests")
    parser.add_argument("--cpu", action="store_true", help="use the installed VROOOM driver")
    parser.add_argument("--source", type=Path, default=os.environ.get("X86SIM_SRC", ROOT / "external/x86sim"))
    args = parser.parse_args()
    try:
        if args.gpu:
            gpu_test(args.gpu.resolve(), args.source.resolve(), args.app.resolve(), args.cpu)
        else:
            print(json.dumps(inspect(args.app.resolve()), indent=2))
    except (OSError, ValueError, struct.error, RuntimeError, subprocess.SubprocessError) as exc:
        sys.exit(f"components: {exc}")


if __name__ == "__main__":
    main()
