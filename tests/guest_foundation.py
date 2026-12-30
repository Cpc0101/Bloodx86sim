"""Run the unmodified Simulator binaries against the SDK-free guest libraries."""
import os
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
LIB = ROOT / "target/guest"
APP = Path(os.environ.get("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
GUEST = APP / "tests/arm64"


class Foundation(unittest.TestCase):
    def probe(self, name, *args, children=False):
        env = {k: v for k, v in os.environ.items() if not k.startswith(("BLOODX86SIM_", "X86SIM_A64_"))}
        env.update(HOME="/var/mobile", TMPDIR="/tmp/")
        cmd = [ROOT / "target/arm64host", "--library-path", LIB]
        if name in ("threxit", "autorelret", "ideagent-attachments"):
            cmd.extend(["--load-dylib", "/usr/lib/system/libsystem_blocks.dylib:/usr/lib/system/libunwind.dylib"])
        if name == "deadname":
            cmd.extend(["--load-dylib", "/usr/lib/system/libsystem_blocks.dylib:/usr/lib/system/libxpc.dylib"])
        if name == "proxyinsert":
            lib = "/usr/lib/system/libsystem_blocks.dylib"
            cmd.extend(["--load-dylib", lib])
            env["X86SIM_A64_GENV_DYLD_INSERT_LIBRARIES"] = lib
        if children:
            cmd.extend(["--children", "2"])
        cmd.extend([GUEST / (name + ".sim"), *args])
        result = subprocess.run(cmd, env=env, capture_output=True, timeout=60, text=True)
        self.assertEqual(result.returncode, 0, (result.stdout[-500:], result.stderr[-1000:]))
        return result.stdout, result.stderr

    def test_peer_exit(self):
        out, _ = self.probe("deadname", children=True)
        self.assertNotIn("FAIL", out)
        self.assertIn("DEADNAME: 0 failed", out)
        checks = [line for line in out.splitlines() if line.endswith(" ok")]
        self.assertEqual(len(checks), 85)
        for mode in ("fork", "spawn"):
            for kill in ("", "kill"):
                for busy in ("", "busy"):
                    name = f"[{mode}{kill}{busy}]"
                    self.assertEqual(sum(name in line for line in checks), 10)
                    status = "0x9" if kill else "0x0"
                    self.assertIn(f"{name} child exited (status {status})", out)
        self.assertEqual(sum("[xpc]" in line for line in checks), 3)

    def test_proxy_exec(self):
        out, _ = self.probe("proxyinsert")
        self.assertEqual(out.splitlines(), ["start: injected library loaded",
                                            "xpcproxy_sim: injected library not loaded",
                                            "its program: injected library loaded"])

    def test_preferences(self):
        out, log = self.probe("cfprobe")
        self.assertIn(f"exe {GUEST / 'cfprobe.sim'}", out)
        self.assertIn(f"bundle url {GUEST.as_uri()}", log)
        self.assertIn(f"bundleForClass {LIB}", log)
        self.assertIn("home /var/mobile tmp /tmp/", log)
        self.assertIn("defaults v", log)
        self.assertRegex(log, r"ls / [1-9]\d*")

    def test_protected_files(self):
        out, _ = self.probe("dprotfault")
        self.assertEqual(out.count("errno 14"), 5)
        self.assertEqual(out.count("ok  "), 20)
        self.assertIn("mode 640", out)
        self.assertIn("dprotfault: 0 BAD", out)

    def test_thread_exit(self):
        _, log = self.probe("threxit")
        self.assertIn("pthread_exit value 42 (want 42)", log)
        self.assertIn("detached pthread_exit ok", log)
        self.assertIn("plain NSThread ran 1 finished 1", log)
        self.assertIn("NSThread exit ran 1 finished 1", log)

    def test_xctest_attachments(self):
        out, _ = self.probe("ideagent-attachments")
        self.assertEqual(out.strip(), "ok: pending attachment without undefined keys, real attachment with payload")

    def test_returned_objects(self):
        # Check every site, including direct vs custom ownership methods,
        # exception unwinding, TSD destructors, recursive monitors and fork.
        out, _ = self.probe("autorelret", children=True)
        expected = (GUEST / "autorelret.expected").read_text().splitlines()
        self.assertEqual(len(expected), 86)
        for i, (actual, want) in enumerate(zip(out.splitlines(), expected), 1):
            self.assertEqual(actual, want, f"autorelret line {i}")
        self.assertEqual(out.splitlines(), expected)

    def test_property_lists(self):
        _, log = self.probe("plist")
        self.assertRegex(log, r"binary [1-9]\d+ bytes, round trip equal \(no error\)")

    def test_crash_reporters(self):
        signals = dict(abort=6, raise_=6, null=11, nullchk=11, spframe=11, unmapped=11,
                       prot=10, ro=10, align=10, trap=5, brk=5, udf=4, fpe=8, nsexc=6,
                       stackovf=10, callnull=11, strlen=11)
        labels = {"null", "nullchk", "spframe", "unmapped", "prot", "ro", "align", "brk", "udf"}
        for mode in ("exit", "skip", "redirect", "reraise", "none"):
            with self.subTest(mode=mode):
                out, _ = self.probe("crashsig", mode, children=True)
                self.assertNotIn("WRONG", out)
                self.assertNotIn("spawn failed", out)
                for key, sig in signals.items():
                    case = key.rstrip("_")
                    prefix = rf"case {case}\s+"
                    # Stack overflow without an alternate stack has no
                    # writable space for a signal frame.
                    guard = mode == "redirect" and case == "stackovf"
                    if mode != "none" and not guard:
                        alt = int(mode != "redirect")
                        self.assertRegex(out, prefix + rf"ran sig={sig} onalt={alt} ss_onstack={alt} signo={sig} ")
                        if case in labels:
                            self.assertRegex(out, prefix + r"ran .* pc=exact sp=ok fp=ok x10=ok ")
                    if mode in ("none", "reraise") or guard:
                        expected = f"killed by signal {sig}"
                    elif mode == "skip" and case in labels:
                        self.assertRegex(out, prefix + "RETURNED")
                        expected = "exit 3"
                    elif mode == "redirect" and case in labels:
                        self.assertRegex(out, prefix + "REDIRECTED code=0xc0000005 ip=exact onalt=0")
                        expected = "exit 0"
                    else:
                        expected = "exit 42"
                    self.assertRegex(out, prefix + mode + ": " + expected + r"\n")


if __name__ == "__main__":
    unittest.main()
