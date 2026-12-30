#!/usr/bin/env python3
"""Self-contained Android-x86 9.0 QEMU VM manager shared by Bloodx86sim & HiQA.

Provides a unified, standalone CLI to provision, create, boot, start, pause,
resume, stop, inspect, and install APKs on real Android-x86 9.0 TCG/KVM VMs
without requiring an external checkout of either repository.

Slot layout is 100% wire-compatible with HiQA's nativeprovider/nativeguest
(`android-x86.json`, `ports.json`, `qmp.sock`, `qemu.pid`, `data.img`), and
auto-discovers slots across both Bloodx86sim's own data directory and HiQA
edge directories.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import time
import urllib.request

HERE = Path(__file__).resolve().parent
PROBE_SCRIPT = HERE / "android_x86_probe.py"

ANDROID_ISO_NAME = "android.iso"
ANDROID_ISO_URL = (
    "https://downloads.sourceforge.net/project/android-x86/"
    "Release%209.0/android-x86_64-9.0-r2.iso"
)
ANDROID_ISO_SHA256 = "f7eb8fc56f29ad5432335dc054183acf086c539f3990f0b6e9ff58bd6df4604e"

APIDEMOS_APK_NAME = "ApiDemos-debug.apk"
APIDEMOS_APK_URL = (
    "https://github.com/appium/android-apidemos/releases/download/"
    "v6.0.18/ApiDemos-debug.apk"
)
APIDEMOS_APK_SHA256 = "a9eecf37b26cd084855c530db81c2bb1b91f4c1b095a04f47aa7c20e2791f686"


def default_data_root() -> Path:
    env = os.environ.get("BLOODX86SIM_VM_ROOT") or os.environ.get("BLOODX86SIM_DATA")
    if env:
        return Path(env)
    return Path.home() / ".local/share/bloodx86sim/android-vm"


def default_runtime_dir(data_root: Path) -> Path:
    env = os.environ.get("BLOODX86SIM_VM_RUNTIME")
    if env:
        return Path(env)
    return data_root / "runtime"


def find_runtime_env(runtime_dir: Path | None = None) -> tuple[dict[str, str], dict[str, str | None]]:
    """Builds PATH + LD_LIBRARY_PATH finding system or bundled QEMU/ADB/tools."""
    env = dict(os.environ)
    candidates: list[Path] = []
    if runtime_dir:
        candidates.append(runtime_dir / "pkg")
        candidates.append(runtime_dir)
    if os.environ.get("BLOODX86SIM_VM_RUNTIME"):
        p = Path(os.environ["BLOODX86SIM_VM_RUNTIME"])
        candidates.extend([p / "pkg", p])
    candidates.append(default_runtime_dir(default_data_root()) / "pkg")
    for root in sorted(Path("/var/tmp").glob("hiqa-soak.*")):
        candidates.append(root / "pkg")

    extra_path: list[str] = []
    extra_ld: list[str] = []
    for pkg in candidates:
        if not pkg.is_dir():
            continue
        for rel in (
            "usr/bin",
            "usr/sbin",
            "bin",
            "sbin",
            "usr/lib/android-sdk/platform-tools",
            "usr/lib/android-sdk/build-tools",
        ):
            d = pkg / rel
            if d.is_dir():
                extra_path.append(str(d))
        for rel in (
            "usr/lib/x86_64-linux-gnu",
            "usr/lib/x86_64-linux-gnu/android",
            "usr/lib",
        ):
            d = pkg / rel
            if d.is_dir():
                extra_ld.append(str(d))

    if extra_path:
        cur_path = env.get("PATH", "")
        env["PATH"] = ":".join(extra_path + ([cur_path] if cur_path else []))
    if extra_ld:
        cur_ld = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = ":".join(extra_ld + ([cur_ld] if cur_ld else []))

    tools = {
        "qemu": shutil.which("qemu-system-x86_64", path=env.get("PATH")),
        "adb": shutil.which("adb", path=env.get("PATH")),
        "bsdtar": shutil.which("bsdtar", path=env.get("PATH")),
        "mke2fs": shutil.which("mke2fs", path=env.get("PATH")),
    }
    return env, tools


def find_artifact(name: str, runtime_dir: Path | None = None) -> Path | None:
    """Finds android.iso or ApiDemos-debug.apk across Bloodx86sim and HiQA runtime dirs."""
    search: list[Path] = []
    if runtime_dir:
        search.append(runtime_dir)
    if os.environ.get("BLOODX86SIM_VM_RUNTIME"):
        search.append(Path(os.environ["BLOODX86SIM_VM_RUNTIME"]))
    search.append(default_runtime_dir(default_data_root()))
    for root in sorted(Path("/var/tmp").glob("hiqa-soak.*")):
        search.append(root)
    for d in search:
        cand = d / name
        if cand.is_file():
            return cand
    return None


def discover_slot_dirs(data_root: Path | None = None) -> list[Path]:
    """Discovers Android-x86 9.0 slot directories across Bloodx86sim and HiQA layouts."""
    seen: set[Path] = set()
    slots: list[Path] = []

    def add_children(parent: Path, pattern: str = "*"):
        if not parent.is_dir():
            return
        for cand in sorted(parent.glob(pattern)):
            if not cand.is_dir():
                continue
            if not ((cand / "android-x86.json").is_file() or (cand / "ports.json").is_file()):
                continue
            try:
                rp = cand.resolve()
            except OSError:
                rp = cand
            if rp not in seen:
                seen.add(rp)
                slots.append(cand)

    root = data_root or default_data_root()
    add_children(root / "slots")
    add_children(root / "android-x86")
    add_children(root)
    if os.environ.get("HIQA_ANDROID_SLOTS"):
        add_children(Path(os.environ["HIQA_ANDROID_SLOTS"]))
    if os.environ.get("HIQA_DATA_DIR"):
        add_children(Path(os.environ["HIQA_DATA_DIR"]) / "android-x86")
    for base in sorted(Path("/data/home").glob("hiqa-soak.*")):
        add_children(base / "n/android-x86", "check-*")
    return slots


def read_live_pid(slot: Path, meta: dict | None = None) -> int:
    pid_file = slot / "qemu.pid"
    if pid_file.is_file():
        try:
            pid = int(pid_file.read_text().strip())
            if pid > 1 and Path(f"/proc/{pid}").is_dir():
                return pid
        except (ValueError, OSError):
            pass
    if meta:
        try:
            pid = int(meta.get("guest", {}).get("pid", 0))
            if pid > 1 and Path(f"/proc/{pid}").is_dir():
                return pid
        except (ValueError, TypeError):
            pass
    return 0


def allocate_ports(used: set[int]) -> list[int]:
    """Allocates 5 free local TCP ports matching HiQA's [adb, guest, appium, uia2, mjpeg]."""
    ports: list[int] = []
    reserved = set(used) | {5037}
    for candidate in range(20000, 32000):
        if candidate in reserved:
            continue
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            sock.bind(("127.0.0.1", candidate))
            ports.append(candidate)
            reserved.add(candidate)
            if len(ports) == 5:
                return ports
        except OSError:
            continue
        finally:
            sock.close()
    raise RuntimeError("unable to allocate 5 free loopback ports for Android-x86 slot")


def used_ports(data_root: Path) -> set[int]:
    used: set[int] = set()
    for slot in discover_slot_dirs(data_root):
        pf = slot / "ports.json"
        if pf.is_file():
            try:
                vals = json.loads(pf.read_text())
                if isinstance(vals, list):
                    used.update(int(x) for x in vals)
            except Exception:
                pass
    return used


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def download_verified(url: str, dst: Path, expected_sha256: str) -> Path:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_file() and sha256_file(dst) == expected_sha256:
        return dst
    tmp = dst.with_suffix(dst.suffix + ".part")
    print(f"Downloading {dst.name} from {url} ...", file=sys.stderr)
    with urllib.request.urlopen(url, timeout=120) as resp, tmp.open("wb") as out:
        shutil.copyfileobj(resp, out, length=1 << 20)
    digest = sha256_file(tmp)
    if digest != expected_sha256:
        tmp.unlink(missing_ok=True)
        raise RuntimeError(f"SHA-256 mismatch for {dst.name}: got {digest}, expected {expected_sha256}")
    tmp.replace(dst)
    return dst


def resolve_slot(slot_ref: str, data_root: Path) -> Path:
    cand = Path(slot_ref)
    if cand.is_dir():
        return cand
    for s in discover_slot_dirs(data_root):
        if s.name == slot_ref:
            return s
    return data_root / "slots" / slot_ref


def read_slot_info(slot: Path) -> dict:
    meta = {}
    mf = slot / "android-x86.json"
    if mf.is_file():
        try:
            meta = json.loads(mf.read_text())
        except Exception:
            meta = {}
    ports = []
    pf = slot / "ports.json"
    if pf.is_file():
        try:
            ports = json.loads(pf.read_text())
        except Exception:
            ports = []
    ident = meta.get("identity", {})
    adb_port = int(ident.get("adb_port") or (ports[0] if len(ports) >= 2 else 0))
    serial = str(ident.get("serial") or (f"127.0.0.1:{ports[1]}" if len(ports) >= 2 else ""))
    pid = read_live_pid(slot, meta)
    data_img = slot / "data.img"
    disk_mb = 0.0
    if data_img.is_file():
        st = data_img.stat()
        disk_mb = round((st.st_blocks * 512) / (1024 * 1024), 1)
    return {
        "slot": slot.name,
        "path": str(slot),
        "state": "running" if pid > 1 else meta.get("state", "stopped"),
        "pid": pid,
        "adb_port": adb_port,
        "serial": serial,
        "ports": ports,
        "qmp_sock": str(slot / "qmp.sock"),
        "has_qmp": (slot / "qmp.sock").exists(),
        "disk_used_mb": disk_mb,
    }


def apply_launcher_tuning(slot: Path, env: dict[str, str], adb_bin: str) -> None:
    """Locks Launcher3, disables calibration/taskbar popups, and keeps display awake."""
    info = read_slot_info(slot)
    if not info["adb_port"] or not info["serial"]:
        return
    base = [adb_bin, "-P", str(info["adb_port"]), "-s", info["serial"]]
    subprocess.run([adb_bin, "-P", str(info["adb_port"]), "connect", info["serial"]],
                   env=env, capture_output=True, timeout=10)
    cmds = [
        "settings put system screen_off_timeout 2147483647",
        "svc power stayon true",
        "wm size 360x640",
        "wm density 160",
        "su -c 'pm disable org.zeroxlab.util.tscal'",
        "su -c 'pm disable com.farmerbb.taskbar.androidx86'",
        "su -c 'cmd package set-home-activity com.android.launcher3/com.android.launcher3.Launcher'",
        "input keyevent KEYCODE_WAKEUP",
        "wm dismiss-keyguard",
        "am start -W -n com.android.launcher3/com.android.launcher3.Launcher",
    ]
    for c in cmds:
        try:
            subprocess.run(base + ["shell", c], env=env, capture_output=True, timeout=12)
        except Exception:
            pass


def run_probe(slot: Path, action: str, runtime_dir: Path | None = None,
              timeout: int = 300, extra_args: list[str] | None = None) -> int:
    if not PROBE_SCRIPT.is_file():
        raise RuntimeError(f"android_x86_probe.py missing at {PROBE_SCRIPT}")
    pf = slot / "ports.json"
    if not pf.is_file():
        raise RuntimeError(f"missing ports.json in {slot}; run 'create' first")
    ports = json.loads(pf.read_text())
    if len(ports) != 5:
        raise RuntimeError(f"invalid ports.json in {slot}")
    env, tools = find_runtime_env(runtime_dir)
    if not tools["qemu"] and action in ("boot", "start"):
        raise RuntimeError("qemu-system-x86_64 not found in PATH or runtime pkg/")
    cmd = [
        sys.executable, str(PROBE_SCRIPT),
        "--workdir", str(slot),
        "--adb-port", str(ports[0]),
        "--serial", f"127.0.0.1:{ports[1]}",
        "--appium-port", str(ports[2]),
        "--system-port", str(ports[3]),
        "--mjpeg-port", str(ports[4]),
    ]
    if extra_args:
        cmd.extend(extra_args)
    cmd.append(action)
    proc = subprocess.run(cmd, env=env, timeout=timeout)
    if proc.returncode == 0 and action in ("boot", "start", "home") and tools["adb"]:
        apply_launcher_tuning(slot, env, tools["adb"])
    return proc.returncode


def host_capacity() -> dict:
    mem_total_mb = 0
    mem_avail_mb = 0
    if Path("/proc/meminfo").is_file():
        for line in Path("/proc/meminfo").read_text().splitlines():
            if line.startswith("MemTotal:"):
                mem_total_mb = int(line.split()[1]) // 1024
            elif line.startswith("MemAvailable:"):
                mem_avail_mb = int(line.split()[1]) // 1024
    cpus = os.cpu_count() or 1
    has_kvm = Path("/dev/kvm").exists()
    ksm_path = Path("/sys/kernel/mm/ksm/run")
    ksm = ksm_path.read_text().strip() if ksm_path.is_file() else "unavailable"
    usable_mb = max(0, mem_total_mb - 600)
    return {
        "cpus": cpus,
        "kvm": has_kvm,
        "mem_total_mb": mem_total_mb,
        "mem_avail_mb": mem_avail_mb,
        "ksm_run": ksm,
        "max_vms_default_1536m": usable_mb // 1750,
        "max_vms_compact_1024m": usable_mb // 1180,
        "max_vms_ksm_pooled": int((usable_mb / 1180) * 1.45) if usable_mb else 0,
    }


def cmd_setup(args) -> int:
    data_root = Path(args.data_dir)
    rt = Path(args.runtime_dir) if args.runtime_dir else default_runtime_dir(data_root)
    rt.mkdir(parents=True, exist_ok=True)
    env, tools = find_runtime_env(rt)
    iso = find_artifact(ANDROID_ISO_NAME, rt)
    apk = find_artifact(APIDEMOS_APK_NAME, rt)
    if args.download:
        if iso is None:
            iso = download_verified(ANDROID_ISO_URL, rt / ANDROID_ISO_NAME, ANDROID_ISO_SHA256)
        if apk is None:
            apk = download_verified(APIDEMOS_APK_URL, rt / APIDEMOS_APK_NAME, APIDEMOS_APK_SHA256)
    report = {
        "ok": True,
        "runtime_dir": str(rt),
        "tools": tools,
        "android_iso": str(iso) if iso else None,
        "apidemos_apk": str(apk) if apk else None,
        "probe_script": str(PROBE_SCRIPT),
        "capacity": host_capacity(),
    }
    print(json.dumps(report, indent=2, ensure_ascii=False))
    return 0


def cmd_create(args) -> int:
    data_root = Path(args.data_dir)
    rt = Path(args.runtime_dir) if args.runtime_dir else default_runtime_dir(data_root)
    slot = data_root / "slots" / args.slot
    slot.mkdir(parents=True, exist_ok=True)
    os.chmod(slot, 0o700)
    pf = slot / "ports.json"
    if pf.is_file():
        ports = json.loads(pf.read_text())
    else:
        ports = allocate_ports(used_ports(data_root))
        pf.write_text(json.dumps(ports))
        os.chmod(pf, 0o600)

    iso = find_artifact(ANDROID_ISO_NAME, rt)
    apk = find_artifact(APIDEMOS_APK_NAME, rt)
    linked = {}
    for name, src in ((ANDROID_ISO_NAME, iso), (APIDEMOS_APK_NAME, apk)):
        dst = slot / name
        if src and not dst.exists():
            dst.symlink_to(src)
        linked[name] = str(dst.resolve()) if dst.exists() else None

    print(json.dumps({
        "ok": True,
        "slot": args.slot,
        "path": str(slot),
        "ports": ports,
        "serial": f"127.0.0.1:{ports[1]}",
        "adb_port": ports[0],
        "artifacts": linked,
    }, indent=2, ensure_ascii=False))
    return 0


def cmd_list(args) -> int:
    data_root = Path(args.data_dir)
    rows = [read_slot_info(s) for s in discover_slot_dirs(data_root)]
    if args.json:
        print(json.dumps({"slots": rows, "capacity": host_capacity()}, indent=2, ensure_ascii=False))
    else:
        cap = host_capacity()
        print(
            f"Host: {cap['cpus']} vCPU, KVM={cap['kvm']}, RAM={cap['mem_avail_mb']}/{cap['mem_total_mb']} MiB, "
            f"KSM={cap['ksm_run']} (est max: {cap['max_vms_default_1536m']} default / "
            f"{cap['max_vms_compact_1024m']} compact / {cap['max_vms_ksm_pooled']} KSM-pooled)"
        )
        if not rows:
            print("No Android-x86 9.0 slots found. Create one with: android-vm create vm-1")
        for r in rows:
            print(f"  {r['slot']:34s}  {r['state']:8s}  pid={r['pid']:<7d}  adb={r['adb_port']}/{r['serial']}  disk={r['disk_used_mb']}MB")
    return 0


def cmd_install_apk(args) -> int:
    data_root = Path(args.data_dir)
    rt = Path(args.runtime_dir) if args.runtime_dir else default_runtime_dir(data_root)
    slot = resolve_slot(args.slot, data_root)
    info = read_slot_info(slot)
    if info["pid"] <= 1:
        raise RuntimeError(f"slot {slot.name} is not running")
    env, tools = find_runtime_env(rt)
    if not tools["adb"]:
        raise RuntimeError("adb binary not found")
    apk = Path(args.apk).resolve()
    if not apk.is_file():
        raise RuntimeError(f"APK not found: {apk}")
    subprocess.run([tools["adb"], "-P", str(info["adb_port"]), "connect", info["serial"]],
                   env=env, capture_output=True, timeout=10)
    res = subprocess.run(
        [tools["adb"], "-P", str(info["adb_port"]), "-s", info["serial"], "install", "-r", str(apk)],
        env=env, capture_output=True, text=True, timeout=120,
    )
    print(res.stdout.strip())
    if res.stderr.strip():
        print(res.stderr.strip(), file=sys.stderr)
    return res.returncode


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="bloodx86sim android-vm",
        description="Unified Android-x86 9.0 QEMU VM manager (Bloodx86sim + HiQA).",
    )
    parser.add_argument("--data-dir", default=str(default_data_root()), help="VM slot storage root")
    parser.add_argument("--runtime-dir", default="", help="Directory holding android.iso / pkg/")
    sub = parser.add_subparsers(dest="command", required=True)

    p_setup = sub.add_parser("setup", help="Inspect/download Android-x86 9.0 ISO, ApiDemos APK and QEMU/ADB tools")
    p_setup.add_argument("--download", action="store_true", help="Download verified android.iso & ApiDemos-debug.apk if missing")
    p_setup.set_defaults(func=cmd_setup)

    p_create = sub.add_parser("create", help="Create a new Android-x86 9.0 slot with free ports")
    p_create.add_argument("slot", help="Slot ID (e.g. vm-1)")
    p_create.set_defaults(func=cmd_create)

    p_list = sub.add_parser("list", help="List all Android-x86 9.0 slots and host capacity")
    p_list.add_argument("--json", action="store_true", help="Output JSON")
    p_list.set_defaults(func=cmd_list)

    p_cap = sub.add_parser("capacity", help="Show host CPU/RAM/KSM multi-instance capacity")
    p_cap.set_defaults(func=lambda _a: (print(json.dumps(host_capacity(), indent=2)), 0)[1])

    p_apk = sub.add_parser("install-apk", help="Install an APK into a running Android-x86 9.0 slot")
    p_apk.add_argument("slot", help="Slot ID or directory path")
    p_apk.add_argument("apk", help="Path to .apk file")
    p_apk.set_defaults(func=cmd_install_apk)

    for act in ("boot", "start", "status", "pause", "resume", "home", "warm", "test", "stop"):
        p_act = sub.add_parser(act, help=f"Run android_x86_probe.py {act} on a slot")
        p_act.add_argument("slot", help="Slot ID or directory path")
        p_act.add_argument("--timeout", type=int, default=300)
        p_act.set_defaults(
            func=lambda a, _act=act: run_probe(
                resolve_slot(a.slot, Path(a.data_dir)),
                _act,
                Path(a.runtime_dir) if a.runtime_dir else None,
                timeout=a.timeout,
            )
        )

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
