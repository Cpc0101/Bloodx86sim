"""Configure Darling with either its Git LFS inputs or x86Sim 0.23.0's installed assets."""
import argparse
import hashlib
import lzma
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

# The release signs and rewrites the install names of several Swift overlays.
# Keep its artifacts separate from the source checkout and Git's LFS storage.
SWIFT_RELEASE = "c984f7871cb76882331ca1a903eaf5b000765865a8fcd78f388d313489114fd1"
ICU_RELEASE = "1e92a10cb251bcc0ad61f2994babcca44628b44003fbf71325cd3bf3691f0dbd"
ICU_DATA = Path("src/external/icu/darling/data/icudt78l.dat.xz")
SWIFT = Path("src/external/swift")
LFS = b"version https://git-lfs.github.com/spec/v1"


def links(src, out, path=Path(".")):
    """Reproduce only the path down to the two replacement leaves."""
    out.mkdir(exist_ok=True)
    for f in (src / path).iterdir():
        rel = path / f.name
        if f.name == ".git" or (path == Path(".") and f.name.startswith("build")):
            continue
        if rel == SWIFT:
            shutil.copytree(f, out / f.name, symlinks=True, ignore=shutil.ignore_patterns(".git"))
        elif rel == ICU_DATA:
            continue
        elif rel in SWIFT.parents or rel in ICU_DATA.parents:
            links(src, out / f.name, rel)
        else:
            (out / f.name).symlink_to(f)


def overlays(root):
    return sorted([*(root / SWIFT).glob("*.dylib"),
                   *(root / SWIFT / "prebuilt-without-toolchain").glob("*.dylib")],
                  key=lambda p: p.name)


def digest(files):
    result = hashlib.sha256()
    for f in files:
        result.update(f.name.encode() + b"\0" + hashlib.sha256(f.read_bytes()).digest())
    return result.hexdigest()


def release_view(src, app, view):
    usr = app / "darling/libexec/darling/usr"
    dylibs = overlays(src)
    if digest([usr / "lib/swift" / f.name for f in dylibs]) != SWIFT_RELEASE:
        raise ValueError("expected the Swift assets from x86Sim 0.23.0")
    icu = (usr / "share/icu/icudt78l.dat").read_bytes()
    if hashlib.sha256(icu).hexdigest() != ICU_RELEASE:
        raise ValueError("expected ICU 78 data from x86Sim 0.23.0")
    if not view.exists():
        view.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".darling-assets-", dir=view.parent) as tmp:
            out = Path(tmp) / "source"
            links(src, out)
            for f in dylibs:
                if not f.is_symlink():
                    shutil.copyfile(usr / "lib/swift" / f.name, out / f.relative_to(src))
            (out / ICU_DATA).write_bytes(lzma.compress(icu, preset=1))
            out.rename(view)
    if ((view / "CMakeLists.txt").resolve() != (src / "CMakeLists.txt").resolve()
            or digest(overlays(view)) != SWIFT_RELEASE
            or lzma.decompress((view / ICU_DATA).read_bytes()) != icu):
        raise ValueError("unexpected assets in existing build directory")
    return view


def configure(args):
    src = args.source / "external/darling"
    if args.app:
        src = release_view(src, args.app, args.build.parent / (args.build.name + "-source"))
    else:
        for directory, inputs in ((src / SWIFT, overlays(src)),
                                  (src / "src/external/icu", [src / ICU_DATA])):
            if any(f.stat().st_size < 512 and f.read_bytes().startswith(LFS) for f in inputs):
                subprocess.run(["git", "lfs", "pull"], cwd=directory, check=True)
    options = subprocess.check_output([args.source / "build/darling-options.sh", "--args"],
                                      text=True).splitlines()
    subprocess.run(["cmake", "-S", src, "-B", args.build, "-G", "Ninja",
                    f"-DCMAKE_BUILD_TYPE={args.mode}", "-DCMAKE_C_COMPILER=clang",
                    "-DCMAKE_CXX_COMPILER=clang++", f"-DCMAKE_INSTALL_PREFIX={args.prefix}",
                    "-DTARGET_i386=OFF", "-DENABLE_METAL=OFF",
                    "-DCMAKE_C_FLAGS=-fno-objc-constant-literals",
                    "-DCMAKE_CXX_FLAGS=-fno-objc-constant-literals", *options],
                   check=True, cwd=args.source)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("source", "build", "prefix"):
        parser.add_argument("--" + arg, required=True, type=lambda p: Path(p).resolve())
    parser.add_argument("--mode", choices=["Release", "RelWithDebInfo"], default="RelWithDebInfo")
    parser.add_argument("--app", type=lambda p: Path(p).resolve(),
                        help="use the installed release's Swift and ICU files in a separate build")
    try:
        configure(parser.parse_args())
    except (ValueError, OSError, lzma.LZMAError, subprocess.CalledProcessError) as error:
        sys.exit(f"configure Darling: {error}")


if __name__ == "__main__":
    main()
