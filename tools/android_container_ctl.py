#!/usr/bin/env python3
"""Shared-kernel Android Container Engine (Redroid / Waydroid density architecture)
shared identically by Bloodx86sim and HiQA.

Targets 20-30+ concurrent real Android instances on an 8 GiB Linux host (~250-350 MiB/container)
by sharing the host Linux kernel + binderfs + cgroup v2 freezer instead of running per-VM kernels.

Requirements on host kernel:
  - Docker or Podman/containerd OCI runtime
  - Linux kernel with CONFIG_ANDROID_BINDER_IPC=y (built-in or `binder_linux` module / binderfs)
  - On kernels without binderfs (e.g. minimal cloud kernels), `probe` reports the exact missing
    kernel feature and recommends either enabling `linux-modules-extra` or using `android-vm pool-up`
    with KSM + QMP standby pooling.
"""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

CONTAINER_PREFIX = "bx-android-"
DEFAULT_IMAGE = "redroid/redroid:11.0.0-latest"
DEFAULT_BASE_PORT = 15555


def detect_kernel_binder() -> dict:
    filesystems = Path("/proc/filesystems").read_text() if Path("/proc/filesystems").is_file() else ""
    misc = Path("/proc/misc").read_text() if Path("/proc/misc").is_file() else ""
    has_binderfs = "binder" in filesystems
    dev_binders = sorted(str(p) for p in Path("/dev").glob("*binder*"))
    has_ashmem = "ashmem" in misc or Path("/dev/ashmem").exists()
    modprobe_bin = shutil.which("modprobe")
    binder_module = False
    if modprobe_bin:
        r = subprocess.run([modprobe_bin, "-n", "binder_linux"], capture_output=True, text=True)
        binder_module = r.returncode == 0
    return {
        "binderfs": has_binderfs,
        "dev_binders": dev_binders,
        "binder_module_loadable": binder_module,
        "ashmem": has_ashmem,
        "ready": bool(has_binderfs or dev_binders or binder_module),
    }


def detect_oci_runtime() -> dict:
    for name in ("docker", "podman"):
        path = shutil.which(name)
        if not path:
            continue
        r = subprocess.run([path, "info", "--format", "{{.ServerVersion}}"], capture_output=True, text=True, timeout=10)
        if r.returncode == 0:
            return {"runtime": name, "path": path, "version": r.stdout.strip(), "ready": True}
        return {"runtime": name, "path": path, "version": "", "ready": False, "error": r.stderr.strip()[:200]}
    return {"runtime": None, "path": None, "version": "", "ready": False, "error": "neither docker nor podman found"}


def probe_host() -> dict:
    mem_total_mb = 0
    mem_avail_mb = 0
    if Path("/proc/meminfo").is_file():
        for line in Path("/proc/meminfo").read_text().splitlines():
            if line.startswith("MemTotal:"):
                mem_total_mb = int(line.split()[1]) // 1024
            elif line.startswith("MemAvailable:"):
                mem_avail_mb = int(line.split()[1]) // 1024
    cpus = os.cpu_count() or 1
    binder = detect_kernel_binder()
    oci = detect_oci_runtime()
    usable_mb = max(0, mem_total_mb - 512)
    est_280m = usable_mb // 280
    est_350m = usable_mb // 350
    est_frozen_pool = int(est_280m * 1.4)
    hints = []
    if not binder["ready"]:
        hints.append(
            "Host kernel lacks CONFIG_ANDROID_BINDER_IPC / binder_linux. "
            "On Ubuntu/Debian install `linux-modules-extra-$(uname -r)` and run "
            "`sudo modprobe binder_linux devices=\"binder,hwbinder,vndbinder\"`, "
            "or use `bloodx86sim android-vm pool-up --count 6 --profile ultra` (KSM + QMP standby) on this kernel."
        )
    if not oci["ready"]:
        hints.append("Install/start Docker or Podman daemon to launch Redroid shared-kernel containers.")
    return {
        "ok": bool(binder["ready"] and oci["ready"]),
        "kernel": os.uname().release if hasattr(os, "uname") else "",
        "cpus": cpus,
        "mem_total_mb": mem_total_mb,
        "mem_avail_mb": mem_avail_mb,
        "binder": binder,
        "oci": oci,
        "capacity": {
            "per_container_ram_mb": "250-350",
            "max_containers_active_350m": est_350m,
            "max_containers_compact_280m": est_280m,
            "max_containers_cgroup_frozen_pool": est_frozen_pool,
        },
        "hints": hints,
    }


def build_run_args(runtime_bin: str, index: int, image: str, base_port: int,
                   width: int, height: int, dpi: int, fps: int,
                   data_dir: Path, mem_limit_mb: int, gpu_mode: str = "guest") -> list[str]:
    name = f"{CONTAINER_PREFIX}{index}"
    port = base_port + (index - 1)
    vol = data_dir / name
    vol.mkdir(parents=True, exist_ok=True)
    return [
        runtime_bin, "run", "-d",
        "--name", name,
        "--restart", "unless-stopped",
        "--privileged",
        "--memory", f"{mem_limit_mb}m",
        "-v", f"{vol}:/data",
        "-p", f"127.0.0.1:{port}:5555",
        "--label", "bloodx86sim.kind=android-container",
        "--label", f"bloodx86sim.adb_port={port}",
        "--label", f"bloodx86sim.width={width}",
        "--label", f"bloodx86sim.height={height}",
        image,
        f"androidboot.redroid_width={width}",
        f"androidboot.redroid_height={height}",
        f"androidboot.redroid_dpi={dpi}",
        f"androidboot.redroid_fps={fps}",
        f"androidboot.redroid_gpu_mode={gpu_mode}",
        "ro.setupwizard.mode=DISABLED",
    ]


def list_containers(oci_path: str | None = None) -> list[dict]:
    if not oci_path:
        oci = detect_oci_runtime()
        if not oci["ready"]:
            return []
        oci_path = oci["path"]
    r = subprocess.run(
        [oci_path, "ps", "-a", "--filter", "label=bloodx86sim.kind=android-container",
         "--format", "{{.Names}}\t{{.State}}\t{{.Status}}\t{{.Label \"bloodx86sim.adb_port\"}}\t{{.Label \"bloodx86sim.width\"}}\t{{.Label \"bloodx86sim.height\"}}"],
        capture_output=True, text=True, timeout=10,
    )
    if r.returncode != 0:
        return []
    rows = []
    for line in r.stdout.splitlines():
        parts = line.split("\t")
        if len(parts) < 4:
            continue
        port = int(parts[3]) if parts[3].isdigit() else 0
        rows.append({
            "name": parts[0],
            "state": parts[1],
            "status": parts[2],
            "adb_port": port,
            "serial": f"127.0.0.1:{port}" if port else "",
            "width": int(parts[4]) if len(parts) > 4 and parts[4].isdigit() else 360,
            "height": int(parts[5]) if len(parts) > 5 and parts[5].isdigit() else 640,
        })
    return sorted(rows, key=lambda x: x["name"])


def cmd_probe(_args) -> int:
    print(json.dumps(probe_host(), indent=2, ensure_ascii=False))
    return 0


def cmd_up(args) -> int:
    info = probe_host()
    oci_path = info["oci"]["path"] or "docker"
    data_dir = Path(args.data_dir)
    planned = []
    for idx in range(1, args.count + 1):
        cmd = build_run_args(
            oci_path, idx, args.image, args.base_port,
            args.width, args.height, args.dpi, args.fps,
            data_dir, args.mem_mb, args.gpu_mode,
        )
        planned.append({"name": f"{CONTAINER_PREFIX}{idx}", "port": args.base_port + idx - 1, "cmd": cmd})

    if args.dry_run:
        print(json.dumps({"ok": True, "dry_run": True, "host_ready": info["ok"], "planned": planned}, indent=2))
        return 0

    if not info["ok"]:
        print(json.dumps({"ok": False, "error": "host not ready for shared-kernel Android containers", "probe": info}, indent=2, ensure_ascii=False))
        return 2

    started = []
    for idx, item in enumerate(planned, 1):
        subprocess.run([oci_path, "rm", "-f", item["name"]], capture_output=True)
        subprocess.run(item["cmd"], check=True, capture_output=True, text=True)
        state = "running"
        if idx > args.active:
            time.sleep(2.0)
            subprocess.run([oci_path, "pause", item["name"]], check=True, capture_output=True)
            state = "paused"
        started.append({"name": item["name"], "serial": f"127.0.0.1:{item['port']}", "state": state})

    print(json.dumps({"ok": True, "count": len(started), "containers": started}, indent=2))
    return 0


def cmd_list(args) -> int:
    rows = list_containers()
    if args.json:
        print(json.dumps({"containers": rows, "probe": probe_host()}, indent=2, ensure_ascii=False))
    else:
        p = probe_host()
        cap = p["capacity"]
        print(
            f"Shared-Kernel Android Containers: ready={p['ok']} (binder={p['binder']['ready']}, "
            f"oci={p['oci']['runtime']}:{p['oci']['ready']}) | "
            f"est max on {p['mem_total_mb']} MiB: {cap['max_containers_active_350m']}-{cap['max_containers_compact_280m']} active "
            f"/ {cap['max_containers_cgroup_frozen_pool']} cgroup-frozen pool"
        )
        for r in rows:
            print(f"  {r['name']:20s}  {r['state']:10s}  serial={r['serial']:16s}  {r['width']}x{r['height']}")
    return 0


def cmd_action(action: str, name: str) -> int:
    oci = detect_oci_runtime()
    if not oci["ready"]:
        raise RuntimeError(oci.get("error", "container runtime not ready"))
    if action == "rm":
        subprocess.run([oci["path"], "rm", "-f", name], check=True)
    elif action == "resume":
        subprocess.run([oci["path"], "unpause", name], check=True)
    else:
        subprocess.run([oci["path"], action, name], check=True)
    print(json.dumps({"ok": True, "action": action, "name": name}))
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="bloodx86sim android-container",
        description="Shared-kernel Android Container Pool (Redroid/Waydroid density, ~250-350 MiB/instance).",
    )
    parser.add_argument(
        "--data-dir",
        default=str(Path.home() / ".local/share/bloodx86sim/android-containers"),
        help="Persistent /data volume directory per container",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("probe", help="Check host binderfs/OCI kernel readiness and 20-30+ container capacity").set_defaults(func=cmd_probe)

    p_up = sub.add_parser("up", help="Launch N shared-kernel Android containers with cgroup pause pooling")
    p_up.add_argument("--count", type=int, default=4)
    p_up.add_argument("--active", type=int, default=4, help="Keep first N active; pause rest with 0% CPU")
    p_up.add_argument("--image", default=DEFAULT_IMAGE)
    p_up.add_argument("--base-port", type=int, default=DEFAULT_BASE_PORT)
    p_up.add_argument("--width", type=int, default=360)
    p_up.add_argument("--height", type=int, default=640)
    p_up.add_argument("--dpi", type=int, default=160)
    p_up.add_argument("--fps", type=int, default=15)
    p_up.add_argument("--mem-mb", type=int, default=384)
    p_up.add_argument("--gpu-mode", default="guest", choices=("guest", "host", "auto"))
    p_up.add_argument("--dry-run", action="store_true", help="Print docker run commands without executing")
    p_up.set_defaults(func=cmd_up)

    p_ls = sub.add_parser("list", help="List Bloodx86sim Android containers")
    p_ls.add_argument("--json", action="store_true")
    p_ls.set_defaults(func=cmd_list)

    for act in ("pause", "resume", "stop", "start", "rm"):
        p_a = sub.add_parser(act, help=f"{act} an Android container by name")
        p_a.add_argument("name")
        p_a.set_defaults(func=lambda a, _act=act: cmd_action(_act, a.name))

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
