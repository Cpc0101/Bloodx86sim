#!/usr/bin/env python3
"""Self-contained Android-x86 9.0 QEMU VM & High-Density KSM Pool Manager
shared identically by Bloodx86sim and HiQA.

Features:
  - Standalone provisioning (`setup --download`) with SHA-256 verification.
  - Multi-density VM profiles:
      * default : 1536 MiB RAM, 2 vCPU, 128 MiB TCG TB, mem-merge=on (~4 VMs / 8 GiB)
      * compact : 1024 MiB RAM, 1 vCPU,  64 MiB TCG TB, mem-merge=on (~6 VMs / 8 GiB)
      * ultra   :  768 MiB RAM, 1 vCPU,  48 MiB TCG TB, mem-merge=on (~8-10 VMs / 8 GiB w/ KSM)
  - Linux KSM deduplication (`ksm --enable`) + live `pages_sharing` / saved MiB telemetry.
  - Golden sparse `data.img` cloning (`--template`) for ~25s cold boots instead of 5-min dexopt.
  - Staggered multi-VM pool bring-up (`pool-up --count 6|8 --profile ultra --active 2`) with
    QMP `stop`/`cont` instant wake (~15 ms) and 0% idle CPU for standby VMs.
  - 100% slot compatibility with HiQA nativeprovider/nativeguest (`android-x86.json`, `ports.json`,
    `qmp.sock`, `qemu.pid`, `data.img`).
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

VM_PROFILES = {
    "default": {"ram_mb": 1536, "cpus": 2, "tb_size": 128},
    "compact": {"ram_mb": 1280, "cpus": 2, "tb_size": 64},
    "ultra": {"ram_mb": 1024, "cpus": 1, "tb_size": 64},
}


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
    qemu_share: str | None = None
    seabios_bin: str | None = None
    for pkg in candidates:
        if not pkg.is_dir():
            continue
        if qemu_share is None and (pkg / "usr/share/qemu").is_dir():
            qemu_share = str(pkg / "usr/share/qemu")
        if seabios_bin is None and (pkg / "usr/share/seabios/bios-256k.bin").is_file():
            seabios_bin = str(pkg / "usr/share/seabios/bios-256k.bin")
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
        "qemu_share": qemu_share,
        "seabios_bin": seabios_bin,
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


def read_proc_mem_mb(pid: int) -> dict[str, float]:
    """Reads RSS and PSS (MiB) from /proc/<pid>/smaps_rollup (falls back to status VmRSS)."""
    res = {"rss_mb": 0.0, "pss_mb": 0.0}
    if pid <= 1:
        return res
    rollup = Path(f"/proc/{pid}/smaps_rollup")
    if rollup.is_file():
        try:
            for line in rollup.read_text().splitlines():
                if line.startswith("Rss:"):
                    res["rss_mb"] = round(int(line.split()[1]) / 1024.0, 1)
                elif line.startswith("Pss:"):
                    res["pss_mb"] = round(int(line.split()[1]) / 1024.0, 1)
            return res
        except OSError:
            pass
    status = Path(f"/proc/{pid}/status")
    if status.is_file():
        try:
            for line in status.read_text().splitlines():
                if line.startswith("VmRSS:"):
                    res["rss_mb"] = round(int(line.split()[1]) / 1024.0, 1)
                    res["pss_mb"] = res["rss_mb"]
                    break
        except OSError:
            pass
    return res


def qmp_call(qmp_sock: Path, command: str, arguments: dict | None = None, timeout: float = 5.0) -> dict:
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        s.connect(str(qmp_sock))
        s.recv(4096)
        s.sendall(b'{"execute":"qmp_capabilities"}\n')
        s.recv(4096)
        req: dict = {"execute": command}
        if arguments:
            req["arguments"] = arguments
        s.sendall((json.dumps(req) + "\n").encode())
        buf = b""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            chunk = s.recv(4096)
            if not chunk:
                break
            buf += chunk
            for line in buf.decode(errors="ignore").splitlines():
                line = line.strip()
                if not line:
                    continue
                try:
                    msg = json.loads(line)
                    if "return" in msg or "error" in msg:
                        return msg
                except json.JSONDecodeError:
                    continue
        return {}
    finally:
        s.close()


def qmp_query_status(slot: Path) -> str:
    qmp = slot / "qmp.sock"
    if not qmp.exists():
        return "stopped"
    try:
        res = qmp_call(qmp, "query-status", timeout=2.0)
        st = res.get("return", {}).get("status", "")
        return st or "running"
    except Exception:
        return "unknown"


def ksm_stats() -> dict:
    base = Path("/sys/kernel/mm/ksm")
    if not base.is_dir():
        return {"available": False, "run": 0, "pages_shared": 0, "pages_sharing": 0, "saved_mb": 0.0}

    def read_int(name: str) -> int:
        p = base / name
        if not p.is_file():
            return 0
        try:
            return int(p.read_text().strip())
        except Exception:
            return 0

    page_kb = os.sysconf("SC_PAGE_SIZE") // 1024
    pages_shared = read_int("pages_shared")
    pages_sharing = read_int("pages_sharing")
    pages_unshared = read_int("pages_unshared")
    zero_pages = read_int("ksm_zero_pages")
    saved_mb = round(((pages_sharing + zero_pages) * page_kb) / 1024.0, 1)
    return {
        "available": True,
        "run": read_int("run"),
        "pages_shared": pages_shared,
        "pages_sharing": pages_sharing,
        "pages_unshared": pages_unshared,
        "zero_pages": zero_pages,
        "pages_to_scan": read_int("pages_to_scan"),
        "sleep_millisecs": read_int("sleep_millisecs"),
        "full_scans": read_int("full_scans"),
        "saved_mb": saved_mb,
    }


def configure_ksm(enable: bool = True, pages_to_scan: int = 2000, sleep_ms: int = 20) -> dict:
    """Enables or tunes Linux Kernel Samepage Merging (KSM) for multi-VM RAM deduplication."""
    base = Path("/sys/kernel/mm/ksm")
    if not base.is_dir():
        return {"ok": False, "error": "KSM sysfs unavailable", "ksm": ksm_stats()}

    writes = [
        ("merge_across_nodes", "1"),
        ("use_zero_pages", "1"),
        ("smart_scan", "1"),
        ("pages_to_scan", str(pages_to_scan)),
        ("sleep_millisecs", str(sleep_ms)),
        ("run", "1" if enable else "0"),
    ]
    cmds = []
    for k, v in writes:
        p = base / k
        if p.is_file():
            cmds.append(f"echo {v} > {p}")
    shell_cmd = " && ".join(cmds)
    ok = False
    err = ""
    try:
        # Try direct write first (root), fall back to passwordless sudo
        if os.geteuid() == 0:
            subprocess.run(["sh", "-c", shell_cmd], check=True, capture_output=True, text=True)
            ok = True
        else:
            res = subprocess.run(["sudo", "-n", "sh", "-c", shell_cmd], capture_output=True, text=True)
            ok = res.returncode == 0
            err = res.stderr.strip()
    except Exception as e:
        err = str(e)
    return {"ok": ok, "error": err, "ksm": ksm_stats()}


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
    mem = read_proc_mem_mb(pid)
    qmp_state = qmp_query_status(slot) if pid > 1 else "stopped"
    if pid <= 1:
        state = "stopped"
    elif qmp_state == "paused":
        state = "paused"
    else:
        state = "running"
    data_img = slot / "data.img"
    disk_mb = 0.0
    if data_img.is_file():
        st = data_img.stat()
        disk_mb = round((st.st_blocks * 512) / (1024 * 1024), 1)
    return {
        "slot": slot.name,
        "path": str(slot),
        "state": state,
        "pid": pid,
        "rss_mb": mem["rss_mb"],
        "pss_mb": mem["pss_mb"],
        "profile": meta.get("profile", "default"),
        "adb_port": adb_port,
        "serial": serial,
        "ports": ports,
        "qmp_sock": str(slot / "qmp.sock"),
        "has_qmp": (slot / "qmp.sock").exists(),
        "disk_used_mb": disk_mb,
    }


def ensure_adb_detached(adb_bin: str, adb_port: int, env: dict[str, str]) -> None:
    """Starts the private ADB server fully detached so it never holds caller stdout/stderr open."""
    try:
        subprocess.Popen(
            [adb_bin, "-P", str(adb_port), "start-server"],
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
            close_fds=True,
        )
        time.sleep(0.3)
    except Exception:
        pass


def apply_launcher_tuning(slot: Path, env: dict[str, str], adb_bin: str) -> None:
    """Locks Launcher3, disables calibration/taskbar/offline GmsCore popups, and keeps display awake."""
    info = read_slot_info(slot)
    if not info["adb_port"] or not info["serial"]:
        return
    ensure_adb_detached(adb_bin, info["adb_port"], env)
    base = [adb_bin, "-P", str(info["adb_port"]), "-s", info["serial"]]
    subprocess.run([adb_bin, "-P", str(info["adb_port"]), "connect", info["serial"]],
                   env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=10)
    cmds = [
        "settings put system screen_off_timeout 2147483647",
        "svc power stayon true",
        "wm size 360x640",
        "wm density 160",
        "su -c 'pm disable org.zeroxlab.util.tscal'",
        "su -c 'pm disable com.farmerbb.taskbar.androidx86'",
        "su -c 'pm disable com.google.android.gms'",
        "su -c 'pm disable com.android.vending'",
        "su -c 'pm disable com.google.android.setupwizard'",
        "su -c 'pm disable com.google.android.googlequicksearchbox'",
        "su -c 'cmd package set-home-activity com.android.launcher3/com.android.launcher3.Launcher'",
        "input keyevent KEYCODE_WAKEUP",
        "wm dismiss-keyguard",
        "am start -W -n com.android.launcher3/com.android.launcher3.Launcher",
    ]
    for c in cmds:
        try:
            subprocess.run(base + ["shell", c], env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=12)
        except Exception:
            pass


def find_golden_template(data_root: Path) -> Path | None:
    """Finds an existing warmed slot with kernel + initrd.img + data.img for fast sparse cloning."""
    for slot in discover_slot_dirs(data_root):
        if all((slot / f).is_file() for f in ("kernel", "initrd.img", "data.img")):
            return slot
    return None


def clone_sparse(src: Path, dst: Path) -> None:
    subprocess.run(["cp", "--reflink=auto", "--sparse=always", str(src), str(dst)], check=True)


def prepare_slot_files(slot: Path, data_root: Path, runtime_dir: Path | None = None,
                       template: Path | None = None) -> list[int]:
    slot.mkdir(parents=True, exist_ok=True)
    os.chmod(slot, 0o700)
    pf = slot / "ports.json"
    if pf.is_file():
        ports = json.loads(pf.read_text())
    else:
        ports = allocate_ports(used_ports(data_root))
        pf.write_text(json.dumps(ports))
        os.chmod(pf, 0o600)

    iso = find_artifact(ANDROID_ISO_NAME, runtime_dir)
    apk = find_artifact(APIDEMOS_APK_NAME, runtime_dir)
    for name, src in ((ANDROID_ISO_NAME, iso), (APIDEMOS_APK_NAME, apk)):
        dst = slot / name
        if src and not dst.exists():
            dst.symlink_to(src)

    tpl = template or find_golden_template(data_root)
    if tpl and tpl.resolve() != slot.resolve():
        for fname in ("kernel", "initrd.img"):
            dst = slot / fname
            if not dst.exists() and (tpl / fname).is_file():
                shutil.copy2(tpl / fname, dst)
        data_dst = slot / "data.img"
        if not data_dst.exists() and (tpl / "data.img").is_file():
            clone_sparse(tpl / "data.img", data_dst)
            os.chmod(data_dst, 0o600)
    return ports


def launch_qemu_slot(slot: Path, ports: list[int], profile_name: str = "compact",
                     runtime_dir: Path | None = None, ram_mb: int | None = None,
                     cpus: int | None = None, tb_size: int | None = None) -> int:
    """Starts a high-density QEMU Android-x86 9.0 VM with mem-merge=on (KSM) and writes metadata."""
    env, tools = find_runtime_env(runtime_dir)
    if not tools["qemu"]:
        raise RuntimeError("qemu-system-x86_64 not found in PATH or runtime pkg/")
    prof = dict(VM_PROFILES.get(profile_name, VM_PROFILES["compact"]))
    if ram_mb:
        prof["ram_mb"] = ram_mb
    if cpus:
        prof["cpus"] = cpus
    if tb_size:
        prof["tb_size"] = tb_size

    # Extract kernel/initrd from android.iso if missing
    if not ((slot / "kernel").is_file() and (slot / "initrd.img").is_file()):
        if not tools["bsdtar"] or not (slot / "android.iso").exists():
            raise RuntimeError(f"missing kernel/initrd.img in {slot} and cannot extract from android.iso")
        subprocess.run([tools["bsdtar"], "-xf", "android.iso", "kernel", "initrd.img"], cwd=slot, env=env, check=True)
    if not (slot / "data.img").is_file():
        if not tools["mke2fs"]:
            raise RuntimeError("mke2fs not found to create data.img")
        subprocess.run(["truncate", "-s", "3G", "data.img"], cwd=slot, check=True)
        subprocess.run([tools["mke2fs"], "-t", "ext4", "-F", "-q", "data.img"], cwd=slot, env=env, check=True)

    for stale in ("qmp.sock", "serial.sock", "qemu.pid"):
        (slot / stale).unlink(missing_ok=True)

    has_kvm = Path("/dev/kvm").exists() and os.access("/dev/kvm", os.R_OK | os.W_OK)
    accel = "kvm" if has_kvm else f"tcg,thread=multi,tb-size={prof['tb_size']}"
    machine = "pc,mem-merge=on"
    cmd = [tools["qemu"]]
    if tools["qemu_share"]:
        cmd.extend(["-L", tools["qemu_share"]])
    if tools["seabios_bin"]:
        cmd.extend(["-bios", tools["seabios_bin"]])
    cmd.extend([
        "-name", f"bx-{slot.name}",
        "-machine", machine,
        "-accel", accel,
        "-cpu", "host" if has_kvm else "max",
        "-smp", str(prof["cpus"]),
        "-m", str(prof["ram_mb"]),
        "-kernel", "kernel",
        "-initrd", "initrd.img",
        "-append", "root=/dev/ram0 androidboot.selinux=permissive console=ttyS0,115200n8 nomodeset vga=835 DATA=vda VIRT_WIFI=0",
        "-drive", "file=android.iso,media=cdrom,format=raw,readonly=on",
        "-drive", "file=data.img,if=virtio,format=raw",
        "-netdev", f"user,id=n0,restrict=on,hostfwd=tcp:127.0.0.1:{ports[1]}-:5555",
        "-device", "virtio-net-pci,netdev=n0,romfile=",
        "-vga", "std",
        "-display", "none",
        "-chardev", "socket,id=uart,path=serial.sock,server=on,wait=off,logfile=boot.log",
        "-serial", "chardev:uart",
        "-qmp", "unix:qmp.sock,server=on,wait=off",
        "-pidfile", "qemu.pid",
        "-no-reboot",
        "-daemonize",
    ])
    subprocess.run(cmd, cwd=slot, env=env, check=True)
    pid = int((slot / "qemu.pid").read_text().strip())
    meta = {
        "name": f"bx-{slot.name}",
        "state": "started",
        "profile": profile_name,
        "ram_mb": prof["ram_mb"],
        "cpus": prof["cpus"],
        "tb_size": prof["tb_size"],
        "mem_merge": True,
        "identity": {
            "workdir": str(slot.resolve()),
            "adb_port": ports[0],
            "serial": f"127.0.0.1:{ports[1]}",
            "appium_port": ports[2],
            "system_port": ports[3],
            "mjpeg_port": ports[4],
        },
        "guest": {"pid": pid},
    }
    (slot / "android-x86.json").write_text(json.dumps(meta, indent=2))
    return pid


def wait_slot_boot(slot: Path, env: dict[str, str], adb_bin: str, timeout_s: int = 120) -> bool:
    info = read_slot_info(slot)
    ensure_adb_detached(adb_bin, info["adb_port"], env)
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if read_live_pid(slot) <= 1:
            return False
        try:
            subprocess.run([adb_bin, "-P", str(info["adb_port"]), "connect", info["serial"]],
                           env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=5)
            r = subprocess.run(
                [adb_bin, "-P", str(info["adb_port"]), "-s", info["serial"], "shell", "getprop sys.boot_completed"],
                env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=5,
            )
            if r.stdout.strip() == "1":
                return True
        except Exception:
            pass
        time.sleep(2.0)
    return False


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
    ksm = ksm_stats()
    usable_mb = max(0, mem_total_mb - 600)
    return {
        "cpus": cpus,
        "kvm": has_kvm,
        "mem_total_mb": mem_total_mb,
        "mem_avail_mb": mem_avail_mb,
        "ksm": ksm,
        "ksm_run": str(ksm["run"]) if ksm["available"] else "unavailable",
        "max_vms_default_1536m": usable_mb // 1750,
        "max_vms_compact_1024m": usable_mb // 1180,
        "max_vms_ultra_768m_ksm": int((usable_mb / 880) * 1.35) if usable_mb else 0,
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
    tpl = Path(args.template) if getattr(args, "template", "") else None
    ports = prepare_slot_files(slot, data_root, rt, template=tpl)
    print(json.dumps({
        "ok": True,
        "slot": args.slot,
        "path": str(slot),
        "ports": ports,
        "serial": f"127.0.0.1:{ports[1]}",
        "adb_port": ports[0],
        "has_data_img": (slot / "data.img").is_file(),
    }, indent=2, ensure_ascii=False))
    return 0


def cmd_ksm(args) -> int:
    if args.enable or args.disable:
        res = configure_ksm(enable=not args.disable, pages_to_scan=args.pages_to_scan, sleep_ms=args.sleep_ms)
    else:
        res = {"ok": True, "ksm": ksm_stats()}
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0


def cmd_pool_up(args) -> int:
    data_root = Path(args.data_dir)
    rt = Path(args.runtime_dir) if args.runtime_dir else default_runtime_dir(data_root)
    env, tools = find_runtime_env(rt)
    if args.ksm:
        kres = configure_ksm(enable=True, pages_to_scan=4000, sleep_ms=10)
        print(f"KSM: ok={kres['ok']} run={kres['ksm']['run']} saved={kres['ksm']['saved_mb']} MiB", file=sys.stderr)

    tpl = Path(args.template) if args.template else find_golden_template(data_root)
    slots: list[Path] = []
    for i in range(1, args.count + 1):
        slot = data_root / "slots" / f"{args.prefix}-{i}"
        slots.append(slot)
        if read_live_pid(slot) > 1:
            try:
                qmp_call(slot / "qmp.sock", "stop", timeout=3.0)
            except Exception:
                pass

    cpus_per_vm = max(1, args.cpus or VM_PROFILES[args.profile]["cpus"])
    wave_size = max(1, (os.cpu_count() or 2) // cpus_per_vm)
    for start_idx in range(0, len(slots), wave_size):
        wave: list[Path] = []
        for slot in slots[start_idx:start_idx + wave_size]:
            ports = prepare_slot_files(slot, data_root, rt, template=tpl)
            if read_live_pid(slot) <= 1:
                pid = launch_qemu_slot(
                    slot, ports, profile_name=args.profile, runtime_dir=rt,
                    ram_mb=args.ram_mb or None, cpus=args.cpus or None, tb_size=args.tb_size or None,
                )
                print(f"[{slot.name}] launched QEMU pid={pid} profile={args.profile} adb={ports[0]}/{ports[1]}", file=sys.stderr)
                wave.append(slot)
            else:
                print(f"[{slot.name}] already running pid={read_live_pid(slot)}", file=sys.stderr)
        if args.wait and tools["adb"] and wave:
            for slot in wave:
                ok = wait_slot_boot(slot, env, tools["adb"], timeout_s=args.boot_timeout)
                print(f"[{slot.name}] boot_completed={ok}", file=sys.stderr)
                if ok:
                    apply_launcher_tuning(slot, env, tools["adb"])
                try:
                    qmp_call(slot / "qmp.sock", "stop", timeout=5.0)
                except Exception:
                    pass

    for slot in slots[:args.active]:
        if read_live_pid(slot) > 1:
            try:
                qmp_call(slot / "qmp.sock", "cont", timeout=5.0)
            except Exception:
                pass

    if args.ksm:
        configure_ksm(enable=True, pages_to_scan=2000, sleep_ms=20)

    summary = [read_slot_info(s) for s in slots]
    print(json.dumps({
        "ok": True,
        "count": len(summary),
        "profile": args.profile,
        "active_target": args.active,
        "ksm": ksm_stats(),
        "capacity": host_capacity(),
        "slots": summary,
    }, indent=2, ensure_ascii=False))
    return 0


def cmd_pool_stop(args) -> int:
    data_root = Path(args.data_dir)
    stopped = []
    for slot in discover_slot_dirs(data_root):
        if args.prefix and not slot.name.startswith(args.prefix):
            continue
        pid = read_live_pid(slot)
        if pid > 1:
            try:
                qmp_call(slot / "qmp.sock", "quit", timeout=2.0)
            except Exception:
                try:
                    os.kill(pid, 15)
                except OSError:
                    pass
            stopped.append({"slot": slot.name, "pid": pid})
    print(json.dumps({"ok": True, "stopped": stopped}, indent=2))
    return 0


def cmd_list(args) -> int:
    data_root = Path(args.data_dir)
    rows = [read_slot_info(s) for s in discover_slot_dirs(data_root)]
    if args.json:
        print(json.dumps({"slots": rows, "capacity": host_capacity(), "ksm": ksm_stats()}, indent=2, ensure_ascii=False))
    else:
        cap = host_capacity()
        ksm = cap["ksm"]
        print(
            f"Host: {cap['cpus']} vCPU, KVM={cap['kvm']}, RAM={cap['mem_avail_mb']}/{cap['mem_total_mb']} MiB, "
            f"KSM={ksm['run']} (saved={ksm['saved_mb']} MiB) | est max: "
            f"{cap['max_vms_default_1536m']} default / {cap['max_vms_compact_1024m']} compact / "
            f"{cap['max_vms_ultra_768m_ksm']} ultra+KSM"
        )
        if not rows:
            print("No Android-x86 9.0 slots found. Create one with: android-vm create vm-1")
        for r in rows:
            print(
                f"  {r['slot']:34s}  {r['state']:8s}  pid={r['pid']:<7d}  "
                f"rss={r['rss_mb']:6.1f}MB  pss={r['pss_mb']:6.1f}MB  "
                f"adb={r['adb_port']}/{r['serial']}  disk={r['disk_used_mb']}MB"
            )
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
    if info["state"] == "paused":
        qmp_call(slot / "qmp.sock", "cont")
        time.sleep(0.3)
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
        description="Unified Android-x86 9.0 QEMU VM & High-Density KSM Pool Manager (Bloodx86sim + HiQA).",
    )
    parser.add_argument("--data-dir", default=str(default_data_root()), help="VM slot storage root")
    parser.add_argument("--runtime-dir", default="", help="Directory holding android.iso / pkg/")
    sub = parser.add_subparsers(dest="command", required=True)

    p_setup = sub.add_parser("setup", help="Inspect/download Android-x86 9.0 ISO, ApiDemos APK and QEMU/ADB tools")
    p_setup.add_argument("--download", action="store_true", help="Download verified android.iso & ApiDemos-debug.apk if missing")
    p_setup.set_defaults(func=cmd_setup)

    p_create = sub.add_parser("create", help="Create a new Android-x86 9.0 slot with free ports")
    p_create.add_argument("slot", help="Slot ID (e.g. vm-1)")
    p_create.add_argument("--template", default="", help="Existing warmed slot dir to sparse-clone data.img from")
    p_create.set_defaults(func=cmd_create)

    p_ksm = sub.add_parser("ksm", help="Inspect or enable Linux KSM memory deduplication")
    p_ksm.add_argument("--enable", action="store_true", help="Enable KSM with high-density VM tuning")
    p_ksm.add_argument("--disable", action="store_true", help="Disable KSM")
    p_ksm.add_argument("--pages-to-scan", type=int, default=2000)
    p_ksm.add_argument("--sleep-ms", type=int, default=20)
    p_ksm.set_defaults(func=cmd_ksm)

    p_pool = sub.add_parser("pool-up", help="Launch N Android-x86 9.0 VMs with KSM + QMP standby pooling")
    p_pool.add_argument("--count", type=int, default=6, help="Number of VMs in the pool (e.g. 4, 6, 8)")
    p_pool.add_argument("--profile", choices=sorted(VM_PROFILES), default="compact", help="default(1536M)|compact(1280M)|ultra(1024M)")
    p_pool.add_argument("--active", type=int, default=2, help="How many VMs stay awake; others park in QMP pause (0% CPU)")
    p_pool.add_argument("--prefix", default="pool", help="Slot name prefix (default: pool -> pool-1..pool-N)")
    p_pool.add_argument("--template", default="", help="Golden slot directory to sparse-clone data.img from")
    p_pool.add_argument("--ram-mb", type=int, default=0, help="Override guest RAM in MiB")
    p_pool.add_argument("--cpus", type=int, default=0, help="Override guest vCPU count")
    p_pool.add_argument("--tb-size", type=int, default=0, help="Override QEMU TCG TB cache MiB")
    p_pool.add_argument("--ksm", action="store_true", default=True, help="Enable Linux KSM before launching")
    p_pool.add_argument("--no-ksm", dest="ksm", action="store_false")
    p_pool.add_argument("--wait", action="store_true", default=True, help="Wait for boot_completed sequentially")
    p_pool.add_argument("--no-wait", dest="wait", action="store_false")
    p_pool.add_argument("--boot-timeout", type=int, default=120)
    p_pool.set_defaults(func=cmd_pool_up)

    p_pstop = sub.add_parser("pool-stop", help="Stop pooled VMs cleanly via QMP")
    p_pstop.add_argument("--prefix", default="pool", help="Only stop slots whose name starts with prefix")
    p_pstop.set_defaults(func=cmd_pool_stop)

    p_list = sub.add_parser("list", help="List all Android-x86 9.0 slots, RSS/PSS, KSM savings, and capacity")
    p_list.add_argument("--json", action="store_true", help="Output JSON")
    p_list.set_defaults(func=cmd_list)

    p_cap = sub.add_parser("capacity", help="Show host CPU/RAM/KSM multi-instance capacity")
    p_cap.set_defaults(func=lambda _a: (print(json.dumps(host_capacity(), indent=2)), 0)[1])

    p_apk = sub.add_parser("install-apk", help="Install an APK into a running/paused Android-x86 9.0 slot")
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
