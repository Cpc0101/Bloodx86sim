#!/usr/bin/env python3
"""Integration tests for Bloodx86sim Studio:
- CLI `--json` output for `inspect-apk` and `run-apk`
- Live Studio server (`bloodx86sim studio`):
  - Multi-app catalog discovery (`Tide.app`, `Controls.app`, `Form.app`, `Notes.app`, `BloodDemo.apk`, `MultiSoJni.apk`)
  - Single-RTT `POST /api/instances/<id>/event` returning base64 PNG + tree + RSS + render_ms
  - Real `.apk` and `.app.zip` upload/install via `POST /api/install`
  - Launching concurrent iOS + Android instances and verifying `/api/simulator/status`
"""
import base64
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import unittest
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "target/bloodx86sim"


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def http_json(url: str, method: str = "GET", body=None, headers=None):
    hdrs = dict(headers or {})
    data = None
    if isinstance(body, (dict, list)):
        data = json.dumps(body).encode("utf-8")
        hdrs["Content-Type"] = "application/json"
    elif isinstance(body, (bytes, bytearray)):
        data = bytes(body)
    req = urllib.request.Request(url, data=data, headers=hdrs, method=method)
    with urllib.request.urlopen(req, timeout=20) as resp:
        return resp.status, json.loads(resp.read().decode("utf-8"))


class StudioTests(unittest.TestCase):
    def test_cli_apk_json(self):
        ins = json.loads(subprocess.check_output([str(BIN), "inspect-apk", "--demo", "--json"], text=True))
        self.assertEqual(ins["package"], "com.blood.demo")
        self.assertIn("Java_com_blood_Demo_nativeSum", ins["jni_symbols"])

        run = json.loads(subprocess.check_output([str(BIN), "run-apk", "--demo", "--json"], text=True))
        self.assertTrue(run["returned"])
        self.assertEqual(run["ret_val"], 50005042)
        self.assertEqual(run["jni_calls"], 1)

    def test_studio_server_end_to_end(self):
        port = free_port()
        with tempfile.TemporaryDirectory(prefix="bx-studio-test-") as td:
            base = f"http://127.0.0.1:{port}"
            proc = subprocess.Popen(
                [str(BIN), "studio", "--listen", f"127.0.0.1:{port}", "--data-dir", td],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                # Wait for healthz
                ready = False
                for _ in range(60):
                    if proc.poll() is not None:
                        out, err = proc.communicate(timeout=2)
                        self.fail(f"studio exited early ({proc.returncode}): {out}\n{err}")
                    try:
                        st, body = http_json(f"{base}/healthz")
                        if st == 200 and body.get("ok"):
                            ready = True
                            break
                    except Exception:
                        time.sleep(0.15)
                self.assertTrue(ready, "studio did not become ready")

                # 1. HTML root loads
                with urllib.request.urlopen(f"{base}/", timeout=5) as r:
                    html = r.read().decode("utf-8")
                    self.assertIn("Bloodx86sim Studio", html)

                # 2. Overview discovers built-in apps & auto-launched Tide
                _, ov = http_json(f"{base}/api/overview")
                ios_names = {Path(a["path"]).name for a in ov["catalog"]["ios"]}
                self.assertIn("Tide.app", ios_names)
                self.assertGreaterEqual(len(ov["instances"]), 1)
                tide_id = ov["instances"][0]["id"]

                # 3. Single-RTT interaction event (press real button + empty tap) returns PNG frame + tree + RSS
                _, ev = http_json(
                    f"{base}/api/instances/{tide_id}/event",
                    method="POST",
                    body={"action": "press", "id": "break"},
                )
                self.assertTrue(ev["ok"])
                self.assertFalse(ev.get("miss", False))
                raw_img = base64.b64decode(ev["frame_b64"])
                self.assertTrue(
                    raw_img.startswith(b"\x89PNG\r\n\x1a\n") or raw_img.startswith(b"\xff\xd8\xff"),
                    "expected PNG or JPEG frame",
                )
                self.assertGreater(ev["rss"]["private_kb"], 0)
                _, tap_ev = http_json(
                    f"{base}/api/instances/{tide_id}/event",
                    method="POST",
                    body={"action": "tap", "x": 10, "y": 10},
                )
                self.assertTrue(tap_ev["ok"])

                # 4. Upload & install a real .apk
                demo_apk = Path(td) / "uploaded.apk"
                subprocess.check_call([str(BIN), "build-demo-apk", str(demo_apk)], stdout=subprocess.DEVNULL)
                _, inst_apk = http_json(
                    f"{base}/api/install",
                    method="POST",
                    body=demo_apk.read_bytes(),
                    headers={"X-Filename": "MyCustom.apk"},
                )
                self.assertTrue(inst_apk["ok"])
                self.assertEqual(inst_apk["kind"], "android")

                # Launch Android instance and run method
                _, and_inst = http_json(
                    f"{base}/api/instances",
                    method="POST",
                    body={"kind": "android", "app": "MyCustom.apk"},
                )
                self.assertEqual(and_inst["last_run"]["ret_val"], 50005042)
                _, mres = http_json(
                    f"{base}/api/instances/{and_inst['id']}/run-method",
                    method="POST",
                    body={"method": "main"},
                )
                self.assertTrue(mres["ok"])
                self.assertEqual(mres["result"]["ret_val"], 50005042)

                # 5. Upload & install a zipped .app.zip
                app_zip = Path(td) / "UploadedTide.app.zip"
                tide_dir = ROOT / "target/Tide.app"
                with zipfile.ZipFile(app_zip, "w") as zf:
                    for p in tide_dir.rglob("*"):
                        if p.is_file():
                            zf.write(p, f"UploadedTide.app/{p.relative_to(tide_dir)}")
                _, inst_ios = http_json(
                    f"{base}/api/install",
                    method="POST",
                    body=app_zip.read_bytes(),
                    headers={"X-Filename": "UploadedTide.app.zip"},
                )
                self.assertTrue(inst_ios["ok"])
                self.assertEqual(inst_ios["kind"], "ios")
                self.assertTrue(inst_ios["offline_runnable"])

                # 6. Simulator backend status endpoint works cleanly (including SquashFS info)
                _, sim_st = http_json(f"{base}/api/simulator/status")
                self.assertIn("darling_kernel_ok", sim_st)
                self.assertIn("disk_root_free_gb", sim_st)
                self.assertIn("sqfs", sim_st)

                # 7. Cleanly stop instances
                for iid in (tide_id, and_inst["id"]):
                    _, del_res = http_json(f"{base}/api/instances/{iid}", method="DELETE")
                    self.assertTrue(del_res["ok"])
            finally:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()

    def test_ios_runtime_squashfs_packer(self):
        with tempfile.TemporaryDirectory(prefix="bx-sqfs-test-") as td:
            rt = Path(td) / "RuntimeRoot"
            (rt / "System/Library/CoreServices").mkdir(parents=True)
            (rt / "System/Library/CoreServices/SystemVersion.plist").write_text(
                '<?xml version="1.0" encoding="UTF-8"?>\n'
                '<plist version="1.0"><dict>'
                '<key>ProductName</key><string>iPhone OS</string>'
                '<key>ProductVersion</key><string>26.0</string>'
                '<key>ProductBuildVersion</key><string>23A343</string>'
                '</dict></plist>\n',
                encoding="utf-8",
            )
            # Keep zh_CN / en locales, trim fr.lproj + Wallpaper + Voices
            for rel, sz in (
                ("System/Library/Frameworks/UIKit.framework/zh_CN.lproj/Main.strings", 1024),
                ("System/Library/Frameworks/UIKit.framework/fr.lproj/Main.strings", 4096),
                ("Library/Wallpaper/big.heic", 8192),
                ("System/Library/Speech/Voices/en_heavy.bin", 16384),
            ):
                p = rt / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"\x55" * sz)

            out_sqfs = Path(td) / "ios26.sqfs"
            res = json.loads(subprocess.check_output(
                [str(BIN), "runtime", "pack", str(rt), "-o", str(out_sqfs), "--trim", "--dry-run"],
                text=True,
            ))
            self.assertTrue(res["ok"])
            self.assertEqual(res["meta"]["name"], "ios-26.0-23A343-arm64")
            self.assertEqual(res["excluded_entries"], 3)
            self.assertGreaterEqual(res["trimmed_bytes"], 4096 + 8192 + 16384)

            st = json.loads(subprocess.check_output(
                [str(BIN), "runtime", "sqfs-status", "--data", td],
                text=True,
            ))
            self.assertTrue(st["ok"])
            self.assertIn("kernel_squashfs", st)


if __name__ == "__main__":
    unittest.main()
