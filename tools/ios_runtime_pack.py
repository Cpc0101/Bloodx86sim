#!/usr/bin/env python3
"""Trim, pack, and share-mount Apple iOS Simulator Runtimes using zstd SquashFS + OverlayFS.

Why this exists:
  Upstream Apple iOS 26/27 Simulator Runtimes unpack to ~30 GB (and require ~45 GB free during
  download+extract). By stripping non-essential runtime assets (extra non-en/zh .lproj locales,
  Siri/TTS voice packs, wallpapers/videos, docs/dSYMs) and packing RuntimeRoot into a single
  read-only zstd SquashFS image, a build host can shrink the runtime to ~6-8 GB and distribute
  one read-only file that all multi-instance iOS devices share via OverlayFS with ~0 extra disk.

Commands:
  ios_runtime_pack.py pack <RUNTIME_ROOT> -o <OUT.sqfs> [--trim] [--level 15] [--dry-run]
  ios_runtime_pack.py mount <IMAGE.sqfs> --data <X86SIM_DATA> [--name <NAME>]
  ios_runtime_pack.py unmount <NAME> --data <X86SIM_DATA>
  ios_runtime_pack.py status --data <X86SIM_DATA>
"""
import argparse
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

KEEP_LOCALES = {
    "Base.lproj", "en.lproj", "en_US.lproj", "en_GB.lproj",
    "zh_CN.lproj", "zh-Hans.lproj", "zh_TW.lproj", "zh-Hant.lproj",
}
TRIM_DIR_PREFIXES = (
    "Library/Wallpaper",
    "System/Library/Desktop Pictures",
    "System/Library/Speech/Voices",
    "System/Library/TTSPlugins",
    "System/Library/Video",
    "usr/share/doc",
    "usr/share/man",
    "usr/include",
)


def detect_runtime_meta(root: Path) -> dict:
    plist = root / "System/Library/CoreServices/SystemVersion.plist"
    meta = {"platform": "ios", "version": "0.0", "build": "unknown", "architecture": "arm64"}
    if plist.is_file():
        try:
            d = plistlib.loads(plist.read_bytes())
            prod = str(d.get("ProductName", "iOS")).lower()
            if "tv" in prod:
                meta["platform"] = "tvos"
            elif "watch" in prod:
                meta["platform"] = "watchos"
            elif "xr" in prod or "vision" in prod:
                meta["platform"] = "xros"
            else:
                meta["platform"] = "ios"
            meta["version"] = str(d.get("ProductVersion") or "0.0")
            meta["build"] = str(d.get("ProductBuildVersion") or "unknown")
        except Exception:
            pass
    meta["name"] = f"{meta['platform']}-{meta['version']}-{meta['build']}-arm64"
    return meta


def collect_trim_excludes(root: Path) -> tuple[list[str], int, int]:
    """Returns (relative_exclude_paths, total_bytes, trimmed_bytes)."""
    excludes = []
    total_bytes = 0
    trimmed_bytes = 0
    root_resolved = root.resolve()

    def dir_size(p: Path) -> int:
        s = 0
        for dp, _, fns in os.walk(p, followlinks=False):
            for fn in fns:
                fp = Path(dp) / fn
                try:
                    st = fp.lstat()
                    if not fp.is_symlink():
                        s += st.st_size
                except OSError:
                    pass
        return s

    for dirpath, dirnames, filenames in os.walk(root_resolved, topdown=True, followlinks=False):
        cur = Path(dirpath)
        rel_cur = cur.relative_to(root_resolved)
        rel_str = "" if str(rel_cur) == "." else rel_cur.as_posix()

        # Check files in current directory
        for fn in filenames:
            fp = cur / fn
            try:
                st = fp.lstat()
                if not fp.is_symlink():
                    total_bytes += st.st_size
            except OSError:
                pass

        # Prune trimmable subdirectories in-place so we don't descend into them
        keep_dirs = []
        for dn in dirnames:
            sub = cur / dn
            sub_rel = f"{rel_str}/{dn}" if rel_str else dn
            should_trim = False
            if dn.endswith(".lproj") and dn not in KEEP_LOCALES:
                should_trim = True
            elif dn.endswith(".dSYM"):
                should_trim = True
            elif any(sub_rel == pref or sub_rel.startswith(pref + "/") for pref in TRIM_DIR_PREFIXES):
                should_trim = True

            if should_trim:
                sz = dir_size(sub)
                total_bytes += sz
                trimmed_bytes += sz
                excludes.append(sub_rel)
            else:
                keep_dirs.append(dn)
        dirnames[:] = keep_dirs

    return excludes, total_bytes, trimmed_bytes


def cmd_pack(args) -> dict:
    src = Path(args.runtime_root).resolve()
    if not src.is_dir():
        raise ValueError(f"RuntimeRoot directory not found: {src}")
    meta = detect_runtime_meta(src)
    excludes, total_bytes, trimmed_bytes = collect_trim_excludes(src) if args.trim else ([], 0, 0)
    if not args.trim:
        for dp, _, fns in os.walk(src, followlinks=False):
            for fn in fns:
                fp = Path(dp) / fn
                try:
                    if not fp.is_symlink():
                        total_bytes += fp.lstat().st_size
                except OSError:
                    pass

    out = Path(args.output).resolve()
    result = {
        "ok": True,
        "action": "pack",
        "meta": meta,
        "source": str(src),
        "output": str(out),
        "trimmed": bool(args.trim),
        "excluded_entries": len(excludes),
        "original_bytes": total_bytes,
        "trimmed_bytes": trimmed_bytes,
        "remaining_input_bytes": max(0, total_bytes - trimmed_bytes),
    }
    if args.dry_run:
        result["dry_run"] = True
        return result

    mksq = shutil.which("mksquashfs")
    if not mksq:
        raise RuntimeError("mksquashfs not installed (install package: squashfs-tools)")

    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile("w", prefix="bx-sqfs-excl-", suffix=".txt", delete=False) as ef:
        excl_path = Path(ef.name)
        for item in excludes:
            ef.write(item + "\n")
    try:
        tmp_out = out.with_suffix(out.suffix + ".tmp")
        tmp_out.unlink(missing_ok=True)
        cmd = [
            mksq, str(src), str(tmp_out),
            "-comp", args.comp,
            "-b", "1M",
            "-noappend",
            "-no-progress",
        ]
        if args.comp == "zstd":
            cmd.extend(["-Xcompression-level", str(args.level)])
        if excludes:
            cmd.extend(["-ef", str(excl_path)])
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            tmp_out.unlink(missing_ok=True)
            raise RuntimeError(f"mksquashfs failed ({proc.returncode}): {(proc.stderr or proc.stdout).strip()}")
        tmp_out.replace(out)
    finally:
        excl_path.unlink(missing_ok=True)

    packed_bytes = out.stat().st_size
    result["packed_bytes"] = packed_bytes
    result["compression_ratio"] = round(total_bytes / packed_bytes, 2) if packed_bytes else 0.0
    sidecar = out.with_suffix(out.suffix + ".json")
    sidecar.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return result


def is_mounted(path: Path) -> bool:
    try:
        target = str(path.resolve())
        for line in Path("/proc/mounts").read_text().splitlines():
            parts = line.split()
            if len(parts) >= 2 and parts[1] == target:
                return True
    except Exception:
        pass
    return False


def _run_mount(cmd: list[str]):
    if os.geteuid() != 0 and shutil.which("sudo"):
        cmd = ["sudo", "-n", *cmd]
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError((p.stderr or p.stdout or f"mount failed ({p.returncode})").strip())


def cmd_mount(args) -> dict:
    image = Path(args.image).resolve()
    if not image.is_file():
        raise ValueError(f"SquashFS image not found: {image}")
    sidecar = image.with_suffix(image.suffix + ".json")
    name = args.name
    if not name and sidecar.is_file():
        try:
            name = json.loads(sidecar.read_text()).get("meta", {}).get("name")
        except Exception:
            pass
    if not name:
        name = image.stem
    data_dir = Path(args.data).resolve()
    runtimes_dir = data_dir / "runtimes"
    runtimes_dir.mkdir(parents=True, exist_ok=True)

    ro_dir = runtimes_dir / f".sqfs-{name}-ro"
    ov_dir = runtimes_dir / f".sqfs-{name}-ov"
    upper_dir = ov_dir / "upper"
    work_dir = ov_dir / "work"
    stage = runtimes_dir / name
    resources = stage / "extracted/Library/Developer/CoreSimulator/Profiles/Runtimes" / f"{name}.simruntime/Contents/Resources"
    mount_root = resources / "RuntimeRoot"

    for d in (ro_dir, upper_dir, work_dir, mount_root):
        d.mkdir(parents=True, exist_ok=True)

    # 1. Mount SquashFS read-only (kernel loop mount preferred; fallback to squashfuse)
    if not is_mounted(ro_dir):
        if shutil.which("squashfuse") and os.geteuid() != 0:
            try:
                _run_mount(["mount", "-t", "squashfs", "-o", "loop,ro", str(image), str(ro_dir)])
            except Exception:
                subprocess.run(["squashfuse", "-o", "ro", str(image), str(ro_dir)], check=True)
        else:
            _run_mount(["mount", "-t", "squashfs", "-o", "loop,ro", str(image), str(ro_dir)])

    # 2. Mount OverlayFS writable delta layer on top of shared read-only SquashFS
    if not is_mounted(mount_root):
        _run_mount([
            "mount", "-t", "overlay", "overlay",
            "-o", f"lowerdir={ro_dir},upperdir={upper_dir},workdir={work_dir}",
            str(mount_root),
        ])

    # 3. Create standard x86Sim RuntimeRoot symlink
    link = stage / "RuntimeRoot"
    if not link.exists() and not link.is_symlink():
        link.symlink_to(mount_root.relative_to(stage))

    return {
        "ok": True,
        "action": "mount",
        "name": name,
        "image": str(image),
        "image_bytes": image.stat().st_size,
        "ro_mount": str(ro_dir),
        "runtime_root": str(mount_root),
    }


def cmd_unmount(args) -> dict:
    data_dir = Path(args.data).resolve()
    runtimes_dir = data_dir / "runtimes"
    name = args.name
    ro_dir = runtimes_dir / f".sqfs-{name}-ro"
    mount_root = runtimes_dir / name / "extracted/Library/Developer/CoreSimulator/Profiles/Runtimes" / f"{name}.simruntime/Contents/Resources/RuntimeRoot"
    unmounted = []
    for p in (mount_root, ro_dir):
        if p.exists() and is_mounted(p):
            _run_mount(["umount", str(p)])
            unmounted.append(str(p))
    return {"ok": True, "action": "unmount", "name": name, "unmounted": unmounted}


def cmd_status(args) -> dict:
    data_dir = Path(args.data).resolve()
    runtimes_dir = data_dir / "runtimes"
    images = []
    mounted = []
    if runtimes_dir.is_dir():
        for sq in sorted(runtimes_dir.glob("*.sqfs")):
            info = {"name": sq.stem, "path": str(sq), "size_bytes": sq.stat().st_size}
            sc = sq.with_suffix(sq.suffix + ".json")
            if sc.is_file():
                try:
                    info["manifest"] = json.loads(sc.read_text())
                except Exception:
                    pass
            images.append(info)
        for p in sorted(runtimes_dir.glob(".sqfs-*-ro")):
            nm = p.name[len(".sqfs-"):-len("-ro")]
            mounted.append({"name": nm, "ro_mounted": is_mounted(p), "ro_path": str(p)})
    return {
        "ok": True,
        "data_dir": str(data_dir),
        "mksquashfs": bool(shutil.which("mksquashfs")),
        "squashfuse": bool(shutil.which("squashfuse")),
        "kernel_squashfs": "squashfs" in Path("/proc/filesystems").read_text(),
        "kernel_overlayfs": "overlay" in Path("/proc/filesystems").read_text(),
        "images": images,
        "mounted": mounted,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_pack = sub.add_parser("pack", help="Trim and pack an extracted RuntimeRoot into a zstd SquashFS image")
    p_pack.add_argument("runtime_root", help="Path to extracted Apple Simulator RuntimeRoot")
    p_pack.add_argument("-o", "--output", required=True, help="Output .sqfs path")
    p_pack.add_argument("--trim", action="store_true", help="Strip non-en/zh locales, voices, wallpapers, docs, dSYMs")
    p_pack.add_argument("--comp", default="zstd", choices=("zstd", "gzip", "lz4", "xz"))
    p_pack.add_argument("--level", type=int, default=15, help="zstd compression level (1..22)")
    p_pack.add_argument("--dry-run", action="store_true", help="Estimate savings without writing .sqfs")

    p_mnt = sub.add_parser("mount", help="Read-only mount a .sqfs runtime + OverlayFS into X86SIM_DATA/runtimes")
    p_mnt.add_argument("image", help="Path to .sqfs runtime image")
    p_mnt.add_argument("--data", default=os.getenv("X86SIM_DATA") or str(Path.home() / ".local/share/x86sim"))
    p_mnt.add_argument("--name", default="", help="Override runtime folder name")

    p_umnt = sub.add_parser("unmount", help="Unmount a mounted SquashFS+OverlayFS runtime")
    p_umnt.add_argument("name", help="Runtime folder name")
    p_umnt.add_argument("--data", default=os.getenv("X86SIM_DATA") or str(Path.home() / ".local/share/x86sim"))

    p_st = sub.add_parser("status", help="Inspect SquashFS/OverlayFS readiness and mounted runtime images")
    p_st.add_argument("--data", default=os.getenv("X86SIM_DATA") or str(Path.home() / ".local/share/x86sim"))

    args = parser.parse_args()
    try:
        if args.cmd == "pack":
            res = cmd_pack(args)
        elif args.cmd == "mount":
            res = cmd_mount(args)
        elif args.cmd == "unmount":
            res = cmd_unmount(args)
        else:
            res = cmd_status(args)
        print(json.dumps(res, indent=2, ensure_ascii=False))
    except Exception as e:
        print(json.dumps({"ok": False, "error": str(e)}, ensure_ascii=False), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
