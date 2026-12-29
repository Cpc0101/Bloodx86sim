"""Stage a private, non-setuid Darling installation with the Blood translator."""
import argparse
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

from components import X64, APP, ROOT, elf, macho

LOADER = Path("libexec/darling/usr/libexec/darling")


def build_tree(source, build, prefix, staging):
    # CMake embeds this prefix in a few paths. Check it before installing.
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    if "CMAKE_INSTALL_PREFIX:PATH=" + str(prefix) not in cache:
        raise ValueError("CMake prefix differs, configure a fresh DARLING_BUILD")
    env = dict(os.environ, DESTDIR=str(staging), DARLING_NONROOT="1")
    subprocess.run(["cmake", "--install", build], env=env, check=True)
    tree = staging / prefix.relative_to("/")
    for name, mode in (("tmp", 0o1777), ("log", 0o755)):
        private = tree / "libexec/darling/private/var" / name
        private.mkdir(parents=True, exist_ok=True)
        private.chmod(mode)
    subprocess.run([sys.executable, "-I", source / "tools/debug/set_macho_platform.py",
                    tree / "libexec/darling/usr/lib/darling/libkqueue_sim.dylib"], check=True)
    loader = tree / LOADER
    loader.mkdir(parents=True, exist_ok=True)
    subprocess.run(["sh", source / "host/arm64host/build.sh", build],
                   env=dict(os.environ, ARM64HOST_OUT=str(loader / "arm64host")), check=True)
    return tree


def install(args):
    if not args.prefix.is_absolute():
        args.prefix = args.prefix.absolute()
    prefix = args.prefix.parent.resolve() / args.prefix.name
    if prefix.exists() or prefix.is_symlink():
        raise ValueError(f"destination already exists: {prefix}")
    prefix.parent.mkdir(parents=True, exist_ok=True)
    elf(args.jit)
    exports = subprocess.check_output(["nm", "-D", "--defined-only", args.jit], text=True)
    if not any(line.split()[-1:] == ["a64_host_main"] for line in exports.splitlines()):
        raise ValueError(f"missing a64_host_main in {args.jit}")
    with tempfile.TemporaryDirectory(prefix=".darling-stage-", dir=prefix.parent) as tmp:
        stage = Path(tmp)
        if args.from_app:
            template = args.from_app.resolve() / "darling"
            if prefix.is_relative_to(template):
                raise ValueError("destination cannot be inside the template")
            tree = stage / "darling"
            shutil.copytree(template, tree, symlinks=True)
        else:
            if not args.source or not args.build:
                raise ValueError("provide --from-app or both --source and --build")
            tree = build_tree(args.source.resolve(), args.build.resolve(), prefix, stage)
        loader = tree / LOADER
        if not loader.resolve().is_relative_to(tree) or not (tree / "bin").resolve().is_relative_to(tree):
            raise ValueError("unexpected symlink in installation")
        for name in ("darling", "darlingserver"):
            exe = tree / "bin" / name
            if exe.is_symlink():
                raise ValueError(f"unexpected launcher link: {exe}")
            elf(exe)
            exe.chmod(0o755)
        macho(loader / "arm64host", X64)
        elf(loader / "mldr")
        target = loader / "libarm64jit.so"
        other = loader / "libarm64jit.compat.so"
        if target.exists() or target.is_symlink():
            if target.is_symlink() or other.exists() or other.is_symlink():
                raise ValueError("ambiguous compatibility library")
            elf(target)
            target.rename(other)
        shutil.copyfile(args.jit, target)
        target.chmod(0o755)
        # Do not propagate privilege bits from an existing system prefix.
        for directory, _, files in os.walk(tree):
            for name in files:
                f = Path(directory) / name
                mode = f.lstat().st_mode
                if stat.S_ISREG(mode) and mode & 0o6000:
                    f.chmod(mode & 0o777)
        result = {"X86SIM_PREFIX": str(prefix), "DARLING_NONROOT": "1",
                  "BLOODX86SIM_JIT": str(prefix / LOADER / target.name)}
        if other.is_file():
            result["compatibility_library"] = str(prefix / LOADER / other.name)
        tree.rename(prefix)
        print(json.dumps(result, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path)
    parser.add_argument("--from-app", nargs="?", const=APP, type=Path)
    parser.add_argument("--source", type=Path)
    parser.add_argument("--build", type=Path)
    parser.add_argument("--jit", type=Path, default=ROOT / "target/libblood_arm64jit.so")
    try:
        install(parser.parse_args())
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(f"install Darling: {exc}")


if __name__ == "__main__":
    main()
