"""Control-plane integration tests. All backend mutations go to a temporary executable."""
import json
import os
import shutil
import signal
import struct
import time
import uuid
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


TARGET = Path(__file__).resolve().parents[1] / "target"
CLI = TARGET / "bloodx86sim"
IOS = "com.apple.CoreSimulator.SimRuntime.iOS-27-2"
TYPE = "com.apple.CoreSimulator.SimDeviceType.iPhone-16-Pro"
UDID = "14F082B9-8E93-40D0-9846-721F9D40A527"


def run(*args, **kwargs):
    return subprocess.run([CLI, *args], timeout=15, capture_output=True, **kwargs)


class Control(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.log = self.root / "log"
        self.log.touch()
        self.backend = self.root / "backend with spaces"
        self.backend.write_text("#!" + sys.executable + "\n" + r'''
import json, os, sys

args = sys.argv[1:]
with open(os.environ["CALLS"], "a") as file:
    print(json.dumps(args), file=file)
if args[:4] == ["tool", "xcrun", "simctl", "list"]:
    print(os.environ["CATALOG"])
elif args == ["device", "list", "--json"]:
    print(os.environ.get("PHONES", '{"phones":[]}'))
elif args[:2] == ["device", "path"]:
    print("/tmp/not-a-real-device")
elif args == ["device", "models"]:
    print("iPhone 16 Pro                     iPhone17,1 1206x2622 @3x")
    print("Apple TV 4K (3rd generation) (at 1080p) AppleTV14,1 1920x1080 @1x tvOS")
    print("iPhone 14 (retail) iPhone14,7 1170x2532 @3x retail")
elif args == ["list", "pairs", "--json"]:
    print(json.dumps({"schema":1, "pairs":[{"pair":"P1","phone":{"name":"A","udid":"1"},
        "watch":{"name":"W","udid":"9"},"active":True,"connected":False}]}))
elif args[:2] == ["device", "create"]:
    print("/tmp/not-a-real-device")
elif args[:1] == ["test"] and os.environ.get("XCTEST_PAYLOAD"):
    print(os.environ["XCTEST_PAYLOAD"])
    sys.exit(int(os.environ.get("COMMAND_EXIT", "0")))
elif args == ["mcp"] and os.environ.get("ECHO_PID"):
    print(os.getpid(), flush=True)
    sys.stdin.read()
elif args[-1:] == ["pbcopy"]:
    sys.stdout.buffer.write(sys.stdin.buffer.read())
else:
    print(json.dumps(args))
    sys.exit(int(os.environ.get("COMMAND_EXIT", "0")))
''')
        self.backend.chmod(0o700)
        self.catalog = dict(
            devices={IOS: [
                dict(name="Phone A", udid=UDID, state="Booted", isAvailable=True,
                     dataPath="/tmp/not-a-real-device/data", deviceTypeIdentifier=TYPE),
                dict(name="Phone B", udid="B", state="Shutdown", isAvailable=False),
                dict(name="Données", udid="C", state="Shutdown", isAvailable=True),
            ]},
            runtimes=[dict(name="iOS 27.2", version="27.2", identifier=IOS,
                           buildversion="24B8117", isAvailable=True)],
        )
        self.env = dict(os.environ, BLOODX86SIM_BACKEND=str(self.backend),
                        CALLS=str(self.log), CATALOG=json.dumps(self.catalog))

    def invoke(self, *args, **kwargs):
        return run(*args, env=self.env, **kwargs)

    def calls(self):
        return [json.loads(line) for line in self.log.read_text().splitlines()]

    def mapping(self, args, expected):
        with self.subTest(args=args):
            result = self.invoke(*args)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout), expected)

    def test_catalog(self):
        data = json.loads(self.invoke("simctl", "list", "-j", check=True).stdout)
        self.assertEqual(set(data), {"devices", "runtimes", "devicetypes", "pairs"})
        self.assertEqual(data["devices"], self.catalog["devices"])
        self.assertEqual(data["runtimes"], self.catalog["runtimes"])
        self.assertEqual(data["pairs"]["P1"]["state"], "(active, disconnected)")
        self.assertEqual(len(data["devicetypes"]), 2)
        self.assertEqual(data["devicetypes"][0]["identifier"], TYPE)
        self.assertEqual(data["devicetypes"][1]["width"], 1920)
        text = self.invoke("simctl", "list", "devices", check=True).stdout.decode()
        self.assertIn("Données (C) (Shutdown)", text)
        self.assertIn("Phone B (B) (Shutdown) (unavailable)", text)
        for filters, ids in [(["booted"], [UDID]), (["available"], [UDID, "C"]),
                             (["unavailable"], ["B"]), (["shutdown", "available"], ["C"]),
                             (["Phone", "27.2"], [UDID, "B"])]:
            data = json.loads(self.invoke("xcrun", "simctl", "list", "--json", "devices",
                                          *filters, check=True).stdout)
            self.assertEqual(list(data), ["devices"])
            self.assertEqual([x["udid"] for x in data["devices"][IOS]], ids)
        data = json.loads(self.invoke("simctl", "list", "devicetypes", "-j", "iPhone", check=True).stdout)
        self.assertEqual([row["name"] for row in data["devicetypes"]], ["iPhone 16 Pro"])

    def test_foreground_handoff(self):
        self.env["ECHO_PID"] = "1"
        with subprocess.Popen([CLI, "mcp"], env=self.env, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as server:
            try:
                self.assertEqual(int(server.stdout.readline()), server.pid)
                server.terminate()
                server.wait(timeout=3)
                self.assertEqual(server.returncode, -signal.SIGTERM)
            finally:
                server.communicate(timeout=3)

    def test_plan_and_preflight(self):
        name = "Phone A $HOME"
        plan = json.loads(self.invoke("plan", name, "--json", check=True).stdout)
        self.assertEqual(plan["start"], [str(self.backend), "start", name])
        self.assertEqual(plan["wait"], [str(self.backend), "--phone", name, "wait", "home", "240"])
        self.assertEqual(plan["gpu"], [str(self.backend), "gpu", name, "list"])
        self.assertFalse(self.calls())
        self.assertEqual(self.invoke("boot", name).returncode, 1)
        self.assertEqual(self.calls(), [["device", "path", name], ["device", "list", "--json"]])
        self.env["PHONES"] = json.dumps({"phones": [dict(kind="simulator", name=name,
            path="/tmp/not-a-real-device", installed=True)]})
        self.invoke("boot", name, check=True)
        self.assertEqual(self.calls()[-2:], [plan["check"][1:], plan["limits"][1:]])
        self.assertNotIn(plan["start"][1:], self.calls())
        self.mapping(["boot", "--exec", name, "--wait", "1"], ["start", name, "--wait", "1"])
        self.env["COMMAND_EXIT"] = "12"
        self.assertEqual(self.invoke("boot", name).returncode, 12)
        self.assertEqual(self.calls()[-1], ["check", "--no-aot"])
        self.assertEqual(self.invoke("boot").returncode, 2)
        self.assertEqual(self.invoke("boot", "--exec").returncode, 2)

    def test_create_and_lifecycle(self):
        result = self.invoke("simctl", "create", "Phone A", TYPE, IOS, check=True)
        self.assertEqual(result.stdout.strip().decode(), UDID)
        self.assertIn(["device", "create", "--model", "iPhone 16 Pro", "--ios", "27.2", "Phone A"],
                      self.calls())
        self.invoke("simctl", "bootstatus", "B", "-b", "--timeout", "123", check=True)
        self.assertEqual(self.calls()[-2:], [["start", "B"], ["--phone", "B", "wait", "home", "123"]])
        before = len(self.calls())
        self.invoke("simctl", "bootstatus", "booted", "-b", check=True)
        self.assertNotIn(["start", UDID], self.calls()[before:])
        self.assertEqual(self.calls()[-1], ["--phone", UDID, "wait", "home", "240"])
        self.invoke("simctl", "shutdown", "all", check=True)
        self.assertEqual(self.calls()[-1], ["stop", UDID])
        self.invoke("simctl", "delete", "unavailable", check=True)
        self.assertEqual(self.calls()[-1], ["device", "delete", "B"])
        for args, expected in [
            (["delete", "B", "--stop"], ["device", "delete", "B", "--stop"]),
            (["clone", "B", "New"], ["clone", "B", "New"]),
            (["erase", "B"], ["erase", "B"]),
            (["restart", "booted"], ["restart", UDID]),
            (["pause", "C"], ["pause", "C"]),
            (["resume", "C"], ["resume", "C"]),
            (["upgrade", "C", IOS], ["upgrade", "C", IOS]),
            (["runtime", "add", "24B8117"], ["runtime", "fetch", "24B8117"]),
            (["pair", "W", "B"], ["pair", "W", "B"]),
        ]:
            self.mapping(["simctl", *args], expected)

    def test_device_operations(self):
        for action, tail in [
            ("ui", ["appearance", "dark"]), ("status_bar", ["override", "--time", "9:41"]),
            ("location", ["set", "-42,121"]), ("privacy", ["grant", "camera", "org.app"]),
            ("push", ["org.app", "-"]), ("openurl", ["custom://a/b?x=1&z=2"]),
            ("addmedia", ["two words.jpg"]), ("listapps", ["--json"]),
            ("get_app_container", ["org.bundle", "data"]), ("uninstall", ["org.bundle"]),
            ("keychain", ["reset"]), ("timezone", ["Europe/Paris"]), ("locale", ["--language", "fr"]),
        ]:
            self.mapping(["simctl", action, "booted", *tail], ["--phone", UDID, action, *tail])
        self.mapping(["simctl", "launch", "--console", "--env", "X=a b", "booted", "org.app", "--", "$X"],
                     ["--phone", UDID, "launch", "--console", "--env", "X=a b", "org.app", "--", "$X"])
        self.mapping(["simctl", "spawn", "B", "--timeout", "9", "log", "show"],
                     ["--phone", "B", "spawn", "--timeout", "9", "log", "show"])
        self.mapping(["simctl", "getenv", "booted", "SIMULATOR_UDID"], ["getenv", UDID, "SIMULATOR_UDID"])
        self.mapping(["simctl", "appinfo", "booted", "org.app"], ["appinfo", UDID, "org.app"])
        payload = "Été\n😄".encode()
        self.assertEqual(self.invoke("simctl", "pbcopy", "booted", input=payload, check=True).stdout, payload)

    def test_io(self):
        self.mapping(["simctl", "io", "booted", "screenshot", "--type=png", "x.png", "--fresh=500"],
                     ["--phone", UDID, "screenshot", "x.png", "--fresh=500"])
        for flags in [["--type", "invalid", "-"], ["--type=jpeg"], ["-", "--fresh=0"]]:
            self.assertEqual(self.invoke("simctl", "io", "B", "screenshot", *flags).returncode, 2)
        path = str(self.root / "video with spaces.mp4")
        args = ["simctl", "io", "B", "recordVideo", "--secs", "3", "--codec=hevc"]
        expected = ["--phone", "B", "io", "recordVideo", "--secs", "3", "--codec=hevc", path]
        self.mapping([*args, path], expected)
        Path(path).write_bytes(b"untouched")
        self.assertEqual(self.invoke(*args, path).returncode, 1)
        self.assertEqual(Path(path).read_bytes(), b"untouched")
        self.mapping([*args, "--force", path], expected)

    def test_runtime_listing(self):
        for args in [("simctl", "runtime", "list", "-j"), ("runtime", "installed", "--json")]:
            result = self.invoke(*args, check=True)
            self.assertEqual(json.loads(result.stdout), {"runtimes": self.catalog["runtimes"]})
        self.assertEqual(self.invoke("simctl", "runtime", "add").returncode, 2)
        self.assertEqual(self.invoke("simctl", "runtime", "add", "a.dmg", "--data", self.root).returncode, 1)

    def test_darling_kernel_check(self):
        result = self.invoke("check", "--darling", "--json")
        status = json.loads(result.stdout)
        errors = [status["process_vm_readv_errno"], status["process_vm_writev_errno"]]
        self.assertTrue(all(isinstance(n, int) and n >= 0 for n in errors))
        self.assertEqual(status["supported"], not any(errors))
        self.assertEqual(result.returncode, int(any(errors)))
        self.assertEqual(self.invoke("check", "--darling", "--bad").returncode, 2)
        self.assertFalse(self.calls())

    def test_unverified_delete_rejected(self):
        result = self.invoke("simctl", "delete", UDID)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(self.calls(), [["device", "path", UDID]])

    def test_tools(self):
        for args, expected in [
            (["ax"], ["snapshot"]), (["ax", "--compact"], ["snapshot", "--compact"]),
            (["ax", "inspect", "@e2"], ["ax-inspect", "@e2"]),
            (["ax", "--phone", "booted", "audit", "--json"], ["--phone", UDID, "ax-audit", "--json"]),
            (["ax", "B", "action", "activate", "@e4"], ["--phone", "B", "ax-action", "activate", "@e4"]),
            (["ax", "C", "tap", "button:Save"], ["--phone", "C", "tap", "button:Save"]),
            (["inspect", "booted", "--list"], ["inspect", UDID, "--list"]),
            (["net", "booted", "mock", "list"], ["net", UDID, "mock", "list"]),
            (["dev", "build", "my project"], ["dev", "build", "my project"]),
            (["xctest", "booted", "--xctestrun", "A.xctestrun", "--coverage"],
             ["test", UDID, "--xctestrun", "A.xctestrun", "--coverage"]),
            (["xcodebuild", "test-without-building"], ["tool", "xcodebuild", "test-without-building"]),
            (["hub", "run", "--listen", "127.0.0.1:7345"], ["serve", "run", "--listen", "127.0.0.1:7345"]),
            (["runtime", "installed"], ["device", "runtimes"]),
            (["runtime", "delete", "24B8117", "--dry-run"], ["runtime", "delete", "24B8117", "--dry-run"]),
        ]:
            self.mapping(args, expected)

    def test_xctest_coverage_gate(self):
        payload = {"coverage": {"lines": {"covered": 7, "executable": 10}}}
        self.env["XCTEST_PAYLOAD"] = json.dumps(payload)
        args = ["xctest", "booted", "--xctestrun", "My tests.xctestrun", "--minimum-coverage"]
        result = self.invoke(*args, "70", check=True)
        self.assertEqual(json.loads(result.stdout), payload)
        self.assertEqual(self.calls()[-1], ["test", UDID, "--xctestrun", "My tests.xctestrun",
                                            "--coverage", "--json", "-"])
        path = self.root / "result.json"
        result = self.invoke(*args, "80", "--coverage", "--json", path)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(self.calls()[-1].count("--coverage"), 1)
        self.assertEqual(json.loads(path.read_text()), payload)
        self.env["COMMAND_EXIT"] = "70"
        self.assertEqual(self.invoke(*args, "80", "--coverage", "--json", "-").returncode, 70)

    def test_refusals_and_exit(self):
        for args in [["boot"], ["create", "A"], ["io", "C", "recordVideo"], ["launch", "B"],
                     ["shutdown", "--all"], ["list", "-Z"], ["list", "devices", "runtimes"]]:
            self.assertEqual(self.invoke("simctl", *args).returncode, 2, args)
        self.assertFalse(self.calls())
        self.env["COMMAND_EXIT"] = "43"
        self.assertEqual(self.invoke("simctl", "bootstatus", "B", "-b").returncode, 43)
        self.assertEqual(self.calls()[-1], ["start", "B"])
        for states, message in [(("Shutdown", "Shutdown"), b"no booted device"),
                                (("Booted", "Booted"), b"more than one booted")]:
            rows = self.catalog["devices"][IOS]
            rows[0]["state"], rows[1]["state"] = states
            self.env["CATALOG"] = json.dumps(self.catalog)
            result = self.invoke("simctl", "shutdown", "booted")
            self.assertEqual(result.returncode, 1)
            self.assertIn(message, result.stderr)
            self.assertNotEqual(self.calls()[-1][0], "stop")
        for bad in ["not JSON", "{}", '{"devices":[]}']:
            self.env["CATALOG"] = bad
            self.assertEqual(self.invoke("simctl", "list", "devices", "-j").returncode, 1)



class Guardian(unittest.TestCase):
    def test_rss_tree(self):
        # The test process owns both children. Only read the tree rooted at the first.
        script = ("import subprocess; child=subprocess.Popen(['sleep','5']);"
                  "print(child.pid,flush=True); input(); child.terminate(); child.wait()")
        with subprocess.Popen([sys.executable, "-c", script], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, text=True) as root:
            leaf = int(root.stdout.readline())
            try:
                report = json.loads(run("rss", str(root.pid), "--tree", "--json", check=True).stdout)
                rows = report["processes"]
                self.assertEqual({p["pid"] for p in rows}, {root.pid, leaf})
                self.assertEqual(report["private_bytes"], sum(p["private_bytes"] for p in rows))
                self.assertGreater(report["private_bytes"], 0)
                self.assertEqual(rows[1]["parent"], root.pid)
                one = json.loads(run("rss", "--json", str(root.pid), check=True).stdout)
                self.assertEqual(len(one["processes"]), 1)
            finally:
                root.communicate("\n", timeout=3)
        self.assertEqual(run("rss", "123/../self").returncode, 2)
        pid = str(os.getpid())
        self.assertEqual(run("daemon", "watch", "100", "10", pid, pid).returncode, 2)

    def test_jetsam_only_in_launched_tree(self):
        with subprocess.Popen(["sleep", "10"]) as unrelated:
            try:
                workload = "import time; buf=bytearray(36*1024*1024); time.sleep(4)"
                script = ("import subprocess,sys; child=subprocess.Popen([sys.executable, '-c', "
                          + repr(workload) + "]); print(child.pid,child.wait())")
                result = run("daemon", "run", "20", "24", "--", sys.executable, "-c", script)
                self.assertEqual(result.returncode, 0, result.stderr)
                victim, status = result.stdout.split()
                self.assertEqual(status, b"-9", result.stderr)
                self.assertIn(b"processes=2", result.stderr)
                self.assertIn(b"jetsam pid=" + victim, result.stderr)
                self.assertIn(b"jetsam_kills=1", result.stderr)
                self.assertIsNone(unrelated.poll())
                # Explicit PID inputs are read-only, even above the hard threshold.
                pressure = subprocess.Popen([sys.executable, "-c",
                                             "import time; buf=bytearray(16*1024*1024);"
                                             "print('ready',flush=True);time.sleep(4)"],
                                            stdout=subprocess.PIPE)
                with pressure:
                    self.assertEqual(pressure.stdout.readline(), b"ready\n")
                    with subprocess.Popen([CLI, "daemon", "watch", "20", "4", str(pressure.pid)],
                                          stdout=subprocess.PIPE) as watcher:
                        try:
                            self.assertIn(b"TriggerJetsamKill", watcher.stdout.readline())
                            self.assertIsNone(pressure.poll())
                        finally:
                            pressure.terminate()
                            pressure.wait(timeout=2)
                            watcher.wait(timeout=3)
            finally:
                unrelated.terminate()
                unrelated.wait(timeout=2)

    def test_exit_cleanup_and_cancel(self):
        result = run("daemon", "run", "20", "128", "--", sys.executable,
                     "-c", "import sys; print(sys.argv[1]); sys.exit(17)", "a b")
        self.assertEqual(result.stdout, b"a b\n")
        self.assertEqual(result.returncode, 17)
        self.assertEqual(run("daemon", "run", "1", "5", "false").returncode, 2)
        self.assertEqual(run("daemon", "run", "10", "16", "not-a-real-bx-program").returncode, 127)
        orphan = ("import subprocess; child=subprocess.Popen(['sleep','5'], start_new_session=True);"
                  "print(child.pid,flush=True)")
        result = run("daemon", "run", "20", "128", sys.executable, "-c", orphan, check=True)
        self.assertFalse((Path("/proc") / str(int(result.stdout))).exists())
        script = "import time,os; print(os.getpid(),flush=True);time.sleep(5)"
        with subprocess.Popen([CLI, "daemon", "run", "10", "128", sys.executable, "-c", script],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as guardian:
            pid = int(guardian.stdout.readline())
            guardian.terminate()
            guardian.communicate(timeout=3)
            self.assertEqual(guardian.returncode, 143)
            self.assertFalse((Path("/proc") / str(pid)).exists())

    def test_scope_stats_and_validation(self):
        if Path("/sys/fs/cgroup/cgroup.controllers").is_file():
            stats = json.loads(run("scope", "stats", check=True).stdout)
            self.assertTrue(stats["path"].startswith("/sys/fs/cgroup"))
            if "memory.current" in stats:
                self.assertGreater(stats["memory.current"], 0)
            self.assertIn("cgroup.events.populated", stats)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "systemctl"
            exe.write_text("#!/bin/sh\nprintf '%s\\n' \"$@\"\n")
            exe.chmod(0o700)
            env = dict(os.environ, PATH=tmp)
            for action, verb in [("pause", "freeze"), ("resume", "thaw"), ("limit", "set-property")]:
                args = ["96"] if action == "limit" else []
                result = run("scope", action, "test-id", *args, env=env, check=True)
                self.assertIn(verb.encode(), result.stdout.splitlines())
                self.assertIn(b"bloodx86sim-test-id.scope", result.stdout.splitlines())
                for invalid in ["*", "x.scope", "a?b", "../target", "", "a" * 97]:
                    self.assertEqual(run("scope", action, invalid, *args, env=env).returncode, 2)
            self.assertEqual(run("scope", "stats", "test-id", env=env).returncode, 1)
            self.assertEqual(run("scope", "limit", "A", "0", env=env).returncode, 2)

    @unittest.skipUnless(os.environ.get("BLOODX86SIM_TEST_SYSTEMD") == "1",
                         "enable on a cgroup v2 host with a systemd user manager")
    def test_user_scope_lifecycle(self):
        name = "test-" + uuid.uuid4().hex
        with subprocess.Popen([CLI, "scope", "run", name, "96", "sleep", "12"]) as child:
            try:
                for _ in range(50):
                    self.assertIsNone(child.poll())
                    result = run("scope", "stats", name)
                    if result.returncode == 0:
                        break
                    time.sleep(0.1)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["memory.max"], 96 * 1024 * 1024)
                self.assertIn(b"ActiveState=active", run("scope", "status", name, check=True).stdout)
                run("scope", "limit", name, "128", check=True)
                run("scope", "pause", name, check=True)
                self.assertEqual(json.loads(run("scope", "stats", name, check=True).stdout)["memory.max"],
                                 128 * 1024 * 1024)
                run("scope", "resume", name, check=True)
            finally:
                if child.poll() is None:
                    run("scope", "stop", name, check=True)
                child.wait(timeout=5)



class FrameRing(unittest.TestCase):
    def setUp(self):
        self.name = "/bx-fb-" + uuid.uuid4().hex
        self.path = Path("/dev/shm" + self.name)
        self.addCleanup(self.path.unlink, missing_ok=True)
        self.frames = [bytes([i, 230, 12, 255]) * 32 * 24 for i in range(1, 8)]
        self.publisher = ["frame", "publish", self.name, "32", "24"]

    def test_frames_and_rgb_capture(self):
        run(*self.publisher, input=b"".join(self.frames), check=True)
        info = json.loads(run("frame", "info", self.path, check=True).stdout)
        self.assertEqual((info["width"], info["height"], info["stride"]), (32, 24, 128))
        self.assertEqual((info["seq"], info["copied"], info["submits"]), (7, 7, 7))
        self.assertLessEqual(info["copy_max_ns"], info["copy_ns"])
        self.assertEqual((info["wait_ns"], info["wait_max_ns"]), (0, 0))
        self.assertEqual(info["want_ns"], 0)
        stream = ["frame", "stream", self.path, "--after", "0", "--frames", "3"]
        data = run(*stream, check=True)
        self.assertEqual(data.stdout, b"".join(self.frames[-3:]))
        self.assertIn(b"dropped=4", data.stderr)
        data = run(*stream, "--format", "fbring", check=True).stdout
        for i in range(3):
            ts, w, h = struct.unpack_from("<QII", data)
            self.assertGreater(ts, 0)
            self.assertEqual((w, h), (32, 24))
            self.assertEqual(data[16:16+w*h*3], bytes([12, 230, i+5]) * w * h)
            data = data[16+w*h*3:]
        self.assertFalse(data)
        after = json.loads(run("frame", "info", self.path, check=True).stdout)
        self.assertGreater(after["want_ns"], 0)
        self.assertEqual(run("frame", "stream", self.path, "--after", "7", "--frames", "1",
                             "--timeout", "30").returncode, 1)
        with tempfile.TemporaryDirectory() as tmp:
            link = Path(tmp) / "screen.ring"
            link.symlink_to(self.path)
            self.assertEqual(run("frame", "snapshot", link, check=True).stdout, self.frames[-1])

    def test_live_producer_and_fresh_frame(self):
        with subprocess.Popen([CLI, *self.publisher], stdin=subprocess.PIPE) as producer:
            producer.stdin.write(self.frames[0])
            producer.stdin.flush()
            deadline = time.monotonic() + 5
            while True:
                self.assertIsNone(producer.poll())
                if self.path.exists():
                    header = self.path.read_bytes()[:64]
                    if len(header) == 64 and struct.unpack_from("<Q", header, 32)[0] == 1:
                        break
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.01)
            with subprocess.Popen([CLI, "frame", "snapshot", self.path, "--fresh", "2000"],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE) as reader:
                # Wait for the reader's real interest stamp before the next publish.
                while not struct.unpack_from("<Q", self.path.read_bytes(), 48)[0]:
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(0.01)
                producer.stdin.write(self.frames[1])
                producer.stdin.flush()
                frame, info = reader.communicate(timeout=5)
                self.assertEqual(frame, self.frames[1])
                self.assertIn(b"fresh=true", info)
            producer.communicate(timeout=5)
            self.assertEqual(producer.returncode, 0)
        latest = run("frame", "snapshot", self.path, "--fresh", "5", check=True)
        self.assertIn(b"fresh=false", latest.stderr)
        self.assertEqual(latest.stdout, self.frames[1])

    def test_padded_version_one(self):
        # Two padded rows in a publisher v1 ring. Padding never reaches stdout.
        buf = bytearray(4096 + 2 * 32)
        struct.pack_into("<4s7IQI", buf, 0, b"SFBR", 1, 2, 32, 3, 2, 16, 0, 1, 0)
        struct.pack_into("<QQ4I", buf, 64, 1, 123, 3, 2, 16, 3)
        buf[4096:4128] = bytes(range(32))
        self.path.write_bytes(buf)
        self.assertEqual(run("frame", "snapshot", self.path, check=True).stdout,
                         bytes(range(12)) + bytes(range(16, 28)))
        struct.pack_into("<I", buf, 64 + 24, 1)
        self.path.write_bytes(buf)
        self.assertEqual(run("frame", "snapshot", self.path).returncode, 1)
        self.path.write_bytes(b"bogus")
        self.assertEqual(run("frame", "info", self.path).returncode, 2)

    def test_recording_failure_and_publication_race(self):
        run(*self.publisher, input=self.frames[-1], check=True)
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            video = directory / "test.mp4"
            env = dict(os.environ, PATH=tmp)
            args = ["frame", "record", self.path, video, "--frames", "1"]
            failed = run(*args, env=env)
            self.assertNotEqual(failed.returncode, 0)
            self.assertFalse(list(directory.iterdir()))
            encoder = directory / "ffmpeg"
            encoder.write_text("#!" + sys.executable + "\nimport sys, pathlib\n"
                               "sys.stdin.buffer.read()\npathlib.Path('test.mp4').write_bytes(b'existing')\n"
                               "sys.stdout.buffer.write(b'competing')\n")
            encoder.chmod(0o700)
            result = run(*args, env=env, cwd=directory)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(video.read_bytes(), b"existing")
            self.assertFalse(list(directory.glob("*.partial.*")))

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "requires FFmpeg")
    def test_video_and_png(self):
        run(*self.publisher, input=self.frames[-1], check=True)
        png = run("frame", "snapshot", self.path, "--format", "png", check=True).stdout
        self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
        self.assertEqual(struct.unpack_from(">II", png, 16), (32, 24))
        for kind, prefix in [("jpeg", b"\xff\xd8"), ("tiff", b"II*\x00"), ("bmp", b"BM"), ("gif", b"GIF8")]:
            frame = run("frame", "snapshot", self.path, "--format", kind, check=True)
            self.assertTrue(frame.stdout.startswith(prefix), frame.stderr)
        multipart = run("frame", "stream", self.path, "--format", "multipart", "--frames", "3",
                        check=True).stdout
        self.assertTrue(multipart.startswith(b"--frame\r\n"))
        self.assertEqual(multipart.count(b"Content-type: image/jpeg"), 3)
        self.assertEqual(multipart.count(b"\xff\xd8"), 3)
        self.assertEqual(multipart.count(b"\xff\xd9"), 3)
        with tempfile.TemporaryDirectory() as tmp:
            movie = Path(tmp) / "clip.mp4"
            args = ["frame", "record", self.path, movie, "--frames", "4", "--fps", "20"]
            run(*args, check=True)
            original = movie.read_bytes()
            # SIGTERM reaches the foreground recorder. It closes the encoder's
            # input and publishes a complete MP4 after the child has flushed.
            stopped = Path(tmp) / "stopped.mp4"
            with subprocess.Popen([CLI, "frame", "record", self.path, stopped, "--fps", "20",
                                   "--secs", "8"], stderr=subprocess.PIPE) as recorder:
                end = time.monotonic() + 5
                while not list(Path(tmp).glob("stopped.mp4.partial.*")):
                    self.assertIsNone(recorder.poll())
                    self.assertLess(time.monotonic(), end)
                    time.sleep(0.02)
                self.assertFalse(stopped.exists())
                time.sleep(0.2)
                recorder.terminate()
                _, diagnostic = recorder.communicate(timeout=6)
                self.assertEqual(recorder.returncode, 0, diagnostic)
            self.assertEqual(stopped.read_bytes()[4:8], b"ftyp")
            self.assertFalse(list(Path(tmp).glob("*.partial.*")))
            self.assertNotEqual(run(*args).returncode, 0)
            self.assertEqual(movie.read_bytes(), original)
            for kind in ["mp4", "mjpeg", "h264"]:
                data = original
                if kind != "mp4":
                    data = run("frame", "stream", self.path, "--format", kind, "--frames", "4", check=True).stdout
                info = subprocess.check_output(["ffprobe", "-v", "error", "-show_entries",
                                                "stream=codec_name,width,height,nb_read_frames",
                                                "-count_frames", "-of", "json", "-"],
                                               input=data, timeout=15)
                stream = json.loads(info)["streams"][0]
                self.assertEqual((stream["width"], stream["height"]), (32, 24))
                self.assertEqual(stream["codec_name"], "mjpeg" if kind == "mjpeg" else "h264")
                self.assertEqual(stream["nb_read_frames"], "4")



class Coverage(unittest.TestCase):
    def test_xccov_report(self):
        counts = {"coveredLines": 4, "executableLines": 5, "lineCoverage": 0.8}
        function = dict(counts, name="run()", executionCount=5, lineNumber=12)
        file = dict(counts, name="App.swift", path="/Sources/App.swift", functions=[function])
        target = dict(counts, name="Demo", buildProductPath="/bin/Demo", files=[file])
        report = dict(counts, targets=[target])
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "coverage.json"
            src.write_text(json.dumps(report))
            view = ["xccov", "view", "--report"]
            self.assertEqual(json.loads(run(*view, tmp, "--json", check=True).stdout), report)
            args = [*view, "--json", "--only-targets", src]
            self.assertEqual(json.loads(run(*args, check=True).stdout),
                             [{key: value for key, value in target.items() if key != "files"}])
            for key, selector, expected in [
                ("--files-for-target", "Demo", [file]),
                ("--functions-for-file", "/Sources/App.swift", [function]),
            ]:
                result = run("xcrun", *view, key, selector, "--json", src, check=True)
                self.assertEqual(json.loads(result.stdout), expected)
                self.assertEqual(run(*view, key, "unknown", src).returncode, 1)
            text = run(*view, tmp, check=True).stdout
            self.assertIn(b"Demo", text)
            self.assertIn(b"run()", text)
            self.assertEqual(text.count(b"(4/5)"), 3)
            self.assertEqual(run(*view, "--only-targets", "--files-for-target", "Demo", src).returncode, 2)
            src.write_text('{"targets": []}')
            self.assertEqual(run(*view, "--json", tmp).returncode, 1)

    def test_xccov_and_xctest_summary(self):
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / "results.json"
            for document in [
                {"coverage": {"lines": {"covered": 3, "executable": 4, "percent": 0}}},
                {"coveredLines": 3, "executableLines": 4, "lineCoverage": 0.75},
                {"data": [{"totals": {"lines": {"covered": 3, "count": 4}}}]},
            ]:
                file.write_text(json.dumps(document))
                result = run("coverage", "summary", tmp, "--minimum", "75", "--json", check=True)
                self.assertEqual(json.loads(result.stdout), dict(covered=3, executable=4, percent=75))
                result = run("coverage", "summary", file, "--minimum", "75.01")
                self.assertEqual(result.returncode, 1)
                self.assertIn(b"coverage below", result.stderr)
            for invalid in [{"coveredLines": 3, "executableLines": 2},
                            {"coverage": {"lines": {"covered": 0, "executable": 0}}},
                            {"coverage": {"error": "missing tool", "lines": {"covered": 1, "executable": 2}}},
                            {"data": []}, None]:
                file.write_text(json.dumps(invalid))
                self.assertEqual(run("coverage", "summary", file).returncode, 1)
            for bad in ["nan", "bad", "-1", "101"]:
                self.assertEqual(run("coverage", "summary", file, "--minimum", bad).returncode, 2)

    @unittest.skipUnless(all(shutil.which(name) for name in ("clang", "llvm-profdata", "llvm-cov")),
                         "requires Clang and LLVM coverage tools")
    def test_llvm_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            source, program = directory / "code sample.c", directory / "program with spaces"
            source.write_text("int main(int argc, char **argv) {\n"
                              "    if (argc > 1) {\n"
                              "        return argv[1][0] == 0;\n"
                              "    }\n"
                              "    return 0;\n"
                              "}\n")
            subprocess.run(["clang", "-O0", "-fprofile-instr-generate", "-fcoverage-mapping",
                            source, "-o", program], check=True, timeout=30)
            profiles = [directory / "first.profraw", directory / "second.profraw"]
            for args, profile in zip([[], ["exercise branch"]], profiles):
                subprocess.run([program, *args], env=dict(os.environ, LLVM_PROFILE_FILE=str(profile)),
                               check=True, timeout=10)
            first = directory / "first"
            result = run("coverage", "export", first, program, profiles[0], "--json", check=True)
            self.assertLess(json.loads(result.stdout)["percent"], 100)
            merged = directory / "merged"
            command = ("coverage", "export", merged, program, *profiles, "--minimum", "100", "--json")
            data = json.loads(run(*command, check=True).stdout)
            self.assertEqual(data["percent"], 100)
            self.assertEqual(data["covered"], data["executable"])
            self.assertEqual(json.loads(run("coverage", "summary", merged, "-j", check=True).stdout), data)
            self.assertEqual({p.name for p in merged.iterdir()},
                             {"Coverage.profdata", "report.txt", "coverage.json", "lcov.info"})
            self.assertIn("100.00%", (merged / "report.txt").read_text())
            self.assertIn("DA:", (merged / "lcov.info").read_text())
            self.assertEqual(run(*command).returncode, 1, "do not replace a previous report")
            broken = directory / "broken"
            self.assertNotEqual(run("coverage", "export", broken, program, directory / "not-found").returncode, 0)
            self.assertFalse(broken.exists())
            self.assertFalse(list(directory.glob("broken.building-*")))


if __name__ == "__main__":
    unittest.main()
