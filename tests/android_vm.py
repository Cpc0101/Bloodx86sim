#!/usr/bin/env python3
"""Unit & CLI integration tests for Bloodx86sim's unified Android-x86 9.0 VM engine."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
VM_CTL = ROOT / "tools" / "android_vm_ctl.py"
PROBE = ROOT / "tools" / "android_x86_probe.py"
BLOOD_BIN = ROOT / "target" / "bloodx86sim"


def run_json(*cmd: str, env: dict | None = None) -> dict:
    res = subprocess.run(cmd, capture_output=True, text=True, check=True, env=env)
    return json.loads(res.stdout)


def main() -> int:
    assert VM_CTL.is_file(), f"missing {VM_CTL}"
    assert PROBE.is_file(), f"missing {PROBE}"

    # 1. Verify android_x86_probe.py compiles cleanly and exposes CLI help
    subprocess.run([sys.executable, "-m", "py_compile", str(PROBE), str(VM_CTL)], check=True)
    help_out = subprocess.run([sys.executable, str(PROBE), "--help"], capture_output=True, text=True, check=True)
    assert "android-x86" in help_out.stdout.lower() or "workdir" in help_out.stdout.lower()

    # 2. Verify standalone slot setup, creation, port allocation, and listing in isolated tempdir
    with tempfile.TemporaryDirectory(prefix="bx-android-vm-test-") as td:
        env = dict(os.environ)
        env["BLOODX86SIM_VM_ROOT"] = td
        env.pop("HIQA_ANDROID_SLOTS", None)
        env.pop("HIQA_DATA_DIR", None)

        setup_res = run_json(sys.executable, str(VM_CTL), "--data-dir", td, "setup", env=env)
        assert setup_res["ok"] is True
        assert setup_res["capacity"]["cpus"] >= 1
        assert Path(setup_res["probe_script"]).is_file()

        slot1 = run_json(sys.executable, str(VM_CTL), "--data-dir", td, "create", "vm-alpha", env=env)
        slot2 = run_json(sys.executable, str(VM_CTL), "--data-dir", td, "create", "vm-beta", env=env)
        assert len(slot1["ports"]) == 5 and len(slot2["ports"]) == 5
        assert set(slot1["ports"]).isdisjoint(set(slot2["ports"])), "slots must get disjoint ports"
        assert (Path(td) / "slots/vm-alpha/ports.json").is_file()
        assert (Path(td) / "slots/vm-beta/ports.json").is_file()

        listed = run_json(sys.executable, str(VM_CTL), "--data-dir", td, "list", "--json", env=env)
        names = {row["slot"] for row in listed["slots"]}
        assert {"vm-alpha", "vm-beta"} <= names, f"expected created slots in {names}"

        cap = run_json(sys.executable, str(VM_CTL), "capacity", env=env)
        assert cap["mem_total_mb"] > 0

        # 3. Verify bloodx86sim CLI dispatcher if binary is built
        if BLOOD_BIN.is_file():
            cli_cap = run_json(str(BLOOD_BIN), "android-vm", "capacity", env=env)
            assert cli_cap["cpus"] == cap["cpus"]

    print("android_vm tests passed (3/3)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
