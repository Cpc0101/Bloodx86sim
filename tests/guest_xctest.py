"""Verify the SDK-free XCTest coordinator against executable guest bundles."""
import json
import plistlib
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

OUT = Path(__file__).resolve().parents[1] / "target"
UNITS = OUT / "guest/Units.xctest"
TIDE = OUT / "Tide.app"
UI = OUT / "TideTests.xctest"


def run(*args):
    return subprocess.run([OUT / "bloodx86sim", "app", "test", *args], capture_output=True, timeout=20)


class Runner(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name)

    def test_host(self):
        xml = self.path / "report.xml"
        p = run(UI, "--host", TIDE, "--junit", xml, "--json", "-")
        self.assertEqual(p.returncode, 0, p.stderr)
        result = json.loads(p.stdout)
        self.assertEqual(result["tests"], 2)
        self.assertEqual(result["passed"], 2)
        self.assertGreater(result["duration_ns"], 0)
        report = ET.parse(xml).getroot()
        self.assertEqual([t.attrib["name"] for t in report], ["testDuration", "testStartAndPause"])
        self.assertEqual(report.attrib["failures"], "0")

    def test_input_fields(self):
        self.run_example("form")

    def test_navigation(self):
        self.run_example("navigation")

    def test_controls(self):
        self.run_example("controls")

    def run_example(self, source):
        form = self.path / (source.title() + ".app")
        tests = self.path / (source.title() + "Tests.xctest")
        for bundle, name in ((form, source+".m"), (tests, source+"_tests.m")):
            subprocess.run([OUT / "bloodx86sim", "app", "build", "-o", bundle,
                            OUT.parent / "tests/guest" / name], check=True, capture_output=True)
        p = run(tests, "--host", form, "--json", "-")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(json.loads(p.stdout)["passed"], 1)

    def test_timers(self):
        self.run_units("timers", 6)

    def test_collections(self):
        self.run_units("collections", 5)

    def run_units(self, source, count):
        tests = self.path / (source.title() + ".xctest")
        subprocess.run([OUT / "bloodx86sim", "app", "build", "-o", tests,
                        OUT.parent / "tests/guest" / (source+".m")], check=True, capture_output=True)
        p = run(tests, "--json", "-")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(json.loads(p.stdout)["passed"], count)

    def test_discovery(self):
        p = run(UNITS, "--list", "--json", "-")
        self.assertEqual(p.returncode, 0, p.stderr)
        result = json.loads(p.stdout)
        names = [e["name"] for e in result["cases"]]
        self.assertEqual(names, sorted(names))
        self.assertEqual(len(names), 9)
        self.assertFalse(any("Ignored" in n or "ReturnValue" in n for n in names))
        self.assertTrue(all(e["status"] == "discovered" for e in result["cases"]))
        p = run(UNITS, "--only-testing", "Nothing")
        self.assertNotEqual(p.returncode, 0)
        self.assertIn(b"no matching tests", p.stderr)

    def test_filters_repeat_and_skip(self):
        file = self.path / "unit results.json"
        xml = self.path / "report.xml"
        cmd = (UNITS, "--only-testing", "Units", "--only-testing", "Failures/testTimeout",
               "--skip-testing", "Failures", "--skip-testing", "Units/testThrows", "--repeat", "2",
               "--json", file, "--junit", xml)
        p = run(*cmd)
        self.assertEqual(p.returncode, 0, p.stderr)
        content = file.read_bytes()
        result = json.loads(content)
        self.assertEqual((result["tests"], result["failed"], result["skipped"]), (6, 0, 2))
        self.assertEqual([t["iteration"] for t in result["cases"]], [1,1,1,2,2,2])
        self.assertEqual(len(ET.parse(xml).findall("testcase/skipped")), 2)
        self.assertNotEqual(run(*cmd).returncode, 0)
        self.assertEqual(file.read_bytes(), content)

    def test_failure_events(self):
        xml = self.path / "escaped.xml"
        p = run(UNITS, "--only-testing", "Failures", "--json", "-", "--junit", xml)
        self.assertEqual(p.returncode, 1, p.stderr)
        cases = json.loads(p.stdout)["cases"]
        self.assertEqual(len(cases), 5)
        self.assertTrue(all(len(c["failures"]) == 1 and c["status"] == "failed" for c in cases))
        line = cases[0]["failures"][0]
        self.assertTrue(line["expected"])
        self.assertGreater(line["line"], 0)
        self.assertTrue(line["file"].endswith("units.m"))
        texts = [f.attrib["message"] for f in ET.parse(xml).findall("testcase/failure")]
        for expected in ["one & two <example>", "fulfilled too many", "out of order", "unexpected", "timed out"]:
            self.assertTrue(any(expected in s for s in texts), texts)
        self.assertNotIn("not reached", p.stdout.decode())

    def test_bad_image_and_timeout(self):
        bundle = self.path / "Type.xctest"
        bundle.mkdir()
        (bundle / "Info.plist").write_bytes(plistlib.dumps(dict(CFBundleExecutable="Wrong", CFBundlePackageType="BNDL")))
        shutil.copy(TIDE / "Tide", bundle / "Wrong")
        p = run(bundle)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn(b"expected an ARM64 Mach-O bundle", p.stderr)
        output = self.path / "incomplete.json"
        p = run(UI, "--host", TIDE, "--timeout", "0.00001", "--json", output)
        self.assertNotEqual(p.returncode, 0)
        self.assertFalse(output.exists())
        self.assertIn(b"exceeded", p.stderr)


if __name__ == "__main__":
    unittest.main()
