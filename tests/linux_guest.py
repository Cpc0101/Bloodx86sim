"""Build an ephemeral initramfs and boot it offline, without host mounts or KVM."""
import argparse
import os
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
GUEST = ROOT / "tests/guest"


def system_libs(binaries):
    # ldd is only used on the trusted installed launchers and local build.
    libs = set()
    for binary in binaries:
        listing = subprocess.check_output(["ldd", binary], text=True,
                                          env={"PATH": os.defpath, "LC_ALL": "C"})
        for line in listing.splitlines():
            if "=> not found" in line:
                raise ValueError(f"missing dependency of {binary}: {line.strip()}")
            path = line.split(" => ")[-1].strip().split(" (0x")[0]
            if path.startswith("/"):
                libs.add(Path(path))
    return libs


def app_runtime(root):
    """Copy just the installed Python standard library and CLI app modules."""
    interpreter = Path("/usr/bin/python3")
    if not interpreter.exists():
        interpreter = Path(shutil.which("python3"))
    scripts = ("app_control", "app_session", "app_build", "app_coverage", "test_bundle", "guest_app", "dyld_aot")
    for name in scripts:
        shutil.copyfile(ROOT / f"target/{name}.py", root / f"bin/{name}.py")
    probe = """import sys, sysconfig, pathlib
sys.path.insert(0, sys.argv[1])
import app_control, test_bundle, app_build
print(sysconfig.get_path('stdlib'))
for module in tuple(sys.modules.values()):
    path = getattr(module, '__file__', None)
    if path and path.endswith('.so'):
        print(path)
"""
    paths = subprocess.check_output([interpreter, "-I", "-S", "-c", probe, ROOT / "target"],
                                    text=True).splitlines()
    lib = Path(paths[0])
    dest = root / "usr/lib" / lib.name
    for directory, children, files in os.walk(lib):
        children[:] = [name for name in children if name not in {
            "__pycache__", "site-packages", "dist-packages", "test", "tests", "idlelib", "ensurepip"}]
        for name in files:
            if not name.endswith(".py") or name in {"sitecustomize.py", "usercustomize.py"}:
                continue
            src = Path(directory) / name
            if src.is_symlink():
                continue
            target = dest / src.relative_to(lib)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, target)
    modules = [Path(name) for name in paths[1:]]
    for src in modules:
        if src.parent.name != "lib-dynload" or not src.is_relative_to(lib):
            raise ValueError(f"unexpected Python extension {src}")
        (dest / "lib-dynload").mkdir(exist_ok=True)
        shutil.copyfile(src, dest / "lib-dynload" / src.name)
    for src in system_libs([interpreter, *modules]):
        target = root / src.relative_to("/")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, target)
    shutil.copy(interpreter, root / "usr/bin/python3")


def prepare(root, args):
    for name in ("bin", "sbin", "usr/bin", "usr/sbin", "etc", "proc", "sys", "dev",
                 "tmp", "root", "home", "run", "var/log", "var/tmp", "fixtures"):
        (root / name).mkdir(parents=True)
    shutil.copyfile(args.busybox, root / "bin/busybox")
    (root / "bin/sh").symlink_to("busybox")
    for name in ("arm64host", "bloodx86sim"):
        shutil.copyfile(ROOT / "target" / name, root / "bin" / name)
    (root / "etc/passwd").write_text("root:x:0:0:root:/root:/bin/sh\ntest:x:1000:1000:test:/home/test:/bin/sh\n")
    (root / "etc/group").write_text("root:x:0:\ntest:x:1000:\n")
    (root / "etc/hosts").write_text("127.0.0.1 localhost linux\n")


def pack(root):
    # The installer's umask can be 077. The guest test runs as uid 1000.
    names = []
    for file in [root, *root.rglob("*")]:
        rel = file.relative_to(root)
        names.append(os.fsencode(rel))
        mode = file.lstat().st_mode
        if stat.S_ISLNK(mode):
            continue
        if not (stat.S_ISDIR(mode) or stat.S_ISREG(mode)):
            raise ValueError(f"unsupported guest file: {rel}")
        executable = (stat.S_ISDIR(mode) or mode & 0o111 or rel.parts[0] in ("bin", "fixtures")
                      or rel.name in ("init", "run-test") or rel.name.startswith("ld-linux"))
        file.chmod(0o755 if executable else 0o644)
    archive = root.parent / "root.cpio"
    with archive.open("wb") as stream:
        subprocess.run(["cpio", "--null", "-o", "--quiet", "-H", "newc", "--owner=0:0"],
                       cwd=root, input=b"\0".join(sorted(names)) + b"\0", stdout=stream, check=True)
    return archive


def run_guest(description, populate, verify, memory, timeout, app=None):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--kernel", type=Path, default=os.getenv("BX_KERNEL"))
    parser.add_argument("--bios", type=Path, default=os.getenv("BX_BIOS"))
    parser.add_argument("--firmware", type=Path, default=os.getenv("BX_QEMU_DATA"))
    parser.add_argument("--busybox", type=Path, default=os.getenv("BX_BUSYBOX") or shutil.which("busybox"))
    if app:
        parser.add_argument("--app", type=Path, default=app)
    parser.add_argument("--timeout", type=int, default=timeout)
    args = parser.parse_args()
    if not args.kernel or not args.busybox or args.timeout < 1:
        parser.error("set BX_KERNEL to a Linux bzImage and BX_BUSYBOX to static busybox, timeout must be positive")
    with tempfile.TemporaryDirectory(prefix="bx-guest-") as tmp:
        root = Path(tmp) / "root"
        populate(root, args)
        archive = pack(root)
        cmd = ["qemu-system-x86_64", "-nodefaults", "-no-user-config", "-nographic",
               "-nic", "none", "-monitor", "none", "-serial", "stdio", "-no-reboot",
               "-accel", "tcg", "-cpu", "max", "-machine", "pc", "-smp", "2", "-m", str(memory),
               "-kernel", args.kernel, "-initrd", archive, "-append", "console=ttyS0,115200 panic=1 quiet"]
        if args.bios:
            cmd.extend(["-bios", args.bios])
        if args.firmware:
            cmd.extend(["-L", args.firmware])
        result = subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                text=True, errors="replace", timeout=args.timeout)
        print(result.stdout, end="")
        result.check_returncode()
        verify(result.stdout)
