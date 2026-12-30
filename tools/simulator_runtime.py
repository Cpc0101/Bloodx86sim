"""Inspect and import trusted Apple Simulator runtimes offline."""
import argparse
from contextlib import ExitStack
import ctypes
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
import tempfile
from xml.parsers.expat import ExpatError

from runtime_image import unpack
from dyld_aot import CACHE, arm_slice, mappings, program_jobs, runtime_root

PLATFORMS = {"iphone os": "ios", "ios": "ios", "apple tvos": "tvos", "tvos": "tvos",
             "watch os": "watchos", "watchos": "watchos", "xros": "xros", "visionos": "xros"}
VERSION = Path("System/Library/CoreServices/SystemVersion.plist")
APP = Path(os.environ.get("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
BUILDER = "x86sim-dsc-builder"


def regular(root, relative):
    path = root / relative
    if not path.resolve(strict=True).is_relative_to(root) or not path.is_file():
        raise ValueError(f"expected a file inside RuntimeRoot: {relative}")
    return path


def dyld_project(root):
    # Older dyld_sim checks each on-disk dylib's inode and mtime. It
    # cannot use a cache produced with -dylibs_removed_in_mastering.
    with (root / "usr/lib/dyld_sim").open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        offset, size = arm_slice(data)
        match = re.compile(rb"PROJECT:dyld-([0-9]{1,8})").search(data, offset, offset + size)
        return int(match[1]) if match else None


def cache_files(root):
    """Return validated cache parts and whether they record on-disk identities."""
    cache = root / CACHE
    if cache.parent.resolve() != cache.parent:
        raise ValueError("unexpected link in dyld cache directory")
    if not os.path.lexists(cache):
        if any(cache.parent.glob(cache.name + ".*")):
            raise ValueError("missing main file of split dyld cache")
        return set(), False
    regular(root, CACHE)
    with ExitStack() as stack:
        table = mappings(stack, cache, declared_only=True)
        paths = {entry[3] for entry in table}
        data = next(entry[4] for entry in table if entry[3] == cache)
        header, = struct.unpack_from("<I", data, 16)
        start, count = struct.unpack_from("<II", data, 448 if header >= 456 else 24)
        if not count or start < header or start + count * 32 > len(data):
            raise ValueError("invalid dyld cache image table")
        recorded = any(struct.unpack_from("<Q", data, start + i * 32 + 16)[0] for i in range(count))
        return paths, recorded


def inspect(root):
    version_file = regular(root, VERSION)
    if version_file.stat().st_size > 1 << 20:
        raise ValueError("oversize SystemVersion.plist")
    with version_file.open("rb") as f:
        metadata = plistlib.load(f)
    if not isinstance(metadata, dict):
        raise ValueError("invalid SystemVersion.plist")
    platform = PLATFORMS.get(str(metadata.get("ProductName")).lower().removesuffix(" simulator"))
    version = metadata.get("ProductVersion")
    build = metadata.get("ProductBuildVersion")
    if (not platform or not isinstance(version, str) or not isinstance(build, str)
            or not re.fullmatch(r"[0-9]{1,3}(?:\.[0-9]{1,3}){1,3}", version)
            or not re.fullmatch(r"[A-Za-z0-9]{1,32}", build)):
        raise ValueError("invalid platform, version or build in SystemVersion.plist")
    for relative in ("usr/lib/dyld_sim", "sbin/launchd_sim"):
        image = regular(root, relative)
        if next(program_jobs(image), None) is None:
            raise ValueError(f"no ARM64 executable code in {relative}")
    project = dyld_project(root)
    old = project is not None and project < 1376
    parts, recorded = cache_files(root)
    info = dict(platform=platform, version=version, build=build, architecture="arm64",
                cacheFiles=len(parts), runtimeRoot=str(root))
    if not parts or old or recorded:
        info["cacheBuilder"] = BUILDER + ("-1323" if old else "")
    return info


def find_builder(name):
    key = name.upper().replace("-", "_")
    override = os.getenv(key)
    tool = APP / "bin" / name
    if override:
        tool = Path(override)
    elif not tool.is_file() and (found := shutil.which(name)):
        tool = Path(found)
    if not tool.is_file() or not os.access(tool, os.X_OK):
        raise ValueError(f"cache requires {name}, set {key} or BX_APP")
    return tool.resolve()


def build_cache(root, builder, old):
    # Build after copying. Renaming the enclosing installation on this
    # filesystem keeps the newly recorded inodes intact.
    path = root / CACHE.parent
    if path.resolve() != path:
        raise ValueError("unexpected link in dyld cache directory")
    path.mkdir(parents=True, exist_ok=True)
    args = [builder, "-arch", "arm64"]
    if not old:
        args.append("-dylibs_removed_in_mastering")
    prefix = Path(os.getenv("X86SIM_PREFIX", APP / "darling"))
    libs = Path(os.getenv("X86SIM_DSC_HOST_LIBS_DIR", prefix / "libexec/darling/usr/lib/system"))
    if (libs / "libsystem_kernel.dylib").is_file():
        args.extend(["-host_libs_dir", libs.resolve()])
    args.extend(["-root", root, "-cache_dir", path, "-force"])
    with (root.parent / "dsc-builder.log").open("w+b") as log:
        result = subprocess.run(args, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        if result.returncode:
            log.seek(max(0, log.tell() - 4096))
            raise ValueError(f"dyld cache build failed ({result.returncode}): "
                             + log.read().decode(errors="replace").strip())
    parts, recorded = cache_files(root)
    if not parts or (old and not recorded):
        raise ValueError("builder produced no usable dyld cache")
    return len(parts)


def copy_root(src, dst, root, links, skip, move):
    # Absolute guest links are relative to the guest's filesystem, never
    # the Linux host. Do not dereference links during the copy.
    dst.mkdir()
    with os.scandir(src) as entries:
        for item in entries:
            path = dst / item.name
            if skip and Path(item.path) in skip:
                continue
            if item.is_symlink():
                target = os.readlink(item.path)
                if os.path.isabs(target):
                    target = os.path.relpath(root / target.lstrip("/"), dst)
                if not Path(os.path.normpath(dst / target)).is_relative_to(root):
                    raise ValueError(f"link escapes RuntimeRoot: {item.path}")
                path.symlink_to(target)
                links.append(path)
            elif item.is_dir(follow_symlinks=False):
                copy_root(item.path, path, root, links, skip, move)
            elif item.is_file(follow_symlinks=False):
                source = item.stat(follow_symlinks=False)
                if move:
                    os.rename(item.path, path)
                else:
                    shutil.copyfile(item.path, path)
                path.chmod(source.st_mode & 0o777)
                os.utime(path, ns=(source.st_atime_ns, source.st_mtime_ns))
            else:
                raise ValueError(f"unsupported file in runtime: {item.path}")


def install(root, data, *, no_build=False, move=False):
    info = inspect(root)
    directory = data.resolve() / "runtimes"
    if directory.is_symlink() or directory.is_relative_to(root):
        raise ValueError("unsafe destination for runtime import")
    name = "{platform}-{version}-{build}-arm64".format(**info)
    dest = directory / name
    if os.path.lexists(dest):
        raise ValueError(f"runtime destination already exists: {dest}")
    builder = None
    skip = set()
    if "cacheBuilder" in info:
        if no_build:
            raise ValueError("runtime requires a new cache, --no-build-cache was specified")
        builder = find_builder(info["cacheBuilder"])
        if info["cacheFiles"]:
            skip, _ = cache_files(root)
            skip.update(root / (str(CACHE) + suffix) for suffix in (".map", ".atlas", ".symbols"))
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory, prefix=".import-") as tmp:
        stage = Path(tmp) / name
        # dyld_sim strips the bundle suffix from canonical paths. Without
        # this layout x86Sim moves the tree on first device creation.
        resources = stage / "extracted/Library/Developer/CoreSimulator/Profiles/Runtimes" / (
            name + ".simruntime") / "Contents/Resources"
        resources.mkdir(parents=True)
        copy = resources / "RuntimeRoot"
        links = []
        copy_root(root, copy, copy, links, skip, move)
        # Recheck after all links exist. A link through a second link
        # followed by ".." can climb further than its lexical path.
        for path in links:
            if not path.resolve().is_relative_to(copy):
                raise ValueError(f"link escapes RuntimeRoot: {path.relative_to(copy)}")
        (stage / "RuntimeRoot").symlink_to(copy.relative_to(stage))
        metadata = ["profile.plist", "RuntimeVersion.plist"]
        if root.parent.name == "Resources" and root.parent.parent.name == "Contents":
            metadata.append("../Info.plist")
        for relative in metadata:
            src = root.parent / relative
            if src.is_file() and not src.is_symlink():
                shutil.copyfile(src, resources / relative)
        if builder:
            info["cacheFiles"] = build_cache(copy, builder, info["cacheBuilder"].endswith("-1323"))
        copied = inspect(copy)
        for key in ("platform", "version", "build", "architecture", "cacheFiles"):
            if info[key] != copied[key]:
                raise ValueError("runtime metadata changed during import")
        # Linux renameat2(RENAME_NOREPLACE) also protects empty directories
        # created by another importer or a concurrent backend download.
        libc = ctypes.CDLL(None, use_errno=True)
        if libc.renameat2(-100, os.fsencode(stage), -100, os.fsencode(dest), 1):
            err = ctypes.get_errno()
            raise OSError(err, os.strerror(err), str(dest))
    return dict(info, runtimeRoot=str(dest / "RuntimeRoot"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("inspect").add_argument("path", type=Path)
    add = commands.add_parser("import")
    add.add_argument("path", type=Path)
    add.add_argument("--data", type=Path, default=os.getenv("X86SIM_ROOT") or os.getenv("X86SIM_DATA"),
                     help="x86Sim data directory containing runtimes/")
    add.add_argument("--no-build-cache", action="store_true", help="require a portable prebuilt dyld cache")
    args = parser.parse_args()
    if args.action == "import" and not args.data:
        parser.error("specify --data or set X86SIM_ROOT / X86SIM_DATA")
    if args.path.suffix.lower() == ".dmg":
        image = args.path.resolve(strict=True)
        parent = None
        if args.action == "import":
            parent = args.data.resolve()
            parent.mkdir(parents=True, exist_ok=True)
            # Keep extraction and import on one filesystem so the large
            # cache files can be moved even with a separate runtimes mount.
            runtimes = parent / "runtimes"
            if runtimes.is_symlink():
                raise ValueError("unsafe destination for runtime import")
            if runtimes.is_dir():
                parent = runtimes
        with tempfile.TemporaryDirectory(dir=parent, prefix=".unpack-") as tmp:
            root = unpack(image, Path(tmp).resolve(), APP)
            if args.action == "inspect":
                result = dict(inspect(root), runtimeRoot=None, image=str(image))
            else:
                result = install(root, args.data, no_build=args.no_build_cache, move=True)
    else:
        root = runtime_root(args.path)
        result = (inspect(root) if args.action == "inspect" else
                  install(root, args.data, no_build=args.no_build_cache))
    print(json.dumps(result))


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, struct.error, plistlib.InvalidFileException, ExpatError) as exc:
        sys.exit(f"runtime: {exc}")
