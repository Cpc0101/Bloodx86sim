"""Opt-in tests of the installed x86Sim backend. No boot or Apple runtime required."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import struct
import subprocess
import tempfile
import time
import unittest
import uuid
from urllib.error import HTTPError
from urllib.request import Request, urlopen

CLI = Path(__file__).resolve().parents[1] / "target/bloodx86sim"


class Backend(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.root = Path(td.name)
        runtime = self.root / "session"
        runtime.mkdir(mode=0o700)
        self.env = dict(os.environ, XDG_RUNTIME_DIR=str(runtime),
                        XDG_CONFIG_HOME=str(self.root / "config"),
                        XDG_CACHE_HOME=str(self.root / "cache"),
                        X86SIM_SCRATCH=str(self.root / "scratch"))
        self.app = Path(os.environ["BX_APP"]) if os.environ.get("BX_APP") else None

    def isolate_installation(self):
        # AppRun chooses its own X86SIM_ROOT. For tests that change state,
        # point the installed executable at a private root instead.
        if not self.app or not (self.app / "cli/x86sim").is_file():
            self.skipTest("set BX_APP to the unpacked x86Sim application directory")
        for folder in ["cli", "tools", "host", "linux"]:
            (self.root / folder).symlink_to(self.app / folder)
        (self.root / "var").mkdir()
        (self.root / "runtimes").mkdir()
        self.env.update(BLOODX86SIM_BACKEND=str(self.app / "cli/x86sim"), HOME=str(self.root),
                        X86SIM_ROOT=str(self.root), X86SIM_CONFIG=str(self.root / "x86sim.env"))
        (self.root / "x86sim.env").write_text("")

    def invoke(self, *args, check=True, **kwargs):
        return subprocess.run([CLI, *args], env=self.env, cwd=self.root, check=check,
                              capture_output=True, timeout=30, **kwargs)

    def dormant_device(self, ring_path=None):
        self.isolate_installation()
        device = self.root / "var/device-a64-fixture"
        (device / "data").mkdir(parents=True)
        udid = str(uuid.uuid4()).upper()
        # A device record only. There is neither an OS image nor a running
        # device. Exercise settings that the backend stores between boots.
        fields = dict(HOME=f"/Volumes/SystemRoot{device}/data", SIMULATOR_UDID=udid,
                      SIMULATOR_MODEL_IDENTIFIER="iPhone17,1", SIMULATOR_RUNTIME_VERSION="27.2")
        if ring_path:
            fields["SIMFB_RING"] = "/Volumes/SystemRoot" + str(ring_path)
        (device / "sim.env").write_text("".join(f"{k}={v}\n" for k, v in fields.items()))
        (device / "runtime").write_text("ios-27.2-24B8117-arm64\n")
        return udid

    def test_models_and_runtimes(self):
        models = self.invoke("simctl", "list", "devicetypes").stdout
        self.assertIn(b"iPhone", models)
        self.assertIn(b"iPad", models)
        data = json.loads(self.invoke("simctl", "list", "-j").stdout)
        self.assertEqual(set(data), {"devicetypes", "devices", "pairs", "runtimes"})
        types = data["devicetypes"]
        self.assertIn("iPhone17,1", [item["modelIdentifier"] for item in types])
        self.assertTrue(all(item["width"] > 0 and item["height"] > 0 for item in types))
        self.assertEqual(len({item["identifier"] for item in types}), len(types))
        apple = json.loads(self.invoke("upstream", "tool", "xcrun", "simctl", "list", "-j").stdout)
        for runtime in apple["runtimes"]:
            self.assertTrue(any(runtime.items() <= row.items() for row in data["runtimes"]))
        self.invoke("runtime", "installed")

    @unittest.skipUnless(shutil.which("ld64.lld"), "requires LLVM's Darwin linker")
    def test_imported_runtime_catalog(self):
        from runtime_import import fixture
        self.isolate_installation()
        bundle, _, _, _ = fixture(self.root)
        report = json.loads(self.invoke("runtime", "import", bundle).stdout)
        self.assertEqual(Path(report["runtimeRoot"]).parent.parent, self.root / "runtimes")
        self.assertIn(b"ios-27.2-24B8117-arm64", self.invoke("runtime", "installed").stdout)
        runtimes = json.loads(self.invoke("simctl", "runtime", "list", "-j").stdout)["runtimes"]
        self.assertIn("24B8117", [rt["buildversion"] for rt in runtimes])
        # This only creates a profile. The synthetic runtime cannot boot.
        name = "bx-imported"
        device = self.invoke("simctl", "create", name, "iPhone 16 Pro", "27.2").stdout.decode().strip()
        uuid.UUID(device)
        self.assertEqual(self.invoke("simctl", "getenv", name, "SIMULATOR_UDID").stdout.decode().strip(), device)
        listing = json.loads(self.invoke("simctl", "list", "-j").stdout)
        self.assertEqual(listing["runtimes"], runtimes)
        self.assertEqual(listing["devices"][runtimes[0]["identifier"]][0]["state"], "Shutdown")
        self.invoke("simctl", "delete", device)
        self.assertEqual(json.loads(self.invoke("simctl", "list", "devices", "-j").stdout)["devices"], {})

    def test_developer_tools(self):
        status = json.loads(self.invoke("dev", "status", "--json").stdout)
        self.assertTrue(status["pieces"])
        help_text = self.invoke("xctest", "--help").stdout
        for flag in [b"--xctestrun", b"--junit", b"--coverage", b"--result-bundle", b"--shards"]:
            self.assertIn(flag, help_text)
        self.assertIn(b"Xcode", self.invoke("xcodebuild", "-version").stdout)

    def test_dormant_device_settings_and_errors(self):
        udid = self.dormant_device()
        self.assertEqual(self.invoke("simctl", "getenv", "fixture", "SIMULATOR_UDID").stdout.strip(),
                         udid.encode())
        self.assertEqual(self.invoke("simctl", "getenv", udid, "SIMULATOR_RUNTIME_VERSION").stdout.strip(),
                         b"27.2")
        for key, value in [("appearance", "dark"), ("reduce_motion", "enabled")]:
            self.invoke("simctl", "ui", "fixture", key, value)
            self.assertEqual(self.invoke("simctl", "ui", "fixture", key).stdout.strip(), value.encode())
        self.invoke("simctl", "timezone", "fixture", "Europe/Paris")
        self.invoke("simctl", "locale", "fixture", "--language", "en-CA", "--locale", "en_CA")
        settings = self.invoke("simctl", "env", "fixture", "show").stdout
        for value in [b"Europe/Paris", b"en_CA", b"en-CA"]:
            self.assertIn(value, settings)
        self.invoke("translator", "fixture", "set", "X86SIM_A64_INTERP=42")
        self.assertIn(b"INTERP=42", self.invoke("translator", "fixture", "show").stdout)
        self.invoke("translator", "fixture", "clear")
        url = "https://example.invalid/test-request"
        self.invoke("net", "fixture", "mock", "add", url, "--status", "201", "--body", "fixture text")
        rules = self.invoke("net", "fixture", "mock", "list").stdout
        self.assertIn(url.encode(), rules)
        self.assertIn(b"201", rules)
        self.invoke("net", "fixture", "mock", "clear")
        self.assertNotIn(url.encode(), self.invoke("net", "fixture", "mock", "list").stdout)
        off = self.invoke("simctl", "appinfo", "fixture", "org.bx.demo", check=False)
        self.assertEqual(off.returncode, 149)
        self.assertIn(b"Shutdown", off.stderr)
        for args in [("ax", "fixture", "inspect", "--json"), ("ax", "fixture", "snapshot", "--json"),
                     ("inspect", "fixture", "--list")]:
            result = self.invoke(*args, check=False)
            self.assertEqual(result.returncode, 1)
            self.assertTrue(result.stderr)

    def test_missing_runtime_and_rename(self):
        udid = self.dormant_device()
        result = self.invoke("simctl", "list", "devices", "unavailable", "--json")
        rows = json.loads(result.stdout)["devices"]["com.apple.CoreSimulator.SimRuntime.iOS-27-2"]
        self.assertEqual(len(rows), 1)
        before = rows[0]
        self.assertEqual(before["udid"], udid)
        self.assertFalse(before["isAvailable"])
        preflight = self.invoke("boot", udid, check=False)
        self.assertEqual(preflight.returncode, 1)
        self.assertIn(b"runtime", preflight.stderr.lower())
        self.assertEqual(before["state"], "Shutdown")
        name = "Offline échantillon"
        self.invoke("simctl", "rename", udid, name)
        self.assertEqual(self.invoke("simctl", "getenv", name, "SIMULATOR_UDID").stdout.strip(),
                         udid.encode())
        result = self.invoke("simctl", "list", "devices", "-j", name)
        after = json.loads(result.stdout)["devices"]["com.apple.CoreSimulator.SimRuntime.iOS-27-2"][0]
        self.assertEqual(after, dict(before, name=name))
        self.assertEqual(self.invoke("simctl", "rename", udid, "new\nname", check=False).returncode, 2)
        self.assertEqual(self.invoke("simctl", "rename", udid, "../outside", check=False).returncode, 2)

    def test_shared_frame_interop(self):
        name = "/bx-backend-" + uuid.uuid4().hex
        path = Path("/dev/shm" + name)
        self.addCleanup(path.unlink, missing_ok=True)
        self.dormant_device(ring_path=path)
        self.env["SIMFB_RING_LINUX"] = str(path)
        bgra = bytes([3, 71, 179, 255]) * 32 * 24
        self.invoke("frame", "publish", name, "32", "24", input=bgra)
        self.assertEqual(self.invoke("frame", "--phone", "fixture", "snapshot").stdout, bgra)
        info = json.loads(self.invoke("simctl", "io", "fixture", "enumerate").stdout)
        self.assertEqual((info["width"], info["height"]), (32, 24))
        if shutil.which("ffmpeg"):
            raw = self.invoke("xcrun", "simctl", "io", "fixture", "screenshot", "-")
            self.assertEqual(raw.stdout[:8], b"\x89PNG\r\n\x1a\n")
            self.assertEqual(raw.stdout[-8:-4], b"IEND")
            self.assertIn(b"seq=", raw.stderr)
            image = self.root / "screen capture.jpg"
            self.invoke("simctl", "io", "fixture", "screenshot", "--type=jpeg", image, "--fresh=1")
            self.assertTrue(image.read_bytes().startswith(b"\xff\xd8"))
            self.assertTrue(image.read_bytes().endswith(b"\xff\xd9"))
        self.assertEqual(self.invoke("ctl", "fbring", "size").stdout.strip(), b"32 24")
        png = self.root / "screenshot.png"
        self.invoke("ctl", "simctl", "io", "screenshot", png)
        self.assertEqual(png.read_bytes()[:8], b"\x89PNG\r\n\x1a\n")
        self.assertEqual(struct.unpack_from(">II", png.read_bytes(), 16), (32, 24))
        rgb = self.root / "frames.rgb"
        self.invoke("ctl", "fbring", "capture", rgb, "0.1", "1")
        expected = self.invoke("frame", "snapshot", path, "--format", "fbring").stdout
        self.assertEqual(rgb.read_bytes(), expected)
        self.assertEqual(expected[16:], bytes([179, 71, 3]) * 32 * 24)

    def test_mcp(self):
        messages = [
            {"jsonrpc": "2.0", "id": 1, "method": "initialize",
             "params": {"protocolVersion": "2025-03-26", "capabilities": {},
                        "clientInfo": {"name": "bloodx86sim", "version": "1"}}},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}},
            {"jsonrpc": "2.0", "id": 3, "method": "tools/call",
             "params": {"name": "phones_list", "arguments": {}}},
        ]
        data = "".join(json.dumps(item) + "\n" for item in messages)
        output = self.invoke("mcp", text=True, input=data).stdout
        replies = {msg["id"]: msg for msg in map(json.loads, output.splitlines()) if "id" in msg}
        self.assertIn("tools", replies[1]["result"]["capabilities"])
        tools = {t["name"] for t in replies[2]["result"]["tools"]}
        self.assertTrue({"phones_list", "snapshot", "ax_inspect", "xctest_run",
                         "sim_record_video", "net_log"} <= tools)
        self.assertFalse(replies[3]["result"].get("isError"))
        self.assertIsInstance(json.loads(replies[3]["result"]["content"][0]["text"])["phones"], list)

    @contextmanager
    def running_hub(self, *options):
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            addr = "127.0.0.1:" + str(sock.getsockname()[1])
        server = subprocess.Popen([CLI, "serve", "run", "--listen", addr, *options],
                                  start_new_session=True, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL, env=self.env, cwd=self.root)
        try:
            base = "http://" + addr
            for _ in range(100):
                self.assertIsNone(server.poll(), "hub exited before serving a page")
                try:
                    with urlopen(base + "/readyz", timeout=2) as response:
                        self.assertEqual(response.read().strip(), b"ok")
                        break
                except OSError:
                    time.sleep(0.1)
            else:
                self.fail("hub startup timed out")
            yield base
        finally:
            if server.poll() is None:
                os.killpg(server.pid, signal.SIGTERM)
            server.wait(timeout=5)

    def test_hub(self):
        udid = self.dormant_device() if self.app else None
        with self.running_hub() as base:
            with urlopen(base + "/", timeout=3) as page:
                self.assertEqual(page.status, 200)
                self.assertIn(b"x86sim", page.read().lower())
            for endpoint, field in [("/api/phones", "phones"), ("/api/devices", "simulators")]:
                with urlopen(base + endpoint, timeout=5) as response:
                    self.assertIsInstance(json.load(response)[field], list)
            if udid:
                # Check the public device-hub protocol on a real, offline profile.
                # The backend must refuse video until the guest has started.
                helper = base + "/vendor/serve-sim/helper/" + udid
                with urlopen(helper + "/health", timeout=3) as response:
                    self.assertEqual(json.load(response)["status"], "ok")
                with urlopen(helper + "/config", timeout=3) as response:
                    data = json.load(response)
                    self.assertEqual((data["width"], data["height"]), (1206, 2622))
                for url in [base + "/api/phones/device-a64-fixture/screenshot.png",
                            helper + "/stream.avcc", helper + "/stream.mjpeg"]:
                    with self.assertRaises(HTTPError) as err:
                        urlopen(url, timeout=3)
                    self.assertEqual(err.exception.code, 409)
                    err.exception.close()
            for extension in ["avcc", "mjpeg"]:
                with self.assertRaises(HTTPError) as err:
                    urlopen(base + "/vendor/serve-sim/helper/no-such-" + uuid.uuid4().hex +
                            "/stream." + extension, timeout=4)
                self.assertEqual(err.exception.code, 404)
                err.exception.close()

    def test_http_mcp(self):
        self.dormant_device()
        hello = {"jsonrpc": "2.0", "id": 1, "method": "initialize",
                 "params": {"protocolVersion": "2025-03-26", "capabilities": {},
                            "clientInfo": {"name": "bx-test", "version": "1"}}}
        headers = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"}

        def post(message):
            data = json.dumps(message).encode()
            return urlopen(Request(base + "/mcp", data=data, headers=headers), timeout=5)

        def reply(response, number):
            self.assertEqual(response.status, 200)
            self.assertEqual(response.headers.get_content_type(), "text/event-stream")
            items = [json.loads(line[5:]) for line in response if line.startswith(b"data:")]
            return next(item["result"] for item in items if item.get("id") == number)

        with self.running_hub("--require-token") as base:
            with self.assertRaises(HTTPError) as err:
                post(hello)
            self.assertEqual(err.exception.code, 401)
            err.exception.close()

        # Default mode trusts loopback. Open a streamable HTTP session and
        # terminate only this new, isolated session when done.
        with self.running_hub() as base:
            with post(hello) as response:
                self.assertIn("tools", reply(response, 1)["capabilities"])
                self.assertTrue(response.headers.get("Mcp-Session-Id"))
                headers["Mcp-Session-Id"] = response.headers["Mcp-Session-Id"]
            try:
                with post({"jsonrpc": "2.0", "method": "notifications/initialized"}) as response:
                    self.assertEqual(response.status, 202)
                with post({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}}) as response:
                    self.assertIn("snapshot", {tool["name"] for tool in reply(response, 2)["tools"]})
                message = {"jsonrpc": "2.0", "id": 3, "method": "tools/call",
                           "params": {"name": "phones_list", "arguments": {}}}
                with post(message) as response:
                    rows = json.loads(reply(response, 3)["content"][0]["text"])["phones"]
                    self.assertEqual(len(rows), 1)
            finally:
                request = Request(base + "/mcp", method="DELETE", headers=headers)
                with urlopen(request, timeout=5) as response:
                    self.assertEqual(response.status, 204)


if __name__ == "__main__":
    unittest.main()
