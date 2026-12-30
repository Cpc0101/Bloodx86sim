"""ARM64 UIKit, local app CLI, SFBR, JSON-RPC and loopback viewer."""
import base64
import http.client
import json
import os
from pathlib import Path
import plistlib
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from urllib.parse import urlsplit
import zlib

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "target"
CLI = OUT / "bloodx86sim"
TIDE = OUT / "Tide.app"
sys.path.insert(0, str(OUT))
from app_session import AppSession, AppError


def call(*args, **kw):
    return subprocess.run([CLI, "app", *args], capture_output=True, timeout=25, **kw)


def elements(tree):
    return {x["id"]: x for x in tree["elements"] if x["id"]}


def png_bytes(data):
    # Independent decoder for the filters and chunks used by the native
    # encoder. Verify each CRC and reconstruct unfiltered BGRA rows.
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, packed = 8, bytearray()
    while pos < len(data):
        length, name = struct.unpack_from(">I4s", data, pos)
        pos += 8
        payload = data[pos:pos+length]
        crc, = struct.unpack_from(">I", data, pos+length)
        assert crc == zlib.crc32(name + payload)
        pos += length + 4
        if name == b"IHDR":
            width, height, depth, color, compression, filt, interlace = struct.unpack(">IIBBBBB", payload)
            assert (depth, color, compression, filt, interlace) == (8, 6, 0, 0, 0)
        elif name == b"IDAT":
            packed.extend(payload)
        elif name == b"IEND":
            assert pos == len(data)
            break
    assert name == b"IEND"
    raw = zlib.decompress(packed)
    stride = width * 4
    assert len(raw) == height * (stride + 1)
    result = bytearray()
    prev = bytearray(stride)
    for y in range(height):
        k = y * (stride+1)
        f = raw[k]
        row = bytearray(raw[k+1:k+1+stride])
        if f == 1:
            for i in range(4, stride):
                row[i] = (row[i] + row[i-4]) & 255
        elif f == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 255
        else:
            assert not f
        prev = row
        swapped = row[:]
        swapped[::4], swapped[2::4] = row[2::4], row[::4]
        result.extend(swapped)
    return bytes(result)


class GuestUI(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.probe = self.tmp / "Event Test.app"
        self.probe.mkdir()
        shutil.copy(OUT / "guest/ui.sim", self.probe / "Probe")
        (self.probe / "Info.plist").write_bytes(plistlib.dumps(
            {"CFBundleExecutable": "Probe", "CFBundlePackageType": "APPL"}, fmt=plistlib.FMT_BINARY))

    def exercise_probe(self, framework=None):
        with AppSession(self.probe, size=(190, 96), display=framework) as app:
            before = app.snapshot("bgra")
            self.assertEqual(len(before), 190*96*4)
            def pixel(x, y):
                index = (190*y+x)*4
                return before[index:index+4]
            self.assertEqual(pixel(0, 0), bytes([255]*4))
            self.assertEqual(pixel(11, 10), bytes((255, 0, 0, 255)))
            self.assertEqual(pixel(13, 13), bytes((0, 0, 255, 255)))
            self.assertEqual(png_bytes(app.snapshot()), before)
            self.assertEqual(elements(app.tree())["test"]["frame"], [13, 13, 110, 32])
            with self.assertRaisesRegex(AppError, "miss"):
                app.tap(123, 21)
            with self.assertRaisesRegex(AppError, "miss"):
                app._send("press 26 21 obscured", "ack")
            self.assertTrue(app.lifecycle("background")["background"])
            self.assertEqual(app.tree()["elements"], [])
            with self.assertRaisesRegex(AppError, "miss"):
                app.tap(26, 21)
            self.assertFalse(app.lifecycle("foreground")["background"])
            # Foregrounding an identical view does not consume another slot.
            self.assertEqual(app.seq, 1)
            self.assertEqual(app.press("test")["seq"], 2)
            deadline = time.monotonic() + 5
            while app.seq < 3:
                self.assertLess(time.monotonic(), deadline)
                app.frames(.04)
            after = app.snapshot("bgra")
            self.assertNotEqual(before, after)
            tree = app.tree()
            self.assertTrue(elements(tree)["test"]["selected"])
            self.assertIn("Callback", [e["text"] for e in tree["elements"]])
            self.assertEqual(elements(tree)["test"]["text"], "Done")
            self.assertEqual(app._send("frame", "ack")["seq"], 3)
            self.assertEqual(after, app.snapshot("bgra"))
        self.assertFalse(app.ring.exists())
        return before, after

    def test_ui_and_dispatch(self):
        self.exercise_probe()

    @unittest.skipUnless(os.getenv("BX_TEST_SIMFB"), "requires upstream SimFramebuffer")
    def test_unmodified_framework(self):
        self.assertEqual(self.exercise_probe(), self.exercise_probe(Path(os.environ["BX_TEST_SIMFB"])))

    def test_idle_resume(self):
        with AppSession(TIDE) as reference:
            reference.press("break")
            pixels = reference.snapshot("bgra")
        with AppSession(TIDE, trim_idle_ms=25) as app:
            app.frames(.15)
            app.press("break")
            self.assertEqual(app.snapshot("bgra"), pixels)
            app.frames(.15)
            self.assertEqual(elements(app.tree())["time"]["text"], "05:00")

    def test_form(self):
        form = self.tmp / "Form.app"
        call("build", "-o", form, ROOT / "tests/guest/form.m", check=True)
        result = call("tree", form, "--press", "name", "--type", "中文🌱", "--key", "delete",
                      "--key", "return", "--press", "memo", "--type", "note", check=True)
        self.assertNotIn(b"note", result.stdout)
        fields = elements(json.loads(result.stdout))
        self.assertEqual(fields["name"]["text"], "中文")
        self.assertEqual(fields["status"]["text"], "你好，中文")
        self.assertTrue(fields["memo"]["focused"])
        self.assertEqual(fields["memo"]["text"], "****")
        with AppSession(form, size=(320, 260)) as app:
            with self.assertRaises(AppError) as err:
                app.type_text("unfocused")
            self.assertNotIn("unfocused", str(err.exception))
            app.press("name")
            for bad in ("a\nquit", "a\r", "\0", "bad\x7f", "a"*4097, 1):
                with self.assertRaises(ValueError):
                    app.type_text(bad)
            app.type_text("hold")
            app.press("memo")
            self.assertTrue(elements(app.tree())["name"]["focused"])
            app.key("delete")
            app.press("memo")
            self.assertTrue(elements(app.tree())["memo"]["focused"])
            app.type_text("one")
            screen = app.snapshot("bgra")
            for _ in range(3):
                app.key("delete")
            app.type_text("two")
            # Count changes below y=200. Compare only the secure field.
            self.assertEqual(screen[105*1280:147*1280], app.snapshot("bgra")[105*1280:147*1280])
            app.lifecycle("background")
            app.lifecycle("foreground")
            self.assertFalse(elements(app.tree())["memo"]["focused"])
        actions = [("press", {"id": "name"}), ("type", {"text": "用例"}), ("key", {"name": "delete"}),
                   ("key", {"name": "return"}), ("tree", {})]
        messages = b"".join(json.dumps(dict(jsonrpc="2.0", method="tools/call", id=i,
                                 params=dict(name=a, arguments=b))).encode() + b"\n"
                            for i, (a,b) in enumerate(actions))
        session = call("mcp", form, input=messages, check=True)
        replies = [json.loads(line)["result"] for line in session.stdout.splitlines()]
        self.assertEqual(len(replies), len(actions))
        self.assertFalse(any(r["isError"] for r in replies))
        final = json.loads(replies[-1]["content"][0]["text"])
        self.assertEqual(elements(final)["status"]["text"], "你好，用")

    def test_tide_clock(self):
        with AppSession(TIDE) as app:
            def value(key):
                return elements(app.tree())[key]["text"]
            self.assertEqual(value("time"), "25:00")
            app.press("break")
            self.assertEqual(value("time"), "05:00")
            app.press("increase")
            self.assertEqual(value("duration"), "6 min")
            app.press("preset2")
            app.press("toggle")
            self.assertEqual(value("toggle"), "Pause")
            initial = app.seq
            deadline = time.monotonic() + 5
            while app.seq == initial:
                self.assertLess(time.monotonic(), deadline)
                app.frames(.05)
            self.assertRegex(value("time"), "09:5[5-9]")
            partial = app.snapshot("bgra")
            app._send("frame", "ack")
            self.assertEqual(partial, app.snapshot("bgra"))
            app.press("toggle")
            self.assertEqual(value("toggle"), "Resume")
            now = value("time")
            app.frames(1.15)
            self.assertEqual(value("time"), now)
            app.press("reset")
            self.assertEqual(value("time"), "10:00")
            app.press("focus")
            self.assertEqual(value("time"), "25:00")
            app.press("break")
            self.assertEqual(value("time"), "10:00")

    def test_navigation(self):
        bundle = self.tmp / "Notes.app"
        call("build", "-o", bundle, ROOT / "tests/guest/navigation.m", check=True)
        with AppSession(bundle, size=(356, 450)) as app:
            home = app.snapshot("bgra")
            self.assertEqual(elements(app.tree())["open"]["frame"], [24,228,308,48])
            app.press("open")
            original = app.snapshot("bgra")
            self.assertNotEqual(original, home)
            app.press("edit")
            self.assertNotIn("navigation.back", elements(app.tree()))
            app.press("name")
            app.type_text("Forest")
            app.press("save")
            tree = elements(app.tree())
            self.assertEqual(tree["navigation.title"]["text"], "Forest")
            self.assertNotIn("name", tree)
            renamed = app.snapshot("bgra")
            self.assertNotEqual(renamed[:356*44*4], original[:356*44*4])
            self.assertEqual(renamed[356*44*4:], original[356*44*4:])
            app.press("navigation.back")
            self.assertEqual(elements(app.tree())["state"]["text"], "Visit 2")
            self.assertEqual(home[356*220*4:], app.snapshot("bgra")[356*220*4:])

    def test_scrolling_and_controls(self):
        bundle = self.tmp / "Controls.app"
        call("build", "-o", bundle, ROOT / "tests/guest/controls.m", check=True)
        with AppSession(bundle, size=(320, 280)) as app:
            def pixel(frame, x, y):
                start = (320*y+x)*4
                return list(frame[start:start+4])
            tree = elements(app.tree())
            self.assertEqual(tree["settings"]["offset"], [0, 0])
            self.assertEqual(tree["settings"]["contentSize"], [280, 360])
            self.assertEqual(tree["edge"]["visibleFrame"], [26, 190, 100, 10])
            self.assertNotIn("reset", tree)
            self.assertEqual(tree["level"]["value"], -10)
            pixels = app.snapshot("bgra")
            self.assertEqual(pixel(pixels, 40, 193), [255, 0, 0, 255])
            self.assertEqual(pixel(pixels, 40, 201), [255]*4)
            with self.assertRaises(AppError):
                app.press("reset")
            app.press("edge")
            app.swipe(32, 51, 72, 51)
            app.adjust("level", .75)
            tree = elements(app.tree())
            self.assertEqual(tree["state"]["text"], "Edit 3")
            self.assertEqual(tree["alerts"]["value"], "1")
            self.assertEqual(tree["level"]["position"], .75)
            self.assertEqual(tree["level"]["value"], 5)
            pixels = app.snapshot("bgra")
            self.assertEqual(pixel(pixels, 37, 52), [0, 0, 255, 255])
            self.assertEqual(pixel(pixels, 79, 112), [255, 0, 0, 255])
            app.swipe(230, 112, 29, 112)
            self.assertEqual(elements(app.tree())["state"]["text"], "Edit 4")
            app.swipe(75, 55, 40, 55)
            app.swipe(44, 112, 255, 112)
            self.assertEqual(elements(app.tree())["state"]["text"], "Edit 13")
            # A vertical gesture starting on a control scrolls its parent.
            app.swipe(75, 112, 75, 15)
            app.swipe(75, 188, 75, 25)
            tree = elements(app.tree())
            self.assertEqual(tree["settings"]["offset"], [0, 180])
            self.assertEqual(tree["state"]["text"], "Scrolled")
            self.assertEqual(tree["reset"]["frame"], [26, 125, 120, 48])
            self.assertNotIn("level", tree)
            app.press("reset")
            self.assertEqual(elements(app.tree())["state"]["text"], "Reset")
            for bad in ("0.75", -1, 2, True, float("nan"), float("inf")):
                with self.assertRaises(ValueError):
                    app.adjust("level", bad)
            with self.assertRaises(AppError):
                app.adjust("alerts", 0.5)
            for args in ((0, 0, 0, 0), (0, 0, 320, 1), (1, 280, 2, 3), (True, 1, 2, 3)):
                with self.assertRaises(ValueError):
                    app.swipe(*args)
            for command in ("swipe 1 2 3", "swipe 1 2 3 4 5", "adjust 1 2 x level", "adjust 1 2 1000001 level"):
                with self.assertRaisesRegex(AppError, "invalid"):
                    app._send(command, "ack")
        p = call("tree", bundle, "--adjust", "level", ".75", "--press", "alerts",
                 "--swipe", "80", "155", "80", "25", "--press", "reset", check=True)
        self.assertEqual(elements(json.loads(p.stdout))["state"]["text"], "Reset")
        actions = [("adjust", {"id": "level", "position": .25}), ("tree", {}),
                   ("swipe", {"x": 130, "y": 190, "x2": 130, "y2": 10}), ("tree", {}),
                   ("adjust", {"id": "level", "position": None})]
        messages = b"".join(json.dumps(dict(jsonrpc="2.0", method="tools/call", id=i,
                   params=dict(name=name, arguments=args))).encode()+b"\n" for i, (name, args) in enumerate(actions))
        replies = [json.loads(line)["result"] for line in call("mcp", bundle, input=messages, check=True).stdout.splitlines()]
        self.assertEqual([r["isError"] for r in replies], [False, False, False, False, True])
        self.assertEqual(elements(json.loads(replies[1]["content"][0]["text"]))["level"]["value"], -5)
        self.assertIn("reset", elements(json.loads(replies[3]["content"][0]["text"])))

    def test_command_and_png(self):
        dest = self.tmp / "frame.png"
        cmd = ("capture", TIDE, "--size", "320", "640", "--press", "break",
               "--press", "preset3", "--output", dest)
        first = call(*cmd, check=True)
        payload = dest.read_bytes()
        self.assertEqual(json.loads(first.stdout)["seq"], 3)
        with AppSession(TIDE, size=(320, 640)) as app:
            app.press("break")
            app.press("preset3")
            self.assertEqual(app.snapshot("bgra"), png_bytes(payload))
        self.assertNotEqual(call(*cmd).returncode, 0)
        self.assertEqual(dest.read_bytes(), payload)
        tree = json.loads(call("tree", TIDE, "--tap", "340", "580", check=True).stdout)
        self.assertEqual(elements(tree)["time"]["text"], "26:00")
        for steps in (("--tap", "-1", "0"), ("--press", "missing"), ("--size", "5000", "1")):
            self.assertNotEqual(call("tree", TIDE, *steps).returncode, 0)

    def test_input_framing(self):
        payload = (b"\0wrong\n" + b"z"*600 + b"\n" + b"tap 1\ntap 1 2 3\n"
                   b"tap 9999 10\ntree\r\nquit\n")
        result = subprocess.run([CLI, "exec", "--library-path", OUT / "guest", "--app", self.probe],
                                input=payload, capture_output=True, timeout=10, check=True)
        self.assertEqual([json.loads(k)["event"] for k in result.stdout.splitlines()],
                         ["ready", "invalid", "invalid", "invalid", "invalid", "miss", "tree", "quit"])

    def test_mcp(self):
        def rpc(i, method, **params):
            m = {"jsonrpc": "2.0", "method": method, "params": params}
            if i is not None:
                m["id"] = i
            return json.dumps(m).encode() + b"\n"
        messages = [b"{\n", rpc(1, "initialize", protocolVersion="2025-06-18"),
                    rpc(None, "notifications/initialized"), rpc(2, "tools/list"),
                    rpc(3, "tools/call", name="press", arguments={"id": "break"}),
                    rpc(4, "tools/call", name="tree"), rpc(5, "tools/call", name="snapshot"),
                    rpc(6, "tools/call", name="tap", arguments={"x": -4, "y": 6}),
                    rpc(7, "tools/call", name="unknown"), rpc(8, "ping")]
        out = call("mcp", TIDE, input=b"".join(messages), check=True)
        replies = [json.loads(k) for k in out.stdout.splitlines()]
        self.assertEqual([r["id"] for r in replies], [None, *range(1, 9)])
        self.assertEqual(replies[0]["error"]["code"], -32700)
        self.assertEqual(replies[1]["result"]["protocolVersion"], "2025-06-18")
        self.assertEqual({t["name"] for t in replies[2]["result"]["tools"]},
                         {"tree", "snapshot", "tap", "swipe", "adjust", "press", "type", "key", "background", "foreground"})
        self.assertFalse(replies[3]["result"]["isError"])
        tree = json.loads(replies[4]["result"]["content"][0]["text"])
        self.assertEqual(elements(tree)["time"]["text"], "05:00")
        png = base64.b64decode(replies[5]["result"]["content"][0]["data"], validate=True)
        self.assertEqual(struct.unpack_from(">II", png, 16), (390, 844))
        self.assertTrue(replies[6]["result"]["isError"])
        self.assertEqual(replies[7]["error"]["code"], -32602)
        self.assertEqual(replies[8]["result"], {})

    @unittest.skipUnless(shutil.which("node"), "optional Node.js viewer test")
    def test_viewer_events(self):
        if int(subprocess.check_output(["node", "-p", "process.versions.node.split('.')[0]"])) < 18:
            self.skipTest("viewer event test needs Node.js 18+")
        bundle = self.tmp / "Controls.app"
        call("build", "-o", bundle, ROOT / "tests/guest/controls.m", check=True)
        with subprocess.Popen([CLI, "app", "serve", bundle, "--size", "320", "280"],
                              stdout=subprocess.PIPE) as proc:
            try:
                self.assertTrue(select.select([proc.stdout], [], [], 10)[0])
                url = proc.stdout.readline().decode().strip()
                subprocess.run(["node", ROOT / "tests/app_viewer.mjs", url], timeout=20, check=True)
            finally:
                if proc.poll() is None:
                    proc.send_signal(signal.SIGTERM)
                proc.wait(timeout=6)

    def test_loopback(self):
        with subprocess.Popen([CLI, "app", "serve", TIDE], stdout=subprocess.PIPE) as proc:
            try:
                self.assertTrue(select.select([proc.stdout], [], [], 10)[0])
                url = urlsplit(proc.stdout.readline().decode().strip())
                self.assertEqual(url.hostname, "127.0.0.1")
                policies = []
                def query(path, body=None, **headers):
                    c = http.client.HTTPConnection(url.hostname, url.port, timeout=5)
                    try:
                        data = None
                        if body is not None:
                            headers["Content-Type"] = "application/json"
                            data = json.dumps(body)
                        c.request("GET" if body is None else "POST", path, body=data, headers=headers)
                        response = c.getresponse()
                        policies.append(response.getheader("Content-Security-Policy"))
                        return response.status, response.read()
                    finally:
                        c.close()
                status, html = query("/")
                self.assertEqual(status, 200)
                token = re.search(rb'"X-Blood-Session":"([0-9a-f]{48})"', html).group(1).decode()
                nonce = re.search(rb'<script nonce="([0-9a-f]{48})"', html).group(1).decode()
                self.assertIn("script-src 'nonce-" + nonce + "'", policies[-1])
                self.assertNotEqual(nonce, token)
                self.assertNotIn(nonce.encode(), query("/")[1])
                headers = {"X-Blood-Session": token}
                self.assertEqual(query("/tree")[0], 403)
                self.assertEqual(query("/", Host="elsewhere.invalid")[0], 403)
                self.assertTrue(all(token not in p for p in policies))
                self.assertEqual(query("/event", {"action": "press", "id": "break"},
                                       **headers, Origin="http://elsewhere.invalid")[0], 403)
                self.assertEqual(query("/event", {"action": "press", "id": "break"}, **headers)[0], 200)
                self.assertEqual(elements(json.loads(query("/tree", **headers)[1]))["time"]["text"], "05:00")
                self.assertEqual(json.loads(query("/state", **headers)[1])["seq"], 2)
                self.assertTrue(query("/screen.png", **headers)[1].startswith(b"\x89PNG"))
                self.assertEqual(query("/event", {"action": "tap", "x": False, "y": 0}, **headers)[0], 400)
                self.assertEqual(query("/event", {"action": "unrecognized"}, **headers)[0], 400)
            finally:
                if proc.poll() is None:
                    proc.send_signal(signal.SIGTERM)
                proc.wait(timeout=6)


if __name__ == "__main__":
    unittest.main()
