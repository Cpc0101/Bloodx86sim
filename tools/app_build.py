"""Compile trusted Objective-C/C sources with the local ARM64 guest libraries."""
import ctypes
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import stat
import subprocess
import tempfile
from xml.parsers.expat import ExpatError

from guest_app import executable, open_regular, read_info

HERE = Path(__file__).resolve().parent
SDK = HERE.parent / "guest"
LIB = HERE / "guest"
FRAMEWORKS = ("UIKit", "Foundation", "CoreFoundation", "CoreGraphics", "IOSurface")
DYLIBS = ("libobjc.A.dylib", "libunwind.dylib", "libsystem_blocks.dylib", "libxpc.dylib")


def arguments(parser):
    parser.add_argument("sources", type=Path, nargs="+", metavar="SOURCE")
    parser.add_argument("-o", "--output", type=Path, required=True, metavar="BUNDLE.app|TESTS.xctest")
    parser.add_argument("--info-plist", type=Path, metavar="FILE", help="use existing bundle metadata")
    parser.add_argument("--bundle-identifier", help="override the bundle identifier")
    parser.add_argument("--resources", type=Path, metavar="DIR", help="copy regular files into Resources/")
    parser.add_argument("-I", "--include", action="append", default=[], type=Path, metavar="DIR")
    parser.add_argument("--no-arc", action="store_true", help="use manual reference counting for .m files")
    parser.add_argument("--coverage", action="store_true", help="enable Clang source coverage for app test")
    parser.add_argument("--debug", action="store_true", help="compile without optimization and retain debug info")


def metadata(args, tests):
    kind = "BNDL" if tests else "APPL"
    info = {}
    if args.info_plist:
        try:
            info = read_info(args.info_plist)
        except (plistlib.InvalidFileException, ExpatError, RecursionError, IndexError, KeyError) as exc:
            raise ValueError("invalid Info.plist") from exc
    if not isinstance(info, dict) or info.setdefault("CFBundlePackageType", kind) != kind:
        raise ValueError(f"expected {kind} in Info.plist")
    if info.setdefault("CFBundleSupportedPlatforms", ["iPhoneSimulator"]) != ["iPhoneSimulator"]:
        raise ValueError("the local libraries target iPhoneSimulator")
    name = info.setdefault("CFBundleExecutable", args.output.stem)
    if (not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9 _.-]{0,126}", name)
            or name.lower() in ("info.plist", "resources")):
        raise ValueError("invalid executable name")
    if args.bundle_identifier is not None:
        info["CFBundleIdentifier"] = args.bundle_identifier
    identifier = info.setdefault("CFBundleIdentifier", "org.bloodx86sim." + re.sub(r"[^a-zA-Z0-9-]+", "-", name))
    if not isinstance(identifier, str) or not re.fullmatch(r"[A-Za-z0-9-]+(?:[.][A-Za-z0-9-]+)*", identifier):
        raise ValueError("invalid bundle identifier")
    info.setdefault("CFBundleName", name)
    info.setdefault("CFBundleDisplayName", name)
    info.setdefault("CFBundleShortVersionString", "1.0")
    info.setdefault("CFBundleVersion", "1")
    info.setdefault("MinimumOSVersion", "17.0")
    return info


def copy_resources(root, dest):
    # Only explicit resources. Project files, signing identities and sibling
    # directories are never implicitly packaged. Keep limits in sync with
    # runtime/resources.c.
    count = total = 0

    def visit(src, out, depth, parent=None, expected=None):
        nonlocal count, total
        if depth > 16:
            raise ValueError("resource nesting exceeds 16 levels")
        fd = os.open(src, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
        try:
            if expected and not os.path.samestat(expected, os.fstat(fd)):
                raise ValueError(f"resource directory changed: {src}")
            out.mkdir()
            names = []
            with os.scandir(fd) as entries:
                for item in entries:
                    count += 1
                    if count > 192:
                        raise ValueError("more than 192 resource entries")
                    names.append(item.name)
            for name in sorted(names):
                path = out / name
                st = os.stat(name, dir_fd=fd, follow_symlinks=False)
                if stat.S_ISDIR(st.st_mode):
                    visit(name, path, depth + 1, fd, st)
                    continue
                with open_regular(name, parent=fd, expected=st) as f, path.open("xb") as g:
                    total += st.st_size
                    if st.st_size > 32 << 20 or total > 128 << 20:
                        raise ValueError("resource exceeds 32 MiB per file or 128 MiB total")
                    remaining = st.st_size
                    while remaining:
                        chunk = f.read(min(remaining, 65536))
                        if not chunk:
                            raise ValueError(f"short resource read: {name}")
                        g.write(chunk)
                        remaining -= len(chunk)
                    if f.read(1) or os.fstat(f.fileno()).st_ctime_ns != st.st_ctime_ns:
                        raise ValueError(f"resource changed while copying: {name}")
        finally:
            os.close(fd)

    visit(root, dest, 0)


def publish(directory, output):
    # Linux renameat2 atomically refuses a competing target, even if it is
    # an empty directory created between validation and the final link.
    rename = ctypes.CDLL(None, use_errno=True).renameat2
    rename.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint]
    if rename(-100, os.fsencode(directory), -100, os.fsencode(output), 1):
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err), str(output))


def run(args):
    output = args.output.absolute()
    tests = output.suffix == ".xctest"
    if not tests and output.suffix != ".app":
        raise ValueError("--output must end in .app or .xctest")
    if os.path.lexists(output):
        raise ValueError(f"output already exists: {output}")
    info = metadata(args, tests)
    clang, ld = shutil.which("clang"), shutil.which("ld64.lld")
    if not clang or not ld:
        raise ValueError("install clang and ld64.lld to build a Simulator bundle")
    libs = (("XCTest",) if tests else ()) + FRAMEWORKS + DYLIBS
    for file in [SDK / "libSystem.tbd", SDK / "UIKit/UIKit.h", *(LIB / n for n in libs)]:
        if not file.is_file():
            raise ValueError("missing local guest SDK, run make app-sdk")
    flags = [clang, "-target", "arm64-apple-ios17.0-simulator", "-ffreestanding",
             "-fno-stack-protector", "-fblocks", "-funwind-tables", "-fno-omit-frame-pointer",
             "-Wall", "-Wextra", "-I", SDK]
    flags.extend(["-g", "-O0"] if args.debug else ["-Oz"])
    for path in args.include:
        if not path.is_dir():
            raise ValueError(f"expected include directory: {path}")
        flags.extend(["-I", path.resolve()])
    if args.resources and output.resolve().is_relative_to(args.resources.resolve()):
        raise ValueError("output directory must be outside the resource tree")
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".bx-build-") as tmp:
        work = Path(tmp)
        stage = work / output.name
        stage.mkdir()
        binary = stage / info["CFBundleExecutable"]
        objects = []
        for i, source in enumerate(args.sources):
            if source.suffix not in (".c", ".m", ".s", ".S") or not source.is_file():
                raise ValueError(f"expected a .c, .m, .s or .S source: {source}")
            obj = work / f"{i}.o"
            extra = ["-std=c11"] if source.suffix in (".m", ".c") else []
            if args.coverage and extra:
                extra.extend(["-fprofile-instr-generate", "-fcoverage-mapping", "-fprofile-update=atomic"])
            if source.suffix == ".m":
                extra.extend(["-fobjc-exceptions", "-fexceptions", "-fno-objc-arc" if args.no_arc else "-fobjc-arc"])
            subprocess.run([*flags, *extra, "-c", source.resolve(), "-o", obj], check=True)
            objects.append(obj)
        if args.coverage:
            if not any(src.suffix in (".c", ".m") for src in args.sources):
                raise ValueError("--coverage requires C or Objective-C sources")
            obj = work / "coverage.o"
            entry = "bx_test_profile" if tests else "bx_app_profile"
            subprocess.run([*flags, "-std=c11", "-DBX_PROFILE=" + entry,
                            "-c", SDK / "coverage.c", "-o", obj], check=True)
            objects.append(obj)
        # lld resolves the transitive CoreFoundation re-export through -F.
        # Keep the search tree local even in a read-only extracted package.
        framework = work / "CoreFoundation.framework"
        framework.mkdir()
        (framework / "CoreFoundation").symlink_to(LIB / "CoreFoundation")
        cmd = [ld, "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "17.0",
               "-fixup_chains", "-F" + str(work), "-o", binary]
        if tests:
            cmd.append("-bundle")
        subprocess.run([*cmd, *objects, *(LIB / name for name in libs), SDK / "libcompression.tbd", SDK / "libSystem.tbd"], check=True)
        with (stage / "Info.plist").open("xb") as f:
            plistlib.dump(info, f, fmt=plistlib.FMT_BINARY)
        if args.resources:
            copy_resources(args.resources, stage / "Resources")
        executable(stage, tests=tests)
        publish(stage, output)
    print(json.dumps(dict(bundle=str(output), identifier=info["CFBundleIdentifier"],
                          executable=info["CFBundleExecutable"], arch="arm64", platform="iPhoneSimulator")))
