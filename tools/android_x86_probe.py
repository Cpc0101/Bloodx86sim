#!/usr/bin/env python3
"""Isolated Linux/amd64 Android-x86 9 TCG experiment, not a registered API 34 guest.

In a private, otherwise empty working directory place:
  android.iso: https://downloads.sourceforge.net/project/android-x86/Release%209.0/android-x86_64-9.0-r2.iso
  ApiDemos-debug.apk: https://github.com/appium/android-apidemos/releases/download/v6.0.18/ApiDemos-debug.apk

Debian 13: qemu-system-x86 libarchive-tools e2fsprogs adb android-sdk-build-tools
openjdk-21-jdk-headless, Node.js 22.12+, Appium 3.9.1 with UIAutomator2 7.0.0.
Run 'python3 android_x86_probe.py boot', then 'python3 android_x86_probe.py test'.
Use the same --workdir, --serial 127.0.0.1:PORT, --adb-port and --appium-port
for start/status/pause/resume/test/home/stop. Each slot uses its own private directory.
Only guests started here have power controls. This script never downloads artifacts.
Owned slots use a locked 360x640 Android display. Diagnostic attach never changes
the display; a landscape screenshot does not count as a successful phone test.
After a successful owned test, cache the system desktop separately from the
ApiDemos assertion. 'home' explicitly brings that desktop to the foreground;
'warm' does this once when a newly started guest reaches readiness.
"""
import argparse
import base64
import contextlib
import datetime
import fcntl
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import secrets
import select
import shutil
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
import zlib

ISO = Path("android.iso")
APK = Path("ApiDemos-debug.apk")
ISO_SHA = "f7eb8fc56f29ad5432335dc054183acf086c539f3990f0b6e9ff58bd6df4604e"
APK_SHA = "a9eecf37b26cd084855c530db81c2bb1b91f4c1b095a04f47aa7c20e2791f686"
PACKAGE = "io.appium.android.apis"
SERIAL = "127.0.0.1:16555"
ADB_PORT = 16537
APPIUM_PORT = 0
SYSTEM_PORT = 0
MJPEG_PORT = 0
OWNER = Path("android-x86.json")
EVENTS = []
START = time.monotonic()
PORTRAIT = (360, 640)
HOME_INTENT = ("-a", "android.intent.action.MAIN", "-c", "android.intent.category.HOME")
HOME_PNG = Path("android-home.png")
GUEST_PROFILE = "tcg-1c-1536m-tb128"
BURST_PROFILE = "tcg-2c-1536m-tb128"
BURST_BOOT = BURST_PROFILE + "-boot"
GUEST_ACCEL = "tcg,thread=multi,tb-size=128"
# An Android-x86 first boot can expose services for more than a minute before
# the UI watchdog restarts system_server. Persist readiness across status calls.
FRAMEWORK_SETTLE = 90
COMPILER_SETTLE = 8
# Background GmsCore compilation may continue long after PM and WM recover.
BUSY_FRAMEWORK_SETTLE = 240
# The provider waits another three seconds between unsuccessful cold probes.
COLD_PROBE_FLOOR = 3
# Only new, fixed-APK check disks use this profile. Their SLIRP network
# cannot reach Play services, whose startup ANRs can starve system_server.
OFFLINE_PACKAGES = ("com.google.android.setupwizard", "com.android.vending",
                    "com.google.android.googlequicksearchbox", "com.google.android.gms")
# Keep the binder probes between two observations of the same system_server.
# A missing dex2oat is normal, a missing trailing PID is not.
ANDROID_HEALTH = (
    '[ "$(getprop sys.boot_completed)" = 1 ] || exit 1; '
    '[ "$(getprop init.svc.bootanim)" = stopped ] || exit 1; '
    'pidof system_server && getprop ro.build.version.sdk && getprop ro.product.cpu.abi '
    '&& pm path android && wm size || exit 1; '
    'echo "dex=$(pidof dex2oat)"; pidof system_server'
)


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def report(stage, **values):
    EVENTS.append(dict(stage=stage, mono_ns=time.monotonic_ns(),
                       seconds=round(time.monotonic()-START, 3), **values))


def verify(path, digest):
    with path.open("rb") as src:
        check(hashlib.file_digest(src, "sha256").hexdigest() == digest, f"SHA-256 mismatch: {path}")


def run(*args, timeout=60, optional=False):
    proc = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
    if proc.returncode:
        if optional:
            return ""
        raise RuntimeError(f"{args[0]} failed: {(proc.stderr or proc.stdout)[-400:]}")
    return proc.stdout.strip()


def identity():
    return dict(workdir=str(Path.cwd()), adb_port=ADB_PORT, serial=SERIAL, appium_port=APPIUM_PORT,
                system_port=SYSTEM_PORT, mjpeg_port=MJPEG_PORT)


def save(owner):
    tmp = OWNER.with_suffix(".tmp")
    tmp.write_text(json.dumps(owner))
    tmp.replace(OWNER)


def port_list():
    return [ADB_PORT, int(SERIAL.split(":")[1]), APPIUM_PORT, SYSTEM_PORT, MJPEG_PORT]


def read_owner():
    owner = json.loads(OWNER.read_text())
    pending = owner.get("next_identity")
    if pending is not None:
        # A stopped-slot port rotation commits at the ports.json rename.
        # Finish or roll back a previously interrupted rename under the lock.
        check(owner["state"] == "stopped" and not any(runtime_paths()) and
              owner["identity"]["workdir"] == str(Path.cwd()) and
              identity() in (pending, owner["identity"]) and
              json.loads(Path("ports.json").read_text()) == port_list(), "Unexpected pending port assignment")
        owner["identity"] = identity()
        del owner["next_identity"]
        save(owner)
    return owner


def rebind_ports():
    path = Path("ports.json")
    check(path.is_file() and not path.is_symlink() and not any(runtime_paths()), "Occupied slot")
    previous = json.loads(path.read_text())
    check(len(previous) == 5 and all(port_list()), "Missing assigned ports")
    owner = json.loads(OWNER.read_text()) if OWNER.exists() else None
    if owner:
        old = dict(workdir=str(Path.cwd()), adb_port=previous[0], serial=f"127.0.0.1:{previous[1]}",
                   appium_port=previous[2], system_port=previous[3], mjpeg_port=previous[4])
        check(owner["state"] == "stopped" and owner["identity"] == old, "Cannot change live slot ports")
        check_disk(owner)
    else:
        check(not Path("data.img").exists(), "Unmanaged data.img")
    with contextlib.ExitStack() as held:
        for port in port_list():
            reserve(held.enter_context(socket.socket()), port)
        if owner:
            owner["next_identity"] = identity()
            save(owner)
        with tempfile.NamedTemporaryFile(dir=".", mode="w", delete=False) as tmp:
            json.dump(port_list(), tmp)
        Path(tmp.name).replace(path)
        if owner:
            read_owner()
    report("ports_reassigned")
    return "stopped"


def check_disk(owner):
    data = Path("data.img")
    check(not data.is_symlink() and data.is_file() and data.stat().st_size == 3 << 30 and
          (not owner or data.stat().st_ino == owner["disk"]), "Unexpected data.img")
    return data.stat().st_ino


def boot_id():
    return Path("/proc/sys/kernel/random/boot_id").read_text().strip()


def process(pid):
    # PID reuse across boots and within one boot must both fail closed.
    proc = Path("/proc") / str(pid)
    fields = (proc / "stat").read_text().rsplit(") ", 1)[1].split()
    if fields[0] == "Z":
        raise ProcessLookupError("Process has exited")
    return dict(pid=pid, started=fields[19], boot=boot_id())


def still_running(receipt):
    pid = receipt["pid"]
    check(type(pid) is int and pid > 1 and isinstance(receipt["started"], str) and receipt["started"].isdigit(),
          "Invalid process receipt")
    if receipt["boot"] != boot_id():
        return False
    try:
        actual = process(pid)
        return actual["started"] == receipt["started"] and actual["boot"] == receipt["boot"]
    except (FileNotFoundError, ProcessLookupError):
        return False


def close_private_adb(server):
    if not still_running(server):
        return
    # Recheck the private listener *after* connecting. Never send a signal
    # to an old PID or use adb kill-server against the default transport.
    with socket.create_connection(("127.0.0.1", ADB_PORT), timeout=5) as handle:
        check(still_running(server) and listener(server["pid"], ADB_PORT), "ADB server changed")
        handle.sendall(b"0009host:kill")
        check(handle.recv(4) in (b"", b"OKAY"), "ADB shutdown failed")
    for _ in range(60):
        if not still_running(server):
            return
        time.sleep(0.1)
    raise RuntimeError("ADB shutdown not confirmed")


def listener(pid, port):
    proc = Path("/proc") / str(pid)
    endpoint = f"0100007F:{port:04X}"
    sockets = {"socket:[" + row[9] + "]" for line in (proc / "net/tcp").read_text().splitlines()[1:]
               if (row := line.split())[1] == endpoint and row[3] == "0A"}
    for fd in (proc / "fd").iterdir():
        try:
            if os.readlink(fd) in sockets:
                return True
        except FileNotFoundError:
            continue
    return False


def forward():
    return "hostfwd=tcp:" + SERIAL + "-:5555"


def reserve(sock, port):
    # A recently closed Appium session can leave TCP connections in TIME_WAIT.
    # A listener bound by another process must still prevent a new session.
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", port))
    sock.listen()
    return sock.getsockname()[1]


def runtime_paths():
    for name in ("qemu.pid", "qmp.sock", "serial.sock"):
        try:
            yield name, Path(name).lstat()
        except FileNotFoundError:
            continue


def runtime_files(pid):
    files = {}
    for name, info in runtime_paths():
        check(info.st_uid == os.geteuid() and info.st_nlink == 1, "Unknown owner of " + name)
        if name == "qemu.pid":
            check(stat.S_ISREG(info.st_mode) and Path(name).read_text().strip() == str(pid), "Unexpected qemu.pid")
        else:
            check(stat.S_ISSOCK(info.st_mode), "Unexpected " + name)
        files[name] = [info.st_ino, info.st_ctime_ns]
    return files


def reconcile_exit(owner):
    # A missing PID alone is not evidence of a stopped VM. Verify the pinned
    # data disk and every remaining endpoint before retiring an old boot.
    guest, server = owner.get("guest"), owner.get("adb")
    if guest and still_running(guest):
        return
    if not guest:
        check(owner["state"] == "starting" and not any(runtime_paths()), "Unconfirmed startup receipts")
    current = boot_id()
    previous = (guest or server or {}).get("boot", owner.get("launch_boot", ""))
    uuid = r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}"
    check(re.fullmatch(uuid, current) and re.fullmatch(uuid, previous) and
          (not server or server["boot"] == previous) and owner.get("launch_boot", previous) == previous,
          "Unconfirmed host reboot")
    check(not guest or (server and guest["pid"] != server["pid"]), "Ambiguous process identities")
    pid = guest["pid"] if guest else 0
    with contextlib.ExitStack() as held:
        disk = held.enter_context(Path("data.img").open("r+b"))
        check(os.fstat(disk.fileno()).st_ino == owner["disk"], "Unexpected data.img")
        fcntl.lockf(disk, fcntl.LOCK_EX | fcntl.LOCK_NB)
        files = runtime_files(pid)
        for name, receipt in files.items():
            check(owner.get("runtime", {}).get(name) == receipt, "Unverified previous " + name)
            if name != "qemu.pid":
                with socket.socket(socket.AF_UNIX) as sock:
                    sock.settimeout(1)
                    try:
                        sock.connect(name)
                    except ConnectionRefusedError:
                        continue
                    raise RuntimeError("Active previous " + name)
        if current == previous:
            # In the same boot a forwarded port can still belong to a
            # half-started QEMU. Never tear down its transport in that case.
            reserve(held.enter_context(socket.socket()), int(SERIAL.split(":")[1]))
        if server:
            close_private_adb(server)
        if files:
            # Retain the old files rather than unlinking by a potentially
            # reused path. All checks above precede the first rename.
            check(runtime_files(pid) == files, "Runtime files changed")
            stale = Path(tempfile.mkdtemp(prefix=".previous-boot-", dir="."))
            for name in files:
                Path(name).rename(stale / name)
        check(not any(runtime_paths()), "Unconfirmed QEMU shutdown")
        event = "quit_confirmed" if owner["state"] == "stopping" else "guest_exit_recovered"
        owner["state"] = "stopped"
        save(owner)
        report("host_reboot_recovered" if previous != current else event)


def guest_process():
    proc = Path("/proc") / str(int(Path("qemu.pid").read_text()))
    args = (proc / "cmdline").read_text().split("\0")
    check(Path(args[0]).name == "qemu-system-x86_64" and "-accel" in args and
          args[args.index("-accel")+1].split(",")[0] == "tcg" and any(forward() in arg.split(",") for arg in args)
          and listener(int(proc.name), int(SERIAL.split(":")[1])), "Unexpected local TCG process or forwarded port")
    if OWNER.is_file():
        check("-name" in args and args[args.index("-name")+1] == json.loads(OWNER.read_text())["name"],
              "Unexpected QEMU guest name")
    # QEMU daemonizes into /, so verify the actual open files rather than cwd.
    files = {fd.resolve() for fd in (proc / "fd").iterdir()}
    check(ISO.resolve() in files and Path("data.img").resolve() in files, "Unexpected QEMU boot image or disk")
    return proc


def qmp(owner, action):
    pid = owner["guest"]["pid"]
    with socket.socket(socket.AF_UNIX) as sock:
        sock.settimeout(8)
        sock.connect("qmp.sock")
        peer, _, _ = struct.unpack("3i", sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
        check(peer == pid, "QMP endpoint does not belong to the pinned guest")
        with sock.makefile("rb") as src:
            check("QMP" in json.loads(src.readline()), "Bad QMP handshake")

            def call(name):
                sock.sendall(json.dumps({"execute":name, "id":name}).encode() + b"\r\n")
                while True:
                    message = json.loads(src.readline())
                    if "event" in message:
                        continue
                    check(message.get("id") == name and "return" in message, f"QMP {name} failed")
                    return message["return"]

            call("qmp_capabilities")
            check(call("query-name").get("name") == owner["name"], "Unexpected QEMU guest name")
            state = call("query-status")["status"]
            check(state in ("running", "paused"), "Unexpected QEMU state: " + state)
            if action == "stop":
                call("quit")
                return "stopped"
            if action == "pause" and state == "running":
                call("stop")
            elif action == "resume" and state == "paused":
                call("cont")
            else:
                return state
            state = call("query-status")["status"]
            check(state == ("paused" if action == "pause" else "running"), "Unconfirmed QMP transition")
            return state


def confirm_start(owner):
    proc = guest_process()
    guest = process(int(proc.name))
    files = runtime_files(guest["pid"])
    check(guest == owner.get("guest", guest) and files == owner.get("runtime", files),
          "QEMU startup identity changed")
    check(still_running(owner["adb"]) and listener(owner["adb"]["pid"], ADB_PORT), "ADB server changed")
    owner.update(guest=guest, runtime=files)
    # Preserve the observations even if the first QMP exchange times out.
    save(owner)
    check(qmp(owner, "status") == "running", "QEMU startup failed")
    owner["state"] = "started"
    save(owner)
    report("qemu_started", pid=guest["pid"])


def assign_cpu(owner):
    # Serialize sibling cold starts, including the interval before qemu.pid
    # exists. Paused guests retain a CPU preference for their next resume.
    allowed = sorted(os.sched_getaffinity(0))
    check(allowed, "No CPU available for QEMU")
    burst = os.environ.get("HIQA_ANDROID_X86_BURST") == "1"
    occupied = {cpu: 0 for cpu in allowed}
    parent = Path.cwd().parent
    with contextlib.ExitStack() as held:
        if parent.name == "android-x86":
            lock = held.enter_context((parent/".cpu-allocation.lock").open("a"))
            fcntl.flock(lock, fcntl.LOCK_EX)
            for sibling in parent.iterdir():
                if sibling == Path.cwd() or sibling.is_symlink() or not sibling.is_dir():
                    continue
                try:
                    other = json.loads((sibling/OWNER).read_text())
                    if other.get("launch_boot") != owner["launch_boot"] or other.get("state") == "stopped":
                        continue
                    for field in ("host_cpu", "burst_cpu"):
                        if other.get(field) in occupied:
                            occupied[other[field]] += 1
                except FileNotFoundError:
                    continue
                except (OSError, ValueError, AttributeError, TypeError):
                    check(not burst, "Unknown sibling CPU reservation")
        cpu = min(allowed, key=lambda value: (occupied[value], -value))
        if burst:
            free = [c for c in reversed(allowed) if not occupied[c]]
            check(len(free) >= 2, "No spare CPU pair for QEMU burst")
            owner.update(guest_profile=BURST_BOOT, host_cpu=cpu, burst_cpu=free[1])
        else:
            owner.update(guest_profile=GUEST_PROFILE, host_cpu=cpu)
        save(owner)
    return allowed, cpu


def resource_receipt(owner):
    if "guest_profile" not in owner:
        return {}
    profile = owner["guest_profile"]
    cpu = owner["host_cpu"]
    check(profile in (GUEST_PROFILE, BURST_PROFILE, BURST_BOOT) and type(cpu) is int and cpu >= 0,
          "QEMU resource profile changed")
    fields = dict(guest_profile=profile, host_cpu=cpu)
    if profile == BURST_BOOT:
        extra = owner.get("burst_cpu")
        check(type(extra) is int and extra >= 0 and extra != cpu, "Invalid QEMU burst CPU")
        fields["burst_cpu"] = extra
    else:
        check("burst_cpu" not in owner and "burst_shrinking" not in owner, "Unexpected QEMU burst receipt")
    return fields


def task_stamp(thread, guest):
    # Resolve TIDs through the pinned process's task directory, not /proc/TID.
    fields = (thread/"stat").read_text().rsplit(") ", 1)[1].split()
    status = (thread/"status").read_text()
    check(fields[0] not in ("X", "Z") and
          re.search(r"^Tgid:\s+" + str(guest["pid"]) + r"$", status, re.M) and
          re.search(r"^Pid:\s+" + thread.name + r"$", status, re.M), "Unexpected QEMU thread identity")
    return fields[19]


def verify_resources(proc, owner):
    if "guest_profile" not in owner:
        return  # Pre-affinity guests retain the old, larger host reservation.
    profile = resource_receipt(owner)["guest_profile"]
    cpu = owner["host_cpu"]
    mask = {cpu}
    if profile == BURST_BOOT:
        mask.add(owner["burst_cpu"])
    args = (proc / "cmdline").read_text().split("\0")
    vcpu = "1" if profile == GUEST_PROFILE else "2"
    check(all(args.count(key) == 1 and args[args.index(key)+1] == value
              for key, value in (("-smp", vcpu), ("-m", "1536"), ("-accel", GUEST_ACCEL))),
          "QEMU resource profile changed")
    verified = set()
    pending = {}
    for thread in (proc/"task").iterdir():
        try:
            stamp = task_stamp(thread, owner["guest"]) if profile != GUEST_PROFILE else None
            current = os.sched_getaffinity(int(thread.name))
            check(current == mask or (owner.get("burst_shrinking") is True and current == {cpu}),
                  "QEMU affinity changed")
            if current != {cpu}:
                pending[thread] = stamp
            verified.add(thread.name)
        except (FileNotFoundError, ProcessLookupError):
            check(not thread.exists(), "Unknown QEMU thread identity")
            continue  # I/O helpers may exit between readdir and sched_getaffinity.
    check(proc.name in verified and proc.name == str(owner["guest"]["pid"]) and
          still_running(owner["guest"]), "QEMU process changed")
    return pending


def finish_burst(owner):
    proc = guest_process()
    guest = owner["guest"]
    cpu = owner["host_cpu"]
    check(owner["guest_profile"] == BURST_BOOT and still_running(guest) and
          qmp(owner, "status") == "running", "QEMU burst identity changed")
    pending = verify_resources(proc, owner)
    # Interrupted re-pinning can leave a mixture of the two valid masks.
    # Keep the larger receipt until all current and newly spawned tasks match.
    owner["burst_shrinking"] = True
    save(owner)
    for _ in range(4):
        if not pending:
            break
        for thread, stamp in pending.items():
            try:
                check(still_running(guest) and task_stamp(thread, guest) == stamp,
                      "QEMU thread changed during burst")
                os.sched_setaffinity(int(thread.name), {cpu})
                check(task_stamp(thread, guest) == stamp and os.sched_getaffinity(int(thread.name)) == {cpu},
                      "QEMU burst affinity not confirmed")
            except (FileNotFoundError, ProcessLookupError):
                continue
        pending = verify_resources(proc, owner)
    final = dict(owner, guest_profile=BURST_PROFILE)
    del final["burst_cpu"], final["burst_shrinking"]
    check(not pending and guest_process() == proc and qmp(owner, "status") == "running",
          "QEMU burst completion unconfirmed")
    verify_resources(proc, final)
    save(final)
    owner.clear()
    owner.update(final)
    report("burst_complete", **resource_receipt(owner), vcpu=2)


def boot():
    for name, _ in runtime_paths():
        raise RuntimeError("Found " + name + "; refusing a duplicate boot")
    previous = read_owner() if OWNER.exists() else None
    check(not previous or previous["identity"] == identity() and previous["state"] == "stopped", "Occupied slot")
    for port in port_list():
        with socket.socket() as sock:
            reserve(sock, port)
    verify(ISO, ISO_SHA)
    firmware = []
    for key, flag in (("HIQA_QEMU_DATA_DIR", "-L"), ("HIQA_QEMU_BIOS", "-bios")):
        if os.environ.get(key):
            path = Path(os.environ[key])
            check(path.is_absolute() and (path.is_dir() if flag == "-L" else path.is_file()), "Invalid " + key)
            firmware.extend([flag, str(path)])
    run("bsdtar", "-xf", ISO, "kernel", "initrd.img")
    data = Path("data.img")
    if not previous:
        check(not data.exists(), "Unmanaged data.img")
        stage = Path("data.img.new")
        with stage.open("xb") as image:
            try:
                image.truncate(3 << 30)
                run("mkfs.ext4", "-q", "-F", "-O", "^orphan_file,^metadata_csum_seed", stage)
                stage.rename(data)
            finally:
                stage.unlink(missing_ok=True)
    owner = dict(identity=identity(), disk=check_disk(previous), name="hiqa-" + secrets.token_hex(16),
                 state="starting", launch_boot=boot_id())
    if previous and "offline" in previous:
        owner["offline"] = previous["offline"]
    elif not previous and re.fullmatch(r"check-[A-Z2-7]{26}", Path.cwd().name):
        owner["offline"] = {"pending": True}
    save(owner)
    server = None
    try:
        home = Path(".adb-home").resolve()
        home.mkdir(exist_ok=True)
        with Path("adb.log").open("wb") as log:
            # adb 34 on Debian rejects an explicit host with -L. Without -a,
            # -P binds loopback; listener() verifies the actual address and PID.
            server = subprocess.Popen(["adb", "-P", str(ADB_PORT), "server", "nodaemon"],
                                      env={**os.environ, "HOME":str(home), "ANDROID_USER_HOME":str(home / ".android")},
                                      stdin=subprocess.DEVNULL, stdout=log, stderr=log, start_new_session=True)
        for _ in range(100):
            check(server.poll() is None, "ADB server exited; inspect adb.log")
            if listener(server.pid, ADB_PORT):
                break
            time.sleep(0.1)
        else:
            raise RuntimeError("ADB server did not bind its private port")
        owner["adb"] = process(server.pid)
        save(owner)
        allowed, cpu = assign_cpu(owner)
        # The QEMU daemon and its threads inherit this mask across fork/exec.
        # Do not pin the private ADB, the probe itself or Appium.
        try:
            mask = {cpu, owner.get("burst_cpu", cpu)}
            os.sched_setaffinity(0, mask)
            launch(owner["name"], firmware, len(mask))
        finally:
            os.sched_setaffinity(0, allowed)
        confirm_start(owner)
        verify_resources(Path("/proc") / str(owner["guest"]["pid"]), owner)
        report("resources_verified", **resource_receipt(owner), vcpu=len(mask), guest_memory_mib=1536, tcg_cache_mib=128)
    except BaseException as exc:
        # A timeout or a PID/socket receipt could mean that the daemon is
        # already running. Do not unlock its disk or stop its ADB server.
        if not isinstance(exc, (subprocess.TimeoutExpired, KeyboardInterrupt)) and not any(runtime_paths()) and not owner.get("guest"):
            if server is not None:
                server.terminate()
                server.wait(timeout=5)
            owner["state"] = "stopped"
            save(owner)
        raise
    return "starting"


def launch(name, firmware, vcpu):
    run("qemu-system-x86_64", *firmware, "-name", name, "-machine", "pc", "-accel", GUEST_ACCEL, "-cpu", "max",
        "-smp", str(vcpu), "-m", "1536", "-kernel", "kernel", "-initrd", "initrd.img",
        "-append", "root=/dev/ram0 androidboot.selinux=permissive console=ttyS0,115200n8 nomodeset vga=835 DATA=vda VIRT_WIFI=0",
        "-drive", "file=android.iso,media=cdrom,format=raw,readonly=on",
        "-drive", "file=data.img,if=virtio,format=raw",
        "-netdev", "user,id=n0,restrict=on," + forward(), "-device", "virtio-net-pci,netdev=n0,romfile=",
        "-vga", "std", "-display", "none",
        "-chardev", "socket,id=uart,path=serial.sock,server=on,wait=off,logfile=boot.log",
        "-serial", "chardev:uart",
        "-qmp", "unix:qmp.sock,server=on,wait=off", "-pidfile", "qemu.pid", "-no-reboot", "-daemonize")


def adb(*args, **opts):
    return run("adb", "-P", str(ADB_PORT), *args, **opts)


def shell(*args, **opts):
    return adb("-s", SERIAL, "shell", *args, **opts)


def prepare_ethernet():
    # The pinned x86 image starts adbd before Android's Ethernet service. Its
    # netd can also replace the policy tables on a framework restart. Only
    # configure the private SLIRP subnet on this script's own QEMU console.
    if not OWNER.is_file() or not Path("serial.sock").is_socket():
        return
    owner = json.loads(OWNER.read_text())
    with socket.socket(socket.AF_UNIX) as console:
        console.settimeout(2)
        console.connect("serial.sock")
        pid, _, _ = struct.unpack("3i", console.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
        check(owner["identity"] == identity() and owner["state"] == "started" and
              process(pid) == owner["guest"], "Unexpected Android console")
        console.sendall(b"ip link set eth0 up; "
                        b"ip -4 addr show eth0 | grep -q 'inet ' || ip addr add 10.0.2.15/24 dev eth0; "
                        b"ip route get 10.0.2.2 >/dev/null 2>&1 || ip rule add to 10.0.2.2/32 lookup main pref 9900; "
                        # Avoid continuously rendering the splash under TCG.
                        # Only Android itself can signal sys.boot_completed.
                        b'[ "$(getprop init.svc.bootanim)" = running ] && setprop service.bootanim.exit 1\r')
        time.sleep(0.15)
    report("ethernet_requested")


def framework_ready(owner, pid, compiling):
    now = time.monotonic()
    previous = owner.get("framework", {})
    if previous.get("pid") == pid and previous.get("ready"):
        return True
    probe = dict(previous) if previous.get("pid") == pid else dict(pid=pid, since=now)
    if compiling:
        probe.pop("quiet", None)
    else:
        probe.setdefault("quiet", now)
    stable, quiet = now - probe["since"], now - probe.get("quiet", now)
    if stable >= FRAMEWORK_SETTLE and (quiet >= COMPILER_SETTLE or stable >= BUSY_FRAMEWORK_SETTLE):
        probe["ready"] = True
    if probe != previous:
        owner["framework"] = probe
        save(owner)
    if probe != previous or not EVENTS:
        report("framework_stable" if probe.get("ready") else "framework_settling",
               system_server=pid, stable_s=round(stable, 2), quiet_s=round(quiet, 2),
               compiling=compiling)
    return bool(probe.get("ready"))


def verify_transport(owner):
    pid, server = owner["guest"]["pid"], owner["adb"]["pid"]
    check(owner["identity"] == identity() and owner["state"] == "started" and
          process(pid) == owner["guest"] and listener(pid, int(SERIAL.split(":")[1])) and
          process(server) == owner["adb"] and listener(server, ADB_PORT), "Android transport changed")


def configure_offline(owner):
    # Use an enabled inventory on each attempt. A framework restart can
    # interrupt a write; never repeat an already applied change.
    packages = shell("pm list packages -s -e --user 0", timeout=45, optional=True).splitlines()
    if "package:android" not in packages or "package:com.android.launcher3" not in packages:
        return
    enabled = [pkg for pkg in OFFLINE_PACKAGES if "package:" + pkg in packages]
    state = owner["offline"]
    if "enabled" not in state:
        state["enabled"] = enabled
        save(owner)
    for pkg in enabled:
        if pkg in state["enabled"]:
            shell("pm", "disable-user", "--user", "0", pkg, timeout=45, optional=True)
    disabled = shell("pm list packages -d --user 0", timeout=45, optional=True).splitlines()
    if any("package:" + pkg not in disabled for pkg in state["enabled"]):
        return
    verify_transport(owner)
    state["pending"] = False
    owner.pop("framework", None)
    save(owner)
    report("offline_configured", disabled=state["enabled"])


def online(*, cold=False):
    owner = json.loads(OWNER.read_text()) if OWNER.is_file() else None
    if owner:
        verify_transport(owner)
    healthy = False
    try:
        result = probe_android()
        if not result:
            return False
        pid, sdk, abi, size, compiling = result
        if cold and owner and owner.get("offline", {}).get("pending"):
            configure_offline(owner)
            return False
        settled = not owner or framework_ready(owner, pid, compiling)
        if settled and owner and not owner.get("portrait"):
            # Configure an owned guest once per QEMU boot, then check services
            # again after the display change before advertising readiness.
            configure_display()
            owner["portrait"] = True
            save(owner)
            settled = False
        healthy = True
        if not settled:
            return False
        if owner and owner.get("guest_profile") == BURST_BOOT:
            finish_burst(owner)
        report("boot_completed", sdk=sdk, abi=abi, size=size, system_server=pid)
        return True
    finally:
        if owner and not healthy and owner.pop("framework", None) is not None:
            save(owner)
            report("framework_lost")


def probe_android():
    devices = adb("devices", timeout=10).splitlines()
    check(devices and devices[0] == "List of devices attached" and len(devices) <= 2, "Ambiguous ADB inventory")
    if len(devices) == 2:
        target, state, *_ = devices[1].split()
        check(target == SERIAL and state != "unauthorized", "Unexpected or unauthorized ADB target")
        if state == "device":
            # sys.boot_completed can stay 1 after a system_server watchdog
            # restart, even while PackageManager and WindowManager are down.
            lines = shell(ANDROID_HEALTH, timeout=40, optional=True).splitlines()
            if len(lines) < 7:
                return False
            pid, sdk, abi, package = lines[:4]
            compiler, final_pid = lines[-2:]
            if (not re.fullmatch("[1-9][0-9]*", pid) or final_pid != pid or
                    not package.startswith("package:") or not sdk or not abi or
                    not compiler.startswith("dex=")):
                return False
            check(sdk == "28" and abi == "x86_64", "Unexpected Android image")
            size = "\n".join(lines[4:-2])
            if not re.search(r"[1-9][0-9]*x[1-9][0-9]*", size):
                return False
            return pid, sdk, abi, size, bool(compiler[4:].strip())
        check(state == "offline", "Unexpected ADB transport: " + state)
        adb("disconnect", SERIAL, timeout=5, optional=True)
    prepare_ethernet()
    adb("connect", SERIAL, timeout=6, optional=True)
    return False


def wait_android(proc, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        check(proc.exists(), "QEMU stopped; inspect boot.log")
        try:
            if online():
                return
        except subprocess.TimeoutExpired:
            prepare_ethernet()
        time.sleep(3)
    raise RuntimeError("Android ADB boot timed out; check guest eth0/DHCP and boot.log")


def display_size():
    sizes = re.findall(r"^(?:Physical|Override) size:\s*(\d+)x(\d+)\s*$", shell("wm", "size"), re.M)
    check(sizes, "Missing Android display size")
    return tuple(map(int, sizes[-1]))


def configure_display():
    check(OWNER.is_file(), "Only owned slots can change the display")
    # wm size changes the guest's logical base display, not just our screenshot.
    for table, key in (("global", "window_animation_scale"), ("global", "transition_animation_scale"),
                       ("global", "animator_duration_scale"), ("system", "accelerometer_rotation"),
                       ("system", "user_rotation")):
        current = shell("settings", "get", table, key)
        check(re.fullmatch(r"null|\d+(?:\.\d+)?", current), "Android setting unavailable: " + key)
        if current not in ("0", "0.0"):
            shell("settings", "put", table, key, "0")
            check(shell("settings", "get", table, key) in ("0", "0.0"), "Android setting unchanged: " + key)
    width, height = PORTRAIT
    if display_size() != PORTRAIT:
        shell("wm", "size", f"{width}x{height}")
    check(display_size() == PORTRAIT, "Portrait override did not take effect")
    report("display_configured", width=width, height=height, orientation="portrait")


def phone_launcher():
    # Android-x86 also advertises Taskbar as HOME. An implicit intent / key
    # event can leave the first boot on ResolverActivity instead of Quickstep.
    candidates = shell("cmd", "package", "query-activities", "--brief", "--user", "0",
                       *HOME_INTENT, timeout=15)
    homes = re.findall(r"^\s*([a-zA-Z0-9_.]+)/([a-zA-Z0-9_.]+)\s*$", candidates, re.M)
    for package in ("com.android.launcher3", "com.android.launcher2", "com.android.launcher"):
        for pkg, activity in homes:
            if pkg == package:
                path = shell("pm", "path", pkg, timeout=15)
                check(path.startswith(("package:/system/", "package:/product/")), "Not a system launcher")
                return pkg + "/" + (pkg + activity if activity.startswith(".") else activity)
    raise RuntimeError("No system phone HOME activity: " + str(homes)[:300])


def launcher_focused(component):
    windows = shell("dumpsys", "window", "windows", timeout=12)
    focus = re.search(r"mCurrentFocus=Window\{\S+\s+u0\s+([\w.]+)/([\w.]+)\}", windows)
    if not focus:
        return False
    package, activity = focus.groups()
    return package + "/" + (package + activity if activity.startswith(".") else activity) == component


def screenshot_size(png):
    check(png.startswith(b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR") and
          png.endswith(b"\x00\x00\x00\x00IEND\xaeB\x60\x82") and len(png) > 100, "Expected a PNG screenshot")
    width, height = struct.unpack(">II", png[16:24])
    check(0 < width < height and (not OWNER.is_file() or (width, height) == PORTRAIT),
          f"Expected a portrait Android screenshot, got {width}x{height}")
    return width, height


def display_awake():
    power = shell("dumpsys", "power", timeout=12)
    return "mWakefulness=Awake" in power and "Display Power: state=ON" in power


def ensure_awake():
    verify_transport(json.loads(OWNER.read_text()))
    if display_awake():
        return
    # WAKEUP is idempotent, unlike POWER. Do not bypass a lock screen.
    shell("input", "keyevent", "KEYCODE_WAKEUP", timeout=15)
    for _ in range(12):
        if display_awake():
            report("display_woken")
            return
        time.sleep(1)
    raise RuntimeError("Android display did not wake")


def prepare_check_ui(*, dimmed_token=None):
    # The Pie watchdog can leave a stale System UI dialog over an otherwise
    # responsive launcher. Never interact with a dialog belonging to an app.
    ensure_awake()

    def dialog():
        windows = shell("dumpsys", "window", "windows", timeout=15)
        found = re.search(r"mCurrentFocus=Window\{(\S+) u0 Application Not Responding: com\.android\.systemui\}", windows)
        return found[1] if found else None

    token = dialog()
    if dimmed_token is not None:
        check(token == dimmed_token, "System UI focus changed")
    if not token:
        return
    owner = json.loads(OWNER.read_text())
    check(owner.get("ui_wait") != token, "System UI did not recover after Wait")
    path = "/data/local/tmp/hiqa-ui-" + secrets.token_hex(12) + ".xml"
    raw = shell(f"uiautomator dump {path} >/dev/null && cat {path}; rm -f {path}", timeout=45)
    root = ET.fromstring(raw)
    waits = [n for n in root.iter("node") if n.get("package") == "android"
             and n.get("resource-id") == "android:id/aerr_wait"
             and n.get("clickable") == "true" and n.get("enabled") == "true"]
    check(len(waits) == 1, "No unique System UI Wait action")
    box = re.fullmatch(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]", waits[0].get("bounds", ""))
    check(box, "Invalid Wait bounds")
    x, y, right, bottom = map(int, box.groups())
    check(0 <= x < right <= PORTRAIT[0] and 0 <= y < bottom <= PORTRAIT[1], "Wait outside the display")
    verify_transport(owner)
    if not display_awake():
        # The display can sleep during the dump. Discard the bounds; allow
        # one fresh read of the same window before any input is sent.
        check(dimmed_token is None, "System UI display went to sleep")
        return prepare_check_ui(dimmed_token=token)
    check(dialog() == token, "System UI focus changed")
    owner["ui_wait"] = token
    save(owner)
    shell("input", "tap", str((x+right)//2), str((y+bottom)//2), timeout=15)
    for _ in range(10):
        if not dialog():
            report("system_ui_wait")
            return
        time.sleep(1)
    raise RuntimeError("System UI did not recover after Wait")


def home_pixels():
    # Pie's raw screencap has four uint32 fields followed by tightly packed
    # RGBA_8888 or RGBX_8888 rows. Encode only the very frame we validated.
    raw = subprocess.run(["adb", "-P", str(ADB_PORT), "-s", SERIAL, "exec-out", "screencap"],
                         capture_output=True, timeout=25, check=True).stdout
    check(len(raw) >= 16, "Truncated raw screenshot")
    width, height, fmt, _ = struct.unpack_from("<IIII", raw)
    check((width, height) == PORTRAIT, f"Expected portrait Android HOME, got {width}x{height}")
    check(fmt in (1, 2) and len(raw) == 16 + width*height*4, f"Unexpected screencap format {fmt} or length {len(raw)}")
    pixels = bytearray(raw[16:])
    if fmt == 2:
        pixels[3::4] = b"\xff" * (width*height)
    # Exclude system bars so status icons alone cannot qualify a blank frame.
    samples = []
    detail_rows = 0
    for y in range(48, height-48, 8):
        row = []
        for x in range(8, width-8, 8):
            i = 4*(y*width+x)
            r, g, b, a = pixels[i:i+4]
            row.append((r+g+b)*a//765)
        # The stock wallpaper is a high-contrast vertical gradient even
        # before Launcher3 paints its icons and widgets.
        if sum(abs(a-b) >= 32 for a, b in zip(row, row[1:])) >= 2:
            detail_rows += 1
        samples.extend(row)
    levels = sorted(samples)
    visible = detail_rows >= 4 and levels[-13] >= 48 and levels[-13]-levels[12] >= 32
    return pixels, samples if visible else None


def home_png(pixels):
    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))
    width, height = PORTRAIT
    stride = 4 * width
    rows = b"".join(b"\x00" + pixels[i:i+stride] for i in range(0, len(pixels), stride))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows, 3)) + chunk(b"IEND", b""))


def capture_home():
    # Called only under the owning slot's exclusive lock, after Appium exits.
    owner = json.loads(OWNER.read_text())
    ensure_awake()
    component = phone_launcher()
    result = shell("am", "start", "-W", "--user", "0", *HOME_INTENT, "-n", component, timeout=45)
    check("Error:" not in result and "Exception" not in result, "Launcher failed: " + result[-300:])
    deadline = time.monotonic() + 60
    previous = None
    while time.monotonic() < deadline:
        if launcher_focused(component):
            pixels, samples = home_pixels()
            check(launcher_focused(component), "System HOME lost focus during screenshot")
            if not display_awake():
                ensure_awake()
                samples = None
            if samples and previous and sum(abs(a-b) > 24 for a,b in zip(samples, previous)) <= len(samples)//20:
                break
            previous = samples
        else:
            previous = None
        time.sleep(1)
    else:
        raise RuntimeError("System HOME never showed a stable, nonblank desktop: " + component)
    png = home_png(pixels)
    width, height = screenshot_size(png)
    verify_transport(owner)
    receipt = dict(component=component, guest_name=owner["name"], width=width, height=height,
                   captured_at=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                   sha256=hashlib.sha256(png).hexdigest())
    with tempfile.NamedTemporaryFile(dir=".", delete=False) as tmp:
        tmp.write(png)
    Path(tmp.name).replace(HOME_PNG)
    owner["home_preview"] = receipt
    save(owner)
    report("home_ready", file=str(HOME_PNG), **receipt)


def cache_home():
    try:
        capture_home()
    except (RuntimeError, subprocess.SubprocessError, OSError, ValueError) as error:
        # Boot readiness and Appium assertions have independent verdicts.
        report("home_unavailable", error=str(error)[:400])


def package_path():
    # pm path alone cannot distinguish a missing package from a dead binder.
    packages = shell("pm", "list", "packages", timeout=45).splitlines()
    check("package:android" in packages and all(s.startswith("package:") for s in packages),
          "Package inventory unavailable")
    if "package:" + PACKAGE not in packages:
        return None
    path = shell("pm", "path", PACKAGE)
    path = path.removeprefix("package:")
    check(re.fullmatch(r"/data/app/[a-zA-Z0-9_.+~=-]+/base\.apk", path), "Unexpected package location")
    check(shell("sha256sum", path).split() == [APK_SHA, path], "Installed APK does not match pinned version")
    return path


def confirm_slow_launch(result, timeout):
    # Pie can stop waiting for the first frame before TCG draws it. Do not
    # replay the force-stop/start, or accept a timeout as proof of launch.
    lines = result.splitlines()
    activity = PACKAGE + "/" + PACKAGE + ".ApiDemos"
    check(OWNER.is_file() and lines and lines[-1] == "Complete" and
          [s for s in lines if s.startswith("Status:")] == ["Status: timeout"] and
          [s for s in lines if s.startswith("Activity:")] in
          (["Activity: " + PACKAGE + "/.ApiDemos"], ["Activity: " + activity]) and
          not any(s.startswith(("Error", "Exception", "Failure")) for s in lines),
          "ApiDemos did not start: " + result[-250:])
    pid = json.loads(OWNER.read_text())["framework"]["pid"]
    deadline = time.monotonic() + min(timeout, 60)
    focused = False
    while time.monotonic() < deadline:
        ensure_awake()
        current = launcher_focused(activity)
        check(shell("pidof", "system_server", timeout=10) == pid, "Framework restarted during app launch")
        if current and focused:
            report("apk_launch_confirmed", activity=activity, system_server=pid)
            return
        focused = current
        time.sleep(1)
    raise RuntimeError("ApiDemos launch timed out without stable foreground")


def install(proc, timeout):
    if not package_path():
        try:
            check("Success" in adb("-s", SERIAL, "install", APK, timeout=480), "APK installation failed")
        except (subprocess.TimeoutExpired, RuntimeError):
            # A lost stream is not permission to issue the install twice. Only
            # a stable guest with the expected bytes can confirm the write.
            report("apk_install_unconfirmed")
            wait_android(proc, min(timeout, 360))
            if not package_path():
                raise
            report("apk_install_reconciled", sha256=APK_SHA)
        else:
            check(package_path(), "Installed package missing")
    if OWNER.is_file():
        ensure_awake()
    result = shell("am", "start", "-W", "-S", "-n", PACKAGE + "/.ApiDemos", timeout=150)
    if "Status: ok" not in result.splitlines():
        confirm_slow_launch(result, timeout)
    report("apk_started", apk=PACKAGE, sha256=APK_SHA)


def rpc(port, method, path, payload=None):
    # UiAutomator2 session deletion includes multiple guest ADB operations.
    timeout = 600 if path == "/session" else 120
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        conn.request(method, path, json.dumps(payload) if payload is not None else None,
                     {"Content-Type": "application/json"})
        response = conn.getresponse()
        value = json.load(response)["value"]
        check(response.status == 200, f"{method} {path} HTTP {response.status}: {str(value)[:400]}")
        return value
    finally:
        conn.close()


def require_framework(expected):
    if expected is None:  # An explicitly attached diagnostic has no owner receipt.
        return
    observed = ""
    try:
        observed = shell("pidof", "system_server", timeout=10, optional=True)
        check(observed == expected, "Framework restarted during check" if observed else
              "Framework unavailable during check")
    finally:
        if observed != expected:
            # Readiness belongs to this framework, not to the QEMU process.
            # Keep the slot, ports and process receipts for pause/recovery.
            owner = json.loads(OWNER.read_text())
            if owner.get("framework", {}).get("pid") == expected:
                owner.pop("framework")
                save(owner)
            report("framework_lost", expected_pid=expected, system_server=observed)


def exercise(port, rounds, framework=None):
    with socket.socket() as ui, socket.socket() as mjpeg:
        system_port, mjpeg_port = reserve(ui, SYSTEM_PORT), reserve(mjpeg, MJPEG_PORT)
    caps = {"platformName": "Android", "appium:automationName": "UiAutomator2", "appium:udid": SERIAL,
            "appium:systemPort": system_port, "appium:mjpegServerPort": mjpeg_port,
            "appium:adbPort": ADB_PORT, "appium:noReset": True, "appium:autoLaunch": False,
            "appium:skipUnlock": True, "appium:newCommandTimeout": 240, "appium:adbExecTimeout": 120000,
            "appium:uiautomator2ServerInstallTimeout": 300000, "appium:uiautomator2ServerLaunchTimeout": 180000}
    session = rpc(port, "POST", "/session", {"capabilities": {"alwaysMatch": caps}})
    sid = session["sessionId"]
    check(re.fullmatch("[a-zA-Z0-9_-]+", sid), "Unexpected session ID")
    root = "/session/" + sid

    def find(label):
        matches = rpc(port, "POST", root + "/elements", {"using": "accessibility id", "value": label})
        check(len(matches) == 1, "Missing or ambiguous UI element: " + label)
        return matches[0]["element-6066-11e4-a52e-4f735466cecf"]

    try:
        if OWNER.is_file():
            ensure_awake()
        active = rpc(port, "GET", root + "/appium/device/current_package")
        check(active == PACKAGE, "Unexpected foreground app: " + str(active))
        rect = rpc(port, "GET", root + "/window/rect")
        check(0 < rect["width"] < rect["height"], f"Expected a portrait Android window, got {rect}")
        rpc(port, "POST", root + "/timeouts", {"implicit": 30000})
        report("uiautomator2_ready", package=active, width=rect["width"], height=rect["height"],
               orientation="portrait")
        for i in range(1, rounds+1):
            if OWNER.is_file():
                ensure_awake()
            start = time.monotonic()
            app = find("App")
            require_framework(framework)
            rpc(port, "POST", root + "/element/" + app + "/click", {})
            find("Activity")
            png = base64.b64decode(rpc(port, "GET", root + "/screenshot"), validate=True)
            width, height = screenshot_size(png)
            require_framework(framework)
            Path("api-demos.png").write_bytes(png)
            rpc(port, "POST", root + "/back", {})
            find("App")
            report("round_passed", iteration=i, elapsed_ms=round(1000*(time.monotonic()-start)),
                   width=width, height=height, orientation="portrait")
    finally:
        primary = sys.exc_info()[1]
        closing = time.monotonic()
        try:
            rpc(port, "DELETE", root)
        except Exception as cleanup:
            report("session_cleanup_failed", detail=str(cleanup)[:240])
            if primary is not None:
                raise RuntimeError(f"{primary}; Appium cleanup also failed: {cleanup}") from primary
            raise RuntimeError(f"Appium session cleanup failed: {cleanup}") from cleanup
        report("session_closed", elapsed_ms=round(1000*(time.monotonic()-closing)))


# The probe alone holds the write end. Even SIGKILL or a harness timeout
# produces EOF in the supervisor. Keep the Appium leader unreaped until the
# final group signal so its PGID cannot be recycled between TERM and KILL.
APPIUM_SUPERVISOR = """
import os, signal, subprocess, sys, time
server = subprocess.Popen(sys.argv[1:], stdin=subprocess.DEVNULL, stdout=sys.stderr,
                          start_new_session=True)
try:
    print(server.pid, flush=True)
    sys.stdin.buffer.read(1)
finally:
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(server.pid, sig)
        except ProcessLookupError:
            break
        if sig == signal.SIGTERM:
            time.sleep(1)
    server.wait(timeout=3)
"""


@contextlib.contextmanager
def appium_server(appium, port):
    with Path("appium.log").open("wb") as log:
        guard = subprocess.Popen([sys.executable, "-IBS", "-c", APPIUM_SUPERVISOR,
                                  appium, "--address", "127.0.0.1", "--port", str(port)],
                                 stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log,
                                 start_new_session=True)
    try:
        check(select.select([guard.stdout], [], [], 10)[0], "Appium supervisor timeout")
        pid = guard.stdout.readline(32).strip()
        check(pid.isdigit() and int(pid) > 1, "Appium failed to start; inspect appium.log")
        yield int(pid)
    finally:
        guard.stdin.close()
        guard.stdout.close()
        check(guard.wait(timeout=7) == 0, "Appium shutdown not confirmed")


def test(args, proc):
    verify(ISO, ISO_SHA)
    verify(APK, APK_SHA)
    wait_android(proc, args.timeout)
    framework = None
    if OWNER.is_file():
        configure_display()
        wait_android(proc, args.timeout)
        prepare_check_ui()
        framework = json.loads(OWNER.read_text())["framework"]["pid"]
    install(proc, args.timeout)
    os.environ.setdefault("ANDROID_HOME", "/usr/lib/android-sdk")
    os.environ.setdefault("ANDROID_SDK_ROOT", os.environ["ANDROID_HOME"])
    os.environ.setdefault("JAVA_HOME", "/usr/lib/jvm/java-21-openjdk-amd64")
    if Path("drivers").is_dir():
        os.environ.setdefault("APPIUM_HOME", str(Path("drivers").resolve()))
    appium = Path("tools/node_modules/.bin/appium")
    if not appium.is_file():
        appium = shutil.which("appium")
    check(appium, "Missing Appium")
    with socket.socket() as sock:
        port = reserve(sock, APPIUM_PORT)
    with appium_server(appium, port) as pid:
        for _ in range(120):
            process(pid)
            try:
                if listener(pid, port) and rpc(port, "GET", "/status").get("ready"):
                    break
            except (OSError, http.client.HTTPException):
                pass
            time.sleep(0.5)
        else:
            raise RuntimeError("Appium timeout")
        exercise(port, args.rounds, framework)
    if args.attach_pid is None:
        require_framework(framework)
        cache_home()
    report("passed", rounds=args.rounds)


def manage(args):
    action = {"start":"boot", "wake":"resume", "close":"stop"}.get(args.action, args.action)
    if args.attach_pid is not None:
        check(action == "test" and not OWNER.exists(), "Only test may attach to an explicitly supplied diagnostic PID")
        proc = guest_process()
        check(int(proc.name) == args.attach_pid, "Wrong diagnostic PID")
        test(args, proc)
        return "passed"
    if action == "boot":
        return boot()
    if action == "rebind":
        return rebind_ports()
    owner = read_owner()
    check(owner["identity"] == identity(), "Slot directory or ports changed")
    check_disk(owner)
    if action in ("status", "stop"):
        if owner["state"] in ("started", "stopping") or (
                owner["state"] == "starting" and (owner.get("guest") or not any(runtime_paths()))):
            reconcile_exit(owner)
        if owner["state"] == "starting":
            check(owner.get("adb") and still_running(owner["adb"]), "Unconfirmed startup ADB")
            confirm_start(owner)
    if owner["state"] == "stopped" and action in ("status", "stop"):
        check(not any(runtime_paths()), "Unconfirmed QEMU shutdown")
        return "stopped"
    check(owner["state"] == "started", "Unconfirmed previous start")
    proc = guest_process()
    check(process(int(proc.name)) == owner["guest"], "QEMU identity changed")
    if action != "stop":
        verify_resources(proc, owner)
    adb_pid = owner["adb"]["pid"]
    check(process(adb_pid) == owner["adb"] and listener(adb_pid, ADB_PORT), "ADB server changed")
    state = qmp(owner, action)
    if state == "stopped":
        owner["state"] = "stopping"
        save(owner)
        close_private_adb(owner["adb"])
        for _ in range(100):
            if not still_running(owner["guest"]):
                reconcile_exit(owner)
                return state
            time.sleep(0.1)
        raise RuntimeError("QEMU exit not confirmed")
    if state == "paused":
        check(action not in ("test", "home", "warm"), "Resume the paused guest first")
        return state
    if action == "test":
        test(args, proc)
        return "passed"
    if action == "home":
        check(online(), "Android is not ready for HOME")
        capture_home()
        return "ready"
    try:
        if not online(cold=action == "warm"):
            if action == "warm":
                time.sleep(max(0, COLD_PROBE_FLOOR - (time.monotonic() - START)))
            return "starting"
        if action == "warm" and not owner.get("home_preview"):
            prepare_check_ui()
            cache_home()
        return "ready"
    except subprocess.TimeoutExpired:
        prepare_ethernet()
        return "starting"


def main():
    global SERIAL, ADB_PORT, APPIUM_PORT, SYSTEM_PORT, MJPEG_PORT
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=("boot", "start", "status", "test", "home", "warm", "rebind",
                                           "pause", "wake", "resume", "stop", "close"))
    parser.add_argument("--workdir", type=Path, default=Path.cwd())
    parser.add_argument("--serial", default=SERIAL)
    parser.add_argument("--adb-port", type=int, default=ADB_PORT)
    parser.add_argument("--appium-port", type=int, default=0)
    parser.add_argument("--system-port", type=int, default=0)
    parser.add_argument("--mjpeg-port", type=int, default=0)
    parser.add_argument("--attach-pid", type=int)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--timeout", type=int, default=1200, help="Android boot wait in seconds")
    args = parser.parse_args()
    check(args.rounds > 0 and args.timeout > 0, "positive rounds and timeout required")
    check(re.fullmatch(r"127\.0\.0\.1:[1-9][0-9]{3,4}", args.serial), "expected a loopback ADB serial")
    ports = [args.adb_port, int(args.serial.split(":")[1])]
    ports.extend(p for p in (args.appium_port, args.system_port, args.mjpeg_port) if p)
    check(len(set(ports)) == len(ports) and all(1024 <= p <= 65535 and p != 5037 for p in ports), "invalid port assignment")
    SERIAL, ADB_PORT, APPIUM_PORT = args.serial, args.adb_port, args.appium_port
    SYSTEM_PORT, MJPEG_PORT = args.system_port, args.mjpeg_port
    os.umask(0o077)
    os.chdir(args.workdir)
    for name in ("ADB_SERVER_SOCKET", "ANDROID_ADB_SERVER_ADDRESS", "ANDROID_ADB_SERVER_PORT", "ANDROID_SERIAL", "ADB_VENDOR_KEYS"):
        os.environ.pop(name, None)
    with Path(".android-probe.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        state = manage(args)
        pid = int(Path("qemu.pid").read_text()) if state != "stopped" else None
        resources = {}
        if pid and args.attach_pid is None:
            owner = json.loads(OWNER.read_text())
            resources = resource_receipt(owner)
        return dict(ok=True, state=state, pid=pid, **identity(), **resources)


if __name__ == "__main__":
    try:
        result = main()
    except Exception as error:
        result = dict(ok=False, state="failed", error=str(error) or type(error).__name__)
    print(json.dumps(dict(backend="android-x86-tcg", events=EVENTS, **result)))
    raise SystemExit(0 if result["ok"] else 1)
