"""Resolve and run a trusted local ARM64 Simulator .app without installing it."""
import mmap
import os
from pathlib import Path
import plistlib
import re
import stat
import struct
import sys
from xml.parsers.expat import ExpatError

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from dyld_aot import arm_slice

PLATFORMS = {7: "iPhoneSimulator", 8: "AppleTVSimulator", 9: "WatchSimulator", 12: "XRSimulator"}


def open_regular(path, *, parent=None, expected=None):
    # Do not follow a symlink or block opening a FIFO swapped in after
    # validation. Compare the opened object to the one that was selected.
    before = expected or os.stat(path, dir_fd=parent, follow_symlinks=False)
    if not stat.S_ISREG(before.st_mode) or before.st_mode & 0o6000:
        raise ValueError(f"expected a regular non-setuid file: {path}")
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=parent)
    f = os.fdopen(fd, "rb")
    try:
        st = os.fstat(fd)
        if not os.path.samestat(before, st) or not stat.S_ISREG(st.st_mode) or st.st_mode & 0o6000:
            raise ValueError(f"file changed while opening: {path}")
    except BaseException:
        f.close()
        raise
    return f


def read_info(path):
    with open_regular(path) as f:
        raw = f.read((4 << 20) + 1)
    if len(raw) > 4 << 20:
        raise ValueError("Info.plist too large")
    return plistlib.loads(raw)


def simulator_platform(image, expected=2):
    with open_regular(image) as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        begin, size = arm_slice(data)
        magic, cpu, _, kind, count, nbytes = struct.unpack_from("<6I", data, begin)
        if ((magic, cpu, kind) != (0xfeedfacf, 0x100000c, expected) or size < 32 + nbytes
                or count > 65536 or count * 8 > nbytes):
            raise ValueError("expected an ARM64 Mach-O " + ("executable" if expected == 2 else "bundle"))
        p, end = begin + 32, begin + 32 + nbytes
        platform = None
        for _ in range(count):
            if p + 8 > end:
                raise ValueError("truncated load command")
            cmd, n = struct.unpack_from("<II", data, p)
            if n < 8 or n % 8 or p + n > end:
                raise ValueError("invalid load command")
            if cmd == 0x32:  # LC_BUILD_VERSION
                if n < 24 or platform is not None:
                    raise ValueError("invalid build platform")
                platform, = struct.unpack_from("<I", data, p + 8)
            if cmd in (0x21, 0x2c) and (n < 20 or struct.unpack_from("<I", data, p + 16)[0]):
                raise ValueError("expected an unencrypted development build")
            p += n
        if p != end or platform not in PLATFORMS:
            raise ValueError("expected a Simulator build for iOS, tvOS, watchOS or visionOS")
        return PLATFORMS[platform]


def regular(root, name):
    if (not isinstance(name, str) or not name or name in (".", "..") or "/" in name
            or any(ord(c) < 32 or ord(c) == 127 for c in name)):
        raise ValueError("invalid CFBundleExecutable")
    path = root / name
    st = path.lstat()
    if not stat.S_ISREG(st.st_mode) or not st.st_size or st.st_mode & 0o6000:
        raise ValueError(f"expected a regular non-setuid file: {name}")
    return path


def executable(bundle, *, tests=False):
    root = Path(bundle).resolve(strict=True)
    suffix, package, kind = (".xctest", "BNDL", 8) if tests else (".app", "APPL", 2)
    if not root.is_dir() or root.suffix.lower() != suffix:
        raise ValueError(f"expected a {suffix} directory")
    info = regular(root, "Info.plist")
    cfg = read_info(info)
    if not isinstance(cfg, dict) or cfg.get("CFBundlePackageType", package) != package:
        raise ValueError(f"expected {package} in Info.plist")
    image = regular(root, cfg.get("CFBundleExecutable"))
    platform = simulator_platform(image, kind)
    allowed = cfg.get("CFBundleSupportedPlatforms")
    if allowed is not None and (not isinstance(allowed, list) or platform not in allowed):
        raise ValueError("Info.plist platform differs from Mach-O")
    return image


def container_directory(image, root):
    """Select the per-bundle host directory, never a guest-supplied path."""
    identifier = read_info(image.parent / "Info.plist").get("CFBundleIdentifier")
    if (not isinstance(identifier, str) or len(identifier) > 255 or
            not re.fullmatch(r"[A-Za-z0-9-]+(?:[.][A-Za-z0-9-]+)*", identifier)):
        raise ValueError("app data needs a valid CFBundleIdentifier")
    root = Path(root)
    if root.is_symlink():
        raise ValueError("app data root must not be a symbolic link")
    root = root.resolve()
    folder = root / identifier
    if folder == image.parent or image.parent in folder.parents or folder in image.parents:
        raise ValueError("app data must be separate from the app bundle")
    root.mkdir(mode=0o700, parents=True, exist_ok=True)
    folder.mkdir(mode=0o700, exist_ok=True)
    st = folder.lstat()
    if not stat.S_ISDIR(st.st_mode) or st.st_uid != os.geteuid() or st.st_mode & 0o077:
        raise ValueError("expected a private app data directory owned by the current user")
    return str(folder)


def main():
    # arm64host already parsed the flags. Replace only the explicit --app
    # and its operand, leaving every argument (including empty ones) intact.
    pos, _, option = sys.argv[1].partition(':')
    pos, args = int(pos), sys.argv[2:]
    if pos < 0 or pos + 1 >= len(args) or args[pos] != "--app":
        raise ValueError("usage: bloodx86sim exec [OPTIONS] --app BUNDLE.app [ARG ...]")
    image = executable(args[pos+1])
    if option and int(option):
        end = int(option)
        if not 2 <= end <= pos or args[end-2] != "--data-dir":
            raise ValueError("invalid app data argument")
        args[end-2:end] = ["--app-container", container_directory(image, args[end-1])]
    os.environ["BLOODX86SIM_APP_IMAGE"] = str(image)
    args[pos:pos+2] = ["--", str(image)]
    host = HERE / "arm64host"
    os.execv(host, [str(host), *args])


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, IndexError, struct.error, plistlib.InvalidFileException, ExpatError) as exc:
        sys.exit(f"arm64host: {exc}")
