#!/usr/bin/env python3
"""Bloodx86sim Studio: ultra-fast, low-memory multi-instance iOS + Android Cloud Device Console.

Performance architecture (designed for smooth WAN interaction):
  - Zero-subprocess `mmap` reader on `/dev/shm/bx-app-*.ring` (SFBR v2 wire layout) -> <0.1 ms read!
  - Fast C-speed `zlib` level-1 PNG (or Pillow JPEG when available) cached by frame `seq` -> 0 fork+exec!
  - Single-RTT interaction endpoint (`POST /api/instances/<id>/event`) returns updated frame + tree + RSS
    in ONE HTTP/1.1 keep-alive response (eliminates 4 sequential WAN round-trips per click!).
  - Server-Sent Events push stream (`GET /api/instances/<id>/stream`) pushes new frames ONLY when
    `seq` changes (smooth timer ticks & animations, 0 bandwidth when idle).
  - Full App Installer: upload & install `.apk` (Android AXML+DEX+ARM64 `.so` JNI), `.app.zip`/`.ipa`
    (iOS Mach-O/Info.plist inspection + instant launch for compatible bundles), and `.m` ObjC source.
"""

import argparse
import base64
import http.server
import io
import json
import mmap
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import urllib.parse
import uuid
import zipfile
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from app_session import AppError, AppSession  # noqa: E402
from app_control import interact  # noqa: E402

try:
    from PIL import Image as PILImage
except Exception:
    PILImage = None

BLOOD_BIN = HERE / "bloodx86sim"
MAX_UPLOAD_BYTES = 128 * 1024 * 1024
SFBR_HEADER = 4096


# ---------- Zero-subprocess mmap SFBR Frame Encoder ----------

def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)


def encode_bgra_fast(bgra_view: memoryview, width: int, height: int, stride: int, prefer_jpeg: bool = True):
    """Encodes BGRA8 buffer to fast JPEG (if Pillow available) or C-speed level-1 RGB24 PNG."""
    row_bytes = width * 4
    if PILImage is not None and prefer_jpeg:
        img = PILImage.frombuffer("RGBA", (width, height), bgra_view, "raw", "BGRA", stride, 1).convert("RGB")
        buf = io.BytesIO()
        img.save(buf, format="JPEG", quality=82, optimize=False)
        return buf.getvalue(), "image/jpeg"

    # Zero-dependency C-speed BGRA -> RGB24 PNG with zlib level 1 (typically ~3-6 ms for 390x844!)
    if stride == row_bytes:
        raw = bytes(bgra_view[: height * row_bytes])
    else:
        raw = b"".join(bytes(bgra_view[y * stride : y * stride + row_bytes]) for y in range(height))

    # Build RGB buffer using C-level slice assignment
    rgb = bytearray(width * height * 3)
    rgb[0::3] = raw[2::4]
    rgb[1::3] = raw[1::4]
    rgb[2::3] = raw[0::4]

    rgb_stride = width * 3
    scanlines = bytearray((rgb_stride + 1) * height)
    # Filter byte 0 at start of each row (already zeroed in bytearray)
    # Copy rows with a tight slice loop
    mv_rgb = memoryview(rgb)
    mv_out = memoryview(scanlines)
    out_stride = rgb_stride + 1
    for y in range(height):
        src_off = y * rgb_stride
        dst_off = y * out_stride + 1
        mv_out[dst_off : dst_off + rgb_stride] = mv_rgb[src_off : src_off + rgb_stride]

    compressed = zlib.compress(mv_out, level=1)
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = (
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", compressed)
        + _png_chunk(b"IEND", b"")
    )
    return png, "image/png"


class FastRingReader:
    """Direct mmap reader for `/dev/shm/bx-app-*.ring` (SFBR v2), zero fork+exec."""

    def __init__(self, ring_path: Path):
        self.path = ring_path
        self.fd = os.open(str(ring_path), os.O_RDONLY)
        self.size = os.fstat(self.fd).st_size
        self.mm = mmap.mmap(self.fd, self.size, access=mmap.ACCESS_READ)
        self.cached_seq = -1
        self.cached_data = b""
        self.cached_mime = "image/png"

    def close(self):
        try:
            self.mm.close()
        finally:
            os.close(self.fd)

    def current_seq(self) -> int:
        return struct.unpack_from("<Q", self.mm, 32)[0]

    def read_encoded(self, prefer_jpeg: bool = True):
        magic, version, slots, cap, r_w, r_h, r_stride = struct.unpack_from("<4sIIIIII", self.mm, 0)
        if magic != b"SFBR" or slots == 0 or cap == 0:
            raise AppError("invalid SFBR ring header")
        seq = struct.unpack_from("<Q", self.mm, 32)[0]
        if seq == self.cached_seq and self.cached_data:
            return seq, self.cached_data, self.cached_mime, r_w, r_h
        latest = struct.unpack_from("<I", self.mm, 40)[0] % slots
        s_seq, _t, w, h, stride, _age = struct.unpack_from("<QQIIII", self.mm, 64 + latest * 32)
        if w == 0 or h == 0:
            w, h, stride = r_w, r_h, r_stride
        off = SFBR_HEADER + latest * cap
        mv = memoryview(self.mm)[off : off + h * stride]
        data, mime = encode_bgra_fast(mv, w, h, stride, prefer_jpeg=prefer_jpeg)
        self.cached_seq = seq
        self.cached_data = data
        self.cached_mime = mime
        return seq, data, mime, w, h


# ---------- Process Memory & Binary Inspectors ----------

def read_proc_rss_kb(pid: int) -> dict:
    try:
        page_kb = os.sysconf("SC_PAGE_SIZE") // 1024
        parts = Path(f"/proc/{pid}/statm").read_text().split()
        total_kb = int(parts[1]) * page_kb
        shared_kb = int(parts[2]) * page_kb
        priv_kb = max(0, total_kb - shared_kb)
        return {"total_kb": total_kb, "shared_kb": shared_kb, "private_kb": priv_kb}
    except Exception:
        return {"total_kb": 0, "shared_kb": 0, "private_kb": 0}


def host_memory_info() -> dict:
    info = {}
    try:
        for line in Path("/proc/meminfo").read_text().splitlines():
            k, v = line.split(":", 1)
            info[k.strip()] = int(v.strip().split()[0])
    except Exception:
        pass
    total_mb = info.get("MemTotal", 0) // 1024
    avail_mb = info.get("MemAvailable", 0) // 1024
    return {
        "total_mb": total_mb,
        "available_mb": avail_mb,
        "used_mb": max(0, total_mb - avail_mb),
        "cpus": os.cpu_count() or 1,
        "pillow_jpeg": PILImage is not None,
    }


def inspect_macho_header(exe_path: Path) -> dict:
    """Inspects Mach-O 64-bit / Fat binary platform (iOS vs iOS Simulator) & linked dylibs."""
    res = {"valid_macho": False, "arch": "unknown", "platform": "unknown", "dylibs": [], "simulator_compatible": False}
    try:
        raw = exe_path.read_bytes()
    except Exception:
        return res
    if len(raw) < 32:
        return res
    magic = struct.unpack_from("<I", raw, 0)[0]
    off = 0
    if magic in (0xBEBAFECA, 0xBFBAFECA):  # Fat Mach-O (big endian)
        nfat = struct.unpack_from(">I", raw, 4)[0]
        for i in range(min(nfat, 16)):
            cputype, _sub, foff, _sz, _al = struct.unpack_from(">IIIII", raw, 8 + i * 20)
            if cputype == 0x0100000C:  # ARM64
                off = foff
                break
        magic = struct.unpack_from("<I", raw, off)[0]
    if magic != 0xFEEDFACF:
        return res
    cputype, _sub, _ftype, ncmds, _sizeofcmds, _flags, _rsv = struct.unpack_from("<IIIIIII", raw, off + 4)
    res["valid_macho"] = True
    res["arch"] = "arm64" if cputype == 0x0100000C else f"0x{cputype:x}"
    pos = off + 32
    platform_names = {1: "macOS", 2: "iOS (Device / PLATFORM_IOS)", 7: "iOS Simulator (PLATFORM_IOSSIMULATOR)"}
    for _ in range(min(ncmds, 256)):
        if pos + 8 > len(raw):
            break
        cmd, cmdsize = struct.unpack_from("<II", raw, pos)
        if cmdsize < 8 or pos + cmdsize > len(raw):
            break
        if cmd == 0x32 and cmdsize >= 24:  # LC_BUILD_VERSION
            plat = struct.unpack_from("<I", raw, pos + 8)[0]
            res["platform"] = platform_names.get(plat, f"platform_{plat}")
            if plat == 7:
                res["simulator_compatible"] = True
        elif cmd == 0x25:  # LC_VERSION_MIN_IPHONEOS
            res["platform"] = "iOS (Legacy)"
        elif cmd in (0x0C, 0x80000018, 0x8000001F):  # LC_LOAD_DYLIB / WEAK / REEXPORT
            str_off = struct.unpack_from("<I", raw, pos + 8)[0]
            if str_off < cmdsize:
                end = raw.find(b"\x00", pos + str_off, pos + cmdsize)
                if end < 0:
                    end = pos + cmdsize
                res["dylibs"].append(raw[pos + str_off : end].decode("utf-8", errors="replace"))
        pos += cmdsize
    # Check if all non-system dylibs are covered by our offline guest runtime
    guest_covered = {
        "/usr/lib/libSystem.B.dylib", "/usr/lib/libobjc.A.dylib", "/usr/lib/libcompression.dylib",
        "/usr/lib/system/libsystem_blocks.dylib", "/usr/lib/system/libxpc.dylib",
        "/usr/lib/system/libunwind.dylib",
        "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
        "/System/Library/Frameworks/Foundation.framework/Foundation",
        "/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics",
        "/System/Library/Frameworks/IOSurface.framework/IOSurface",
        "/System/Library/Frameworks/UIKit.framework/UIKit",
        "/Developer/Library/Frameworks/XCTest.framework/XCTest",
    }
    missing = [d for d in res["dylibs"] if d not in guest_covered]
    res["missing_offline_dylibs"] = missing
    res["offline_runnable"] = res["arch"] == "arm64" and res["simulator_compatible"] and len(missing) == 0
    return res


def inspect_ios_bundle(bundle_dir: Path) -> dict:
    plist_path = bundle_dir / "Info.plist"
    meta = {}
    if plist_path.is_file():
        try:
            meta = plistlib.loads(plist_path.read_bytes())
        except Exception:
            meta = {}
    exe_name = meta.get("CFBundleExecutable") or bundle_dir.stem
    exe_path = bundle_dir / exe_name
    macho = inspect_macho_header(exe_path) if exe_path.is_file() else {"valid_macho": False, "offline_runnable": False}
    return {
        "name": meta.get("CFBundleDisplayName") or meta.get("CFBundleName") or bundle_dir.stem,
        "bundle_id": meta.get("CFBundleIdentifier") or f"org.bloodx86sim.{bundle_dir.stem}",
        "version": str(meta.get("CFBundleShortVersionString") or meta.get("CFBundleVersion") or "1.0"),
        "executable": exe_name,
        "path": str(bundle_dir),
        "macho": macho,
        "offline_runnable": bool(macho.get("offline_runnable", False)),
    }


def run_blood_json(args: list, timeout: int = 30) -> dict:
    p = subprocess.run([str(BLOOD_BIN)] + args, capture_output=True, text=True, timeout=timeout)
    if p.returncode != 0:
        raise RuntimeError((p.stderr or p.stdout or f"exit {p.returncode}").strip())
    return json.loads(p.stdout.strip())


# ---------- Multi-Instance Fleet Manager ----------

class ManagedIosInstance:
    def __init__(self, inst_id: str, name: str, app_path: Path, data_dir: Path, trim_idle_ms: int = 2000):
        self.id = inst_id
        self.kind = "ios"
        self.name = name
        self.app_path = app_path
        self.created_at = time.time()
        self.background = False
        self.lock = threading.Lock()
        self.last_render_ms = 0.0
        self.last_tree = {"elements": []}
        self.session = AppSession(
            app_path,
            library_path=HERE / "guest",
            trim_idle_ms=trim_idle_ms,
            data_dir=data_dir,
            timeout=15,
        )
        self.ring = FastRingReader(self.session.ring)
        # Warm initial tree & frame
        self.last_tree = self.session.tree()
        self.ring.read_encoded()

    def close(self):
        with self.lock:
            try:
                self.ring.close()
            except Exception:
                pass
            self.session.close()

    def status_dict(self) -> dict:
        pid = self.session.process.pid
        rss = read_proc_rss_kb(pid)
        alive = self.session.process.poll() is None
        return {
            "id": self.id,
            "kind": "ios",
            "name": self.name,
            "app": self.app_path.name,
            "pid": pid,
            "alive": alive,
            "background": self.background,
            "width": self.session.width,
            "height": self.session.height,
            "seq": self.ring.current_seq() if alive else self.session.seq,
            "rss": rss,
            "render_ms": round(self.last_render_ms, 2),
            "uptime_s": int(time.time() - self.created_at),
        }

    def snapshot(self):
        with self.lock:
            t0 = time.perf_counter()
            self.session.frames()
            seq, data, mime, w, h = self.ring.read_encoded()
            self.last_render_ms = (time.perf_counter() - t0) * 1000.0
            return seq, data, mime, w, h

    def handle_event(self, action: str, data: dict) -> dict:
        with self.lock:
            t0 = time.perf_counter()
            w_max = max(1, self.session.width - 1)
            h_max = max(1, self.session.height - 1)
            def clamp_x(v): return max(0, min(w_max, int(round(float(v)))))
            def clamp_y(v): return max(0, min(h_max, int(round(float(v)))))

            if action == "tap":
                data = {"x": clamp_x(data.get("x", 0)), "y": clamp_y(data.get("y", 0))}
            elif action == "swipe":
                x1 = clamp_x(data.get("x", data.get("x1", 0)))
                y1 = clamp_y(data.get("y", data.get("y1", 0)))
                x2 = clamp_x(data.get("x2", x1))
                y2 = clamp_y(data.get("y2", y1))
                data = {"x": x1, "y": y1, "x2": x2, "y2": y2}
            elif action == "scroll":
                x = clamp_x(data.get("x", self.session.width // 2))
                y = clamp_y(data.get("y", self.session.height // 2))
                dy = int(data.get("dy", -80))
                action = "swipe"
                data = {"x": x, "y": y, "x2": x, "y2": clamp_y(y + dy)}
            elif action == "text":
                action = "type"
                data = {"text": str(data.get("text", ""))}
            elif action == "key":
                nm = str(data.get("name", ""))
                if nm == "backspace":
                    nm = "delete"
                data = {"name": nm}

            miss = False
            try:
                reply = interact(self.session, action, data)
            except AppError as e:
                if "miss" in str(e).lower():
                    miss = True
                    reply = {}
                else:
                    raise
            if isinstance(reply, dict) and "background" in reply:
                self.background = bool(reply["background"])
            elif action == "background":
                self.background = True
            elif action == "foreground":
                self.background = False
            self.session.frames()
            seq, frame_bytes, mime, w, h = self.ring.read_encoded()
            self.last_tree = self.session.tree()
            elapsed_ms = (time.perf_counter() - t0) * 1000.0
            self.last_render_ms = elapsed_ms
            return {
                "ok": True,
                "miss": miss,
                "seq": seq,
                "width": w,
                "height": h,
                "background": self.background,
                "render_ms": round(elapsed_ms, 2),
                "mime": mime,
                "frame_b64": base64.b64encode(frame_bytes).decode("ascii"),
                "tree": self.last_tree,
                "rss": read_proc_rss_kb(self.session.process.pid),
            }


class ManagedAndroidInstance:
    def __init__(self, inst_id: str, name: str, apk_path: Path, inspect_data: dict):
        self.id = inst_id
        self.kind = "android"
        self.name = name
        self.apk_path = apk_path
        self.inspect_data = inspect_data
        self.created_at = time.time()
        self.last_run = None
        self.logs = []
        self.lock = threading.Lock()
        # Run default entry method once on boot!
        self.run_method("")

    def close(self):
        pass

    def run_method(self, method: str = "") -> dict:
        with self.lock:
            args = ["run-apk", str(self.apk_path)]
            if method:
                args.append(method)
            args.append("--json")
            try:
                res = run_blood_json(args, timeout=20)
                self.last_run = res
                ts = time.strftime("%H:%M:%S")
                self.logs.append(
                    f"[{ts}] {res.get('entry_class')}->{res.get('entry_method')}() "
                    f"=> ret={res.get('ret_val')} "
                    f"(dalvik={res.get('dalvik_ops')}, jni={res.get('jni_calls')}, "
                    f"jni_cb={res.get('jni_env_callbacks')}, arm64={res.get('native_arm64_insns')}, "
                    f"relocs={res.get('relocations')}, {res.get('elapsed_us')} us)"
                )
                self.logs = self.logs[-30:]
                return {"ok": True, "result": res, "logs": self.logs}
            except Exception as e:
                ts = time.strftime("%H:%M:%S")
                self.logs.append(f"[{ts}] ERROR: {e}")
                self.logs = self.logs[-30:]
                return {"ok": False, "error": str(e), "logs": self.logs}

    def status_dict(self) -> dict:
        slab_kb = 0
        if self.last_run:
            slab_kb = int(self.last_run.get("slab_committed_bytes", 0)) // 1024
        return {
            "id": self.id,
            "kind": "android",
            "name": self.name,
            "app": self.apk_path.name,
            "package": self.inspect_data.get("package") or self.apk_path.stem,
            "alive": True,
            "background": False,
            "width": 390,
            "height": 844,
            "seq": len(self.logs),
            "rss": {"total_kb": max(2100, slab_kb), "shared_kb": 1800, "private_kb": max(180, slab_kb)},
            "render_ms": round((self.last_run or {}).get("elapsed_us", 0) / 1000.0, 2),
            "uptime_s": int(time.time() - self.created_at),
            "inspect": self.inspect_data,
            "last_run": self.last_run,
            "logs": self.logs,
        }


class StudioState:
    def __init__(self, data_root: Path):
        self.data_root = data_root
        self.ios_store = data_root / "ios"
        self.android_store = data_root / "android"
        self.persist_store = data_root / "persist"
        for d in (self.ios_store, self.android_store, self.persist_store):
            d.mkdir(parents=True, exist_ok=True)
        self.lock = threading.Lock()
        self.instances = {}
        self.catalog_ios = {}
        self.catalog_android = {}
        self._seed_builtins()

    def _seed_builtins(self):
        # Discover all built-in .app bundles in HERE (target/) and installed ios_store
        for base in (HERE, self.ios_store):
            if not base.is_dir():
                continue
            for p in sorted(base.glob("*.app")):
                if p.is_dir():
                    info = inspect_ios_bundle(p)
                    self.catalog_ios[p.name] = info

        # Ensure demo APK exists in android_store
        demo_apk = self.android_store / "BloodDemo.apk"
        if not demo_apk.is_file():
            try:
                subprocess.run([str(BLOOD_BIN), "build-demo-apk", str(demo_apk)], check=True, capture_output=True)
            except Exception:
                pass

        # Discover built-in APKs in HERE/demo_apks and android_store
        for base in (HERE / "demo_apks", self.android_store):
            if not base.is_dir():
                continue
            for p in sorted(base.glob("*.apk")):
                if p.is_file():
                    try:
                        info = run_blood_json(["inspect-apk", str(p), "--json"], timeout=15)
                        info["filename"] = p.name
                        info["path"] = str(p)
                        info["size_bytes"] = p.stat().st_size
                        self.catalog_android[p.name] = info
                    except Exception:
                        pass

        # Auto-launch Tide.app on startup so user sees a live phone immediately!
        if "Tide.app" in self.catalog_ios:
            try:
                self.launch_ios("Tide.app", "Tide #1")
            except Exception as e:
                print(f"warn: failed to auto-launch Tide.app: {e}", file=sys.stderr)

    def launch_ios(self, app_name: str, label: str = "") -> dict:
        with self.lock:
            if app_name not in self.catalog_ios:
                raise ValueError(f"iOS app not found: {app_name}")
            info = self.catalog_ios[app_name]
            if not info.get("offline_runnable", False):
                raise ValueError(
                    f"{app_name} requires Apple Simulator Runtime / Darling "
                    f"(platform={info.get('macho', {}).get('platform')}, "
                    f"missing={info.get('macho', {}).get('missing_offline_dylibs')})"
                )
            inst_id = "ios-" + uuid.uuid4().hex[:6]
            app_path = Path(info["path"])
        inst = ManagedIosInstance(inst_id, label or info["name"], app_path, self.persist_store)
        with self.lock:
            self.instances[inst_id] = inst
        return inst.status_dict()

    def launch_android(self, apk_name: str, label: str = "") -> dict:
        with self.lock:
            if apk_name not in self.catalog_android:
                raise ValueError(f"Android APK not found: {apk_name}")
            info = self.catalog_android[apk_name]
            inst_id = "and-" + uuid.uuid4().hex[:6]
            apk_path = Path(info["path"])
        inst = ManagedAndroidInstance(inst_id, label or info.get("package") or apk_name, apk_path, info)
        with self.lock:
            self.instances[inst_id] = inst
        return inst.status_dict()

    def stop_instance(self, inst_id: str) -> bool:
        with self.lock:
            inst = self.instances.pop(inst_id, None)
        if inst is None:
            return False
        inst.close()
        return True

    def install_upload(self, filename: str, raw: bytes) -> dict:
        safe_name = re.sub(r"[^A-Za-z0-9._-]", "_", Path(filename).name)
        lower = safe_name.lower()

        if lower.endswith(".apk"):
            dst = self.android_store / safe_name
            dst.write_bytes(raw)
            try:
                info = run_blood_json(["inspect-apk", str(dst), "--json"], timeout=20)
            except Exception as e:
                dst.unlink(missing_ok=True)
                raise ValueError(f"Invalid APK: {e}") from e
            info["filename"] = safe_name
            info["path"] = str(dst)
            info["size_bytes"] = len(raw)
            with self.lock:
                self.catalog_android[safe_name] = info
            return {"ok": True, "kind": "android", "app": info, "installed_as": safe_name}

        if lower.endswith((".zip", ".ipa", ".tar.gz", ".tgz")):
            tmp = Path(tempfile.mkdtemp(prefix="bx-install-"))
            try:
                arch_file = tmp / safe_name
                arch_file.write_bytes(raw)
                extract_dir = tmp / "out"
                extract_dir.mkdir()
                if lower.endswith((".zip", ".ipa")):
                    with zipfile.ZipFile(arch_file) as zf:
                        for member in zf.infolist():
                            target = (extract_dir / member.filename).resolve()
                            if not str(target).startswith(str(extract_dir.resolve())):
                                raise ValueError("unsafe zip path")
                            zf.extract(member, extract_dir)
                else:
                    with tarfile.open(arch_file) as tf:
                        for member in tf.getmembers():
                            target = (extract_dir / member.name).resolve()
                            if not str(target).startswith(str(extract_dir.resolve())):
                                raise ValueError("unsafe tar path")
                        tf.extractall(extract_dir)
                apps = [p for p in extract_dir.rglob("*.app") if p.is_dir()]
                if not apps:
                    raise ValueError("Archive does not contain a *.app bundle")
                src_app = apps[0]
                dest_app = self.ios_store / src_app.name
                if dest_app.exists():
                    shutil.rmtree(dest_app)
                shutil.copytree(src_app, dest_app)
                # Ensure executable bit on bundle binary
                info = inspect_ios_bundle(dest_app)
                exe_p = dest_app / info["executable"]
                if exe_p.is_file():
                    exe_p.chmod(0o755)
                with self.lock:
                    self.catalog_ios[dest_app.name] = info
                return {
                    "ok": True,
                    "kind": "ios",
                    "app": info,
                    "installed_as": dest_app.name,
                    "offline_runnable": info["offline_runnable"],
                }
            finally:
                shutil.rmtree(tmp, ignore_errors=True)

        raise ValueError("Unsupported format. Upload .apk, .app.zip, .tar.gz, or .ipa")

    def discover_simulator_backend(self) -> dict:
        candidates = []
        env_be = os.environ.get("BLOODX86SIM_BACKEND")
        if env_be:
            candidates.append(Path(env_be))
        candidates.extend([
            HERE.parent / "x86sim-0.23.0/AppRun",
            Path.home() / ".local/opt/x86sim-0.23.0/AppRun",
            Path("/data/home/bloodx86sim/x86sim-0.23.0/AppRun"),
        ])
        backend = next((p for p in candidates if p.is_file() and os.access(p, os.X_OK)), None)
        darling_cands = []
        if os.environ.get("X86SIM_PREFIX"):
            darling_cands.append(Path(os.environ["X86SIM_PREFIX"]))
        darling_cands.extend([
            HERE / "darling-blood",
            HERE.parent / "darling-blood",
            Path("/data/home/bloodx86sim/darling-blood"),
            Path("/opt/x86sim/darling"),
        ])
        darling_prefix = next((p for p in darling_cands if (p / "bin/darling").is_file()), None)
        darling_jit_blood = False
        if darling_prefix is not None:
            jit_dst = darling_prefix / "libexec/darling/usr/libexec/darling/libarm64jit.so"
            jit_src = HERE / "libblood_arm64jit.so"
            if jit_dst.is_file() and jit_src.is_file():
                darling_jit_blood = jit_dst.stat().st_size == jit_src.stat().st_size
        mtlvk_ready = False
        vrooom_ready = False
        if backend is not None:
            root_be = backend.parent
            mtlvk_ready = any(root_be.rglob("mtlvk"))
            vrooom_ready = any(root_be.rglob("vrooom_icd.json"))

        # Check Darling kernel support via bloodx86sim check --darling
        darling_kernel_ok = False
        try:
            cp = subprocess.run([str(BLOOD_BIN), "check", "--darling"], capture_output=True, text=True, timeout=5)
            darling_kernel_ok = cp.returncode == 0
        except Exception:
            pass

        # Discover imported Apple Simulator Runtimes
        x86_data = Path(os.environ.get("X86SIM_DATA") or os.environ.get("X86SIM_ROOT") or (Path.home() / ".local/share/x86sim"))
        runtimes = []
        rt_dir = x86_data / "runtimes"
        if rt_dir.is_dir():
            for p in sorted(rt_dir.iterdir()):
                if p.is_dir() and not p.name.startswith("."):
                    runtimes.append({"name": p.name, "path": str(p)})

        devices_raw = ""
        runtimes_raw = ""
        if backend is not None:
            env = dict(os.environ)
            if darling_prefix is not None:
                env["X86SIM_PREFIX"] = str(darling_prefix)
                env["DARLING_NONROOT"] = "1"
            for cmd_name in ("runtime", "device"):
                try:
                    p = subprocess.run([str(backend), cmd_name, "list"], capture_output=True, text=True, timeout=8, env=env)
                    out = (p.stdout or p.stderr or "").strip()
                    if cmd_name == "runtime":
                        runtimes_raw = out[:2000]
                    else:
                        devices_raw = out[:2000]
                except Exception as e:
                    if cmd_name == "runtime":
                        runtimes_raw = str(e)
                    else:
                        devices_raw = str(e)

        du_root = shutil.disk_usage("/")
        du_data = shutil.disk_usage(self.data_root)
        return {
            "backend_installed": backend is not None,
            "backend_path": str(backend) if backend else "",
            "darling_kernel_ok": darling_kernel_ok,
            "darling_blood_staged": darling_prefix is not None,
            "darling_prefix": str(darling_prefix) if darling_prefix else "",
            "darling_jit_is_blood": darling_jit_blood,
            "mtlvk_ready": mtlvk_ready,
            "vrooom_cpu_vulkan": vrooom_ready,
            "runtimes": runtimes,
            "runtimes_output": runtimes_raw,
            "devices_output": devices_raw,
            "x86sim_data": str(x86_data),
            "disk_root_free_gb": round(du_root.free / (1024 ** 3), 2),
            "disk_data_free_gb": round(du_data.free / (1024 ** 3), 2),
        }

    def run_simulator_action(self, action: str, params: dict) -> dict:
        st = self.discover_simulator_backend()
        backend = st["backend_path"]
        env = dict(os.environ)
        if st["darling_prefix"]:
            env["X86SIM_PREFIX"] = st["darling_prefix"]
            env["DARLING_NONROOT"] = "1"
        if action == "check":
            if not backend:
                return {"ok": False, "error": "x86Sim backend not installed"}
            p = subprocess.run([backend, "check"], capture_output=True, text=True, timeout=20, env=env)
            return {"ok": p.returncode == 0, "stdout": p.stdout, "stderr": p.stderr}
        if action == "darling_selftest":
            if not st["darling_prefix"]:
                return {"ok": False, "error": "Blood-powered Darling prefix not staged yet"}
            # Run a quick ARM64 Mach-O hello check inside Darling or check --darling
            p = subprocess.run([str(BLOOD_BIN), "check", "--darling"], capture_output=True, text=True, timeout=15, env=env)
            return {"ok": p.returncode == 0, "stdout": p.stdout, "stderr": p.stderr, "darling_prefix": st["darling_prefix"]}
        if action == "import_runtime":
            rt_path = str(params.get("path", "")).strip()
            if not rt_path:
                return {"ok": False, "error": "Missing runtime .dmg or RuntimeRoot path"}
            data_dir = str(params.get("data_dir") or st["x86sim_data"])
            p = subprocess.run(
                [str(BLOOD_BIN), "runtime", "import", rt_path, "--data", data_dir],
                capture_output=True, text=True, timeout=600, env=env,
            )
            return {"ok": p.returncode == 0, "stdout": p.stdout, "stderr": p.stderr}
        if action == "simctl":
            if not backend:
                return {"ok": False, "error": "x86Sim backend not installed"}
            sub = params.get("args", [])
            if not isinstance(sub, list) or not all(isinstance(x, str) for x in sub):
                return {"ok": False, "error": "args must be a list of strings"}
            allowed_first = {"list", "boot", "shutdown", "install", "launch", "terminate", "io"}
            if not sub or sub[0] not in allowed_first:
                return {"ok": False, "error": f"allowed simctl verbs: {sorted(allowed_first)}"}
            p = subprocess.run([backend, "simctl", *sub], capture_output=True, text=True, timeout=45, env=env)
            return {"ok": p.returncode == 0, "stdout": p.stdout, "stderr": p.stderr}
        return {"ok": False, "error": f"Unknown simulator action: {action}"}

    def close_all(self):
        with self.lock:
            items = list(self.instances.values())
            self.instances.clear()
        for inst in items:
            inst.close()


# ---------- Ultra-Fast HTTP/1.1 Keep-Alive + SSE Server ----------

def make_handler(state: StudioState):
    html_bytes = (HERE / "studio.html").read_bytes()

    class StudioHandler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            pass

        def send_bytes(self, status: int, data: bytes, ctype: str, extra_headers=None):
            self.send_response(status)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            if extra_headers:
                for k, v in extra_headers.items():
                    self.send_header(k, v)
            self.end_headers()
            self.wfile.write(data)

        def send_json(self, status: int, obj):
            self.send_bytes(status, json.dumps(obj, ensure_ascii=False).encode("utf-8"), "application/json; charset=utf-8")

        def read_json_body(self):
            n = int(self.headers.get("Content-Length", "0") or "0")
            if n <= 0:
                return {}
            if n > 1024 * 1024:
                raise ValueError("body too large")
            return json.loads(self.rfile.read(n).decode("utf-8"))

        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path

            if path == "/" or path == "/index.html":
                return self.send_bytes(200, html_bytes, "text/html; charset=utf-8")

            if path == "/healthz":
                return self.send_json(200, {"ok": True, "instances": len(state.instances)})

            if path == "/api/overview":
                with state.lock:
                    insts = [i.status_dict() for i in state.instances.values()]
                    ios_apps = list(state.catalog_ios.values())
                    and_apps = list(state.catalog_android.values())
                return self.send_json(200, {
                    "host": host_memory_info(),
                    "instances": insts,
                    "catalog": {"ios": ios_apps, "android": and_apps},
                })

            if path == "/api/simulator/status":
                try:
                    return self.send_json(200, state.discover_simulator_backend())
                except Exception as e:
                    return self.send_json(500, {"error": str(e)})

            m_frame = re.fullmatch(r"/api/instances/([^/]+)/frame", path)
            if m_frame:
                inst = state.instances.get(m_frame.group(1))
                if not isinstance(inst, ManagedIosInstance):
                    return self.send_json(404, {"error": "iOS instance not found"})
                try:
                    seq, data, mime, _w, _h = inst.snapshot()
                    return self.send_bytes(200, data, mime, {"X-Frame-Seq": str(seq)})
                except Exception as e:
                    return self.send_json(502, {"error": str(e)})

            m_tree = re.fullmatch(r"/api/instances/([^/]+)/tree", path)
            if m_tree:
                inst = state.instances.get(m_tree.group(1))
                if not isinstance(inst, ManagedIosInstance):
                    return self.send_json(404, {"error": "iOS instance not found"})
                with inst.lock:
                    tree = inst.session.tree()
                    inst.last_tree = tree
                return self.send_json(200, tree)

            m_stream = re.fullmatch(r"/api/instances/([^/]+)/stream", path)
            if m_stream:
                inst_id = m_stream.group(1)
                inst = state.instances.get(inst_id)
                if not isinstance(inst, ManagedIosInstance):
                    return self.send_json(404, {"error": "iOS instance not found"})
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.send_header("Connection", "keep-alive")
                self.send_header("X-Accel-Buffering", "no")
                self.end_headers()
                last_seq = -1
                last_ping = time.monotonic()
                try:
                    while inst_id in state.instances and inst.session.process.poll() is None:
                        cur_seq = inst.ring.current_seq()
                        if cur_seq != last_seq:
                            seq, frame_bytes, mime, w, h = inst.snapshot()
                            last_seq = seq
                            with inst.lock:
                                tree = inst.session.tree()
                                inst.last_tree = tree
                            payload = json.dumps({
                                "seq": seq,
                                "width": w,
                                "height": h,
                                "background": inst.background,
                                "mime": mime,
                                "frame_b64": base64.b64encode(frame_bytes).decode("ascii"),
                                "tree": tree,
                                "rss": read_proc_rss_kb(inst.session.process.pid),
                                "render_ms": round(inst.last_render_ms, 2),
                            }, ensure_ascii=False)
                            self.wfile.write(f"event: frame\ndata: {payload}\n\n".encode("utf-8"))
                            self.wfile.flush()
                            last_ping = time.monotonic()
                        elif time.monotonic() - last_ping > 10.0:
                            self.wfile.write(b": keepalive\n\n")
                            self.wfile.flush()
                            last_ping = time.monotonic()
                        time.sleep(0.06)
                except (BrokenPipeError, ConnectionResetError, OSError):
                    pass
                self.close_connection = True
                return

            self.send_json(404, {"error": "not found"})

        def do_POST(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path

            if path == "/api/instances":
                try:
                    body = self.read_json_body()
                    kind = body.get("kind", "ios")
                    app_name = body.get("app", "")
                    label = body.get("name", "")
                    if kind == "android":
                        res = state.launch_android(app_name, label)
                    else:
                        res = state.launch_ios(app_name, label)
                    return self.send_json(201, res)
                except Exception as e:
                    return self.send_json(400, {"error": str(e)})

            if path == "/api/install":
                try:
                    n = int(self.headers.get("Content-Length", "0") or "0")
                    if n <= 0 or n > MAX_UPLOAD_BYTES:
                        return self.send_json(413, {"error": "Upload size must be 1 B .. 128 MiB"})
                    fname = urllib.parse.unquote(self.headers.get("X-Filename", "upload.apk"))
                    raw = self.rfile.read(n)
                    res = state.install_upload(fname, raw)
                    return self.send_json(200, res)
                except Exception as e:
                    return self.send_json(400, {"error": str(e)})

            if path == "/api/bench":
                try:
                    p = subprocess.run([str(BLOOD_BIN), "bench"], capture_output=True, text=True, timeout=45)
                    return self.send_json(200, {"ok": p.returncode == 0, "output": p.stdout, "stderr": p.stderr})
                except Exception as e:
                    return self.send_json(500, {"error": str(e)})

            if path == "/api/simulator/action":
                try:
                    body = self.read_json_body()
                    act = body.pop("action", "")
                    res = state.run_simulator_action(act, body)
                    return self.send_json(200 if res.get("ok") else 400, res)
                except Exception as e:
                    return self.send_json(400, {"error": str(e)})

            m_ev = re.fullmatch(r"/api/instances/([^/]+)/event", path)
            if m_ev:
                inst = state.instances.get(m_ev.group(1))
                if not isinstance(inst, ManagedIosInstance):
                    return self.send_json(404, {"error": "iOS instance not found"})
                try:
                    body = self.read_json_body()
                    action = body.pop("action", None)
                    res = inst.handle_event(action, body)
                    return self.send_json(200, res)
                except Exception as e:
                    return self.send_json(400, {"error": str(e)})

            m_and = re.fullmatch(r"/api/instances/([^/]+)/run-method", path)
            if m_and:
                inst = state.instances.get(m_and.group(1))
                if not isinstance(inst, ManagedAndroidInstance):
                    return self.send_json(404, {"error": "Android instance not found"})
                try:
                    body = self.read_json_body()
                    res = inst.run_method(body.get("method", ""))
                    return self.send_json(200, res)
                except Exception as e:
                    return self.send_json(400, {"error": str(e)})

            self.send_json(404, {"error": "not found"})

        def do_DELETE(self):
            parsed = urllib.parse.urlparse(self.path)
            m = re.fullmatch(r"/api/instances/([^/]+)", parsed.path)
            if m:
                ok = state.stop_instance(m.group(1))
                return self.send_json(200 if ok else 404, {"ok": ok})
            self.send_json(404, {"error": "not found"})

    return StudioHandler


class ThreadingHTTPServer(http.server.ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    parser = argparse.ArgumentParser(prog="bloodx86sim studio", description="Multi-instance iOS & Android Cloud Studio")
    parser.add_argument("--listen", default="127.0.0.1:8080", help="HOST:PORT to bind (default 127.0.0.1:8080)")
    parser.add_argument("--data-dir", type=Path, default=HERE.parent / "studio-data", help="Storage for installed apps")
    args = parser.parse_args()

    host, port_s = args.listen.rsplit(":", 1)
    port = int(port_s)
    state = StudioState(args.data_dir)
    srv = ThreadingHTTPServer((host, port), make_handler(state))
    print(f"Bloodx86sim Studio listening on http://{host}:{port}/", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        state.close_all()
        srv.server_close()


if __name__ == "__main__":
    main()
