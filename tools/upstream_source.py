"""Reproduce upstream's SHA-1 superproject alongside this SHA-256 repository."""
import argparse
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
URL = "https://github.com/x86sim/x86sim.git"
REVISION = "6f5f799262bb87d4187921adf78808625ace73f8"
PINS = {
    "darling": "13c21805ea13965b5603ea785951b9c3d14fa9b9",
    "dynarmic": "901374fba3d33a3a3cba38822d00929bf3f2ffbf",
    "metal2vulkan": "a2e72842e32bce81ba3cdfef6c4d99bea8be97f4",
    "idroid": "f55fc94a5c0b0ff2c6cace4fcc7bc36dc0aca907",
}


def run(directory, *args, capture=False, env=None):
    return subprocess.run(args, cwd=directory, check=True, text=True, env=env,
                          stdout=subprocess.PIPE if capture else None).stdout


def git(directory, *args):
    return run(directory, "git", *args, capture=True).strip()


def ensure_source(src, check):
    if not (src / ".git").exists():
        if check:
            raise ValueError(f"missing checkout at {src}")
        src.mkdir(parents=True, exist_ok=True)
        if any(src.iterdir()):
            raise ValueError(f"non-empty source directory {src}")
        run(src, "git", "init", "-q", "--object-format=sha1")
        run(src, "git", "remote", "add", "origin", URL)
    if git(src, "rev-parse", "--show-object-format") != "sha1":
        raise ValueError(f"{src} must be a separate SHA-1 checkout")
    if git(src, "remote", "get-url", "origin") != URL:
        raise ValueError(f"unexpected x86Sim source origin in {src}")
    if not check and not git(src, "rev-list", "-1", "--all"):
        run(src, "git", "fetch", "--depth=1", "--no-tags", "origin", REVISION)
        run(src, "git", "checkout", "--detach", "FETCH_HEAD")
    if git(src, "rev-parse", "HEAD") != REVISION:
        raise ValueError(f"{src} has a different revision, choose a new X86SIM_SRC")
    for path, pin in PINS.items():
        tree = git(src, "ls-tree", "HEAD", f"external/{path}")
        if tree.split()[:3] != ["160000", "commit", pin]:
            raise ValueError(f"unexpected submodule pin for {path}")
    if git(src, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules=all"):
        raise ValueError(f"tracked changes in {src}, refusing to update or run build scripts")


# Git can finish a clone before a parallel update aborts. With HEAD
# already at the pin, a retry skips its checkout even with no index.
# Never restore an existing index (it might contain intentional removals).
MATERIALIZE = """
if test ! -e "$(git rev-parse --git-path index)" &&
   test -z "$(find . -mindepth 1 -maxdepth 1 ! -name .git -print -quit)"; then
    test "$(git rev-parse HEAD)" = "$sha1" || exit 1
    printf 'Materializing %s\\n' "$displaypath"
    git read-tree HEAD && git checkout-index --all || exit 1
fi
"""


def nested_update(src, paths, jobs, env):
    def update():
        run(src, "sh", "build/submodules.sh", "--depth=1", f"--jobs={jobs}",
            "--", *paths, env=env)

    update()
    for path in paths:
        output = run(src / path, "git", "submodule", "foreach", "--quiet", "--recursive",
                     MATERIALIZE, capture=True, env=env)
        if output:
            print(output, end="")
            update()


def sync(src, components, check, recursive, jobs):
    ensure_source(src, check)
    paths = ["external/" + name for name in components]
    env = os.environ.copy()
    env["GIT_TERMINAL_PROMPT"] = "0"
    index = int(env.get("GIT_CONFIG_COUNT", "0"))
    # The upstream URLs use SSH. Apply this override to this process tree
    # only, leaving the caller's Git configuration and credentials intact.
    for key, value in (("url.https://github.com/.insteadOf", "git@github.com:"),
                       ("url.https://github.com/.insteadOf", "ssh://git@github.com/")):
        env[f"GIT_CONFIG_KEY_{index}"] = key
        env[f"GIT_CONFIG_VALUE_{index}"] = value
        index += 1
    env["GIT_CONFIG_COUNT"] = str(index)
    if paths and not check:
        for name in components:
            directory = src / "external" / name
            if (directory / ".git").exists():
                if git(directory, "rev-parse", "HEAD") != PINS[name]:
                    raise ValueError(f"unexpected existing revision at {directory}")
                if git(directory, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules=all"):
                    raise ValueError(f"refusing to update modified {directory}")
        run(src, "git", "submodule", "update", "--init", "--depth=1", f"--jobs={jobs}",
            "--", *paths, env=env)
        nested = [path for path in paths if path in ("external/darling", "external/dynarmic")]
        if recursive and nested:
            nested_update(src, nested, jobs, env)
    for name in components:
        directory = src / "external" / name
        if not (directory / ".git").exists() or git(directory, "rev-parse", "HEAD") != PINS[name]:
            raise ValueError(f"missing or mismatched revision at {directory}")
        print(f"{name} {PINS[name]}")
    print(f"x86sim {REVISION} in {src}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", default=os.environ.get("X86SIM_SRC", ROOT / "external/x86sim"),
                        type=Path)
    parser.add_argument("--check", action="store_true", help="offline revision verification")
    parser.add_argument("--recursive", action="store_true", help="also fetch required nested modules")
    parser.add_argument("-j", "--jobs", type=int, default=4)
    parser.add_argument("components", nargs="*", metavar="MODULE")
    args = parser.parse_args()
    if any(name not in PINS for name in args.components) or not 1 <= args.jobs <= 32:
        parser.error(f"expected a module in {list(PINS)} and jobs from 1 to 32")
    try:
        sync(args.source.resolve(), args.components or list(PINS), args.check, args.recursive, args.jobs)
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"upstream source: {error}")


if __name__ == "__main__":
    main()
