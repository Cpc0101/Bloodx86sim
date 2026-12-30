"""Validate the CLI with a delegated cgroup v2 and a real systemd user manager."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

from linux_guest import GUEST, ROOT, prepare, run_guest, system_libs


def populate(root, args):
    prepare(root, args)
    # Copy installed binaries and ordinary D-Bus defaults, never account data
    # or a live manager's configuration, credentials or state.
    binaries = [Path(path) for path in ("/usr/lib/systemd/systemd", "/usr/bin/systemd-run",
                                       "/usr/bin/systemctl", "/usr/bin/dbus-daemon")]
    for path in ("/usr/lib/systemd/systemd-executor", "/usr/lib/x86_64-linux-gnu/libbpf.so.1",
                 "/usr/lib/x86_64-linux-gnu/libkmod.so.2"):
        if Path(path).is_file():
            binaries.append(Path(path))
    library = ROOT / "target/libblood_arm64jit.so"
    shutil.copyfile(library, root / "bin" / library.name)
    dependencies = system_libs([*binaries, library, root / "bin/arm64host", root / "bin/bloodx86sim"])
    for source in (*binaries, *dependencies, Path("/usr/share/dbus-1/session.conf")):
        dest = root / source.relative_to("/")
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(source, dest)
    (root / "etc/machine-id").write_text("\n")
    (root / "etc/os-release").write_text("NAME=Bloodx86sim\nID=bxguest\nVERSION_ID=1\n")
    (root / "var/lib/dbus").mkdir(parents=True)
    (root / "var/lib/dbus/machine-id").symlink_to("/etc/machine-id")
    shutil.copyfile(GUEST / "linux_init.sh", root / "init")
    shutil.copyfile(GUEST / "scope_test.sh", root / "run-test")

    def unit(path, body):
        unit_file = root / "etc/systemd" / path
        unit_file.parent.mkdir(parents=True, exist_ok=True)
        unit_file.write_text("[Unit]\nDefaultDependencies=no\n" + body)

    unit("system/bx.target", "Wants=user@1000.service reporter.service\n")
    unit("system/user@1000.service", """[Service]
Type=notify
User=test
Group=test
Delegate=yes
Environment=XDG_RUNTIME_DIR=/run/user/1000
ExecStart=/usr/lib/systemd/systemd --user
StandardOutput=tty
StandardError=tty
""")
    unit("system/reporter.service", """[Service]
ExecStart=/run-test report
StandardOutput=tty
StandardError=tty
""")
    unit("user/default.target", "Wants=bx-scope.service\n")
    unit("user/dbus.socket", """[Socket]
ListenStream=%t/bus
ExecStartPost=/usr/bin/systemctl --user set-environment DBUS_SESSION_BUS_ADDRESS=unix:path=%t/bus
""")
    unit("user/dbus.service", """Requires=dbus.socket
[Service]
Type=notify
ExecStart=/usr/bin/dbus-daemon --session --address=systemd: --nofork --nopidfile --systemd-activation
""")
    unit("user/bx-scope.service", """Requires=dbus.socket
After=dbus.socket
[Service]
Environment=DBUS_SESSION_BUS_ADDRESS=unix:path=%t/bus
ExecStart=/run-test
StandardOutput=append:/run/user/1000/results
StandardError=inherit
""")


def verify(output):
    if ("BX-SCOPE-OK\n" not in output or "Hello from ARM64 Mach-O on Bloodx86sim!" not in output
            or "FreezerState=frozen" not in output or output.count("FreezerState=running") != 2):
        raise ValueError("incomplete scope lifecycle")
    stats = [json.loads(line) for line in output.splitlines() if line.startswith("{")]
    if len(stats) != 3:
        raise ValueError("expected three cgroup samples")
    for row, limit, frozen in zip(stats, [96, 96, 128], [0, 1, 0]):
        if not (row["memory.max"] == limit * 1024**2 and row["memory.swap.max"] == 0
                and row["cgroup.events.frozen"] == frozen and row["cgroup.events.populated"] == 1
                and row["memory.current"] >= 4 * 1024**2 and row["pids.current"] >= 1
                and row["memory.events.oom_kill"] == 0 and row["cpu.stat.usage_usec"] > 0
                and row["path"].endswith("/bloodx86sim-worker.scope")):
            raise ValueError(f"unexpected cgroup sample: {row}")
    print("systemd guest passed: ARM64 execution, accounting, freeze, thaw, resize, stop and collection")


if __name__ == "__main__":
    try:
        run_guest(__doc__, populate, verify, memory=1024, timeout=90)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        sys.exit(f"systemd guest: {exc}")
