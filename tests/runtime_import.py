"""Offline runtime integration with synthetic ARM64 files, never boot a device."""
import json
import os
from pathlib import Path
import plistlib
import shutil
import struct
import tempfile
import unittest

from guest.cache import cache_fixture
from standalone import CLI, HOST, link, run


def fixture(folder):
    bundle = folder / "iOS 27.2.simruntime"
    root = bundle / "Contents/Resources/RuntimeRoot"
    version = root / "System/Library/CoreServices/SystemVersion.plist"
    version.parent.mkdir(parents=True)
    version.write_bytes(plistlib.dumps(dict(ProductName="iPhone OS", ProductVersion="27.2",
                                           ProductBuildVersion="24B8117"), fmt=plistlib.FMT_BINARY))
    (root.parent / "profile.plist").write_bytes(plistlib.dumps(dict(supportedProductFamilyIDs=[1, 2])))
    main, program = cache_fixture(folder / "guest")
    cache = root / "System/Library/Caches/com.apple.dyld" / main.name
    cache.parent.mkdir(parents=True)
    for part in (main, Path(str(main) + ".01")):
        shutil.copy2(part, cache.parent)
    for name in ("sbin/launchd_sim", "usr/lib/dyld_sim"):
        (root / name).parent.mkdir(parents=True)
        shutil.copy2(program, root / name)
    return bundle, root, cache, program


@unittest.skipUnless(shutil.which("ld64.lld"), "requires LLVM's Darwin linker")
class RuntimeImport(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.bundle, self.root, self.cache, self.program = fixture(self.tmp)
        self.data = self.tmp / "data with spaces"
        self.dest = self.data / "runtimes/ios-27.2-24B8117-arm64"
        self.env = {k: v for k, v in os.environ.items()
                    if not k.startswith(("BLOODX86SIM_", "X86SIM_A64_", "X86SIM_ROOT"))}
        self.env.update(X86SIM_DATA=str(self.data), BLOODX86SIM_BACKEND="/missing/backend")

    def invoke(self, *args, code=0):
        result = run(CLI, *args, env=self.env)
        self.assertEqual(result.returncode, code, result.stderr)
        if not code and result.stdout:
            return json.loads(result.stdout)

    def test_import_and_run(self):
        alias = self.root / "dyld-alias"
        alias.symlink_to("/usr/lib/dyld_sim")
        inspected = self.invoke("runtime", "inspect", self.bundle)
        self.assertEqual(inspected["cacheFiles"], 2)
        self.assertFalse(self.data.exists())
        report = self.invoke("xcrun", "simctl", "runtime", "add", self.bundle)
        root = self.dest / "RuntimeRoot"
        self.assertEqual(report, dict(inspected, runtimeRoot=str(root)))
        self.assertEqual((root.resolve().parent / "profile.plist").read_bytes(),
                         (self.root.parent / "profile.plist").read_bytes())
        self.assertEqual((root / alias.name).resolve(), root.resolve() / "usr/lib/dyld_sim")
        self.assertEqual(str(alias.readlink()), "/usr/lib/dyld_sim")
        self.invoke("runtime", "import", self.root, code=1)
        shutil.rmtree(self.bundle)
        output = self.tmp / "shards"
        self.assertEqual(self.invoke("aot", "cache", root, output)["blocks"], 2)
        self.assertEqual(self.invoke("aot", "cache", self.dest, output)["reused"], 2)
        result = run(CLI, "exec", "--runtime-root", root, "--stats", "--shards", output,
                     self.program, env=self.env, check=True)
        self.assertEqual(json.loads(result.stderr)["aot_hits"], 2)

    def test_absolute_install_name(self):
        name = "/System/Library/Frameworks/Extra.framework/Extra"
        # The helper labels the dylib's function _main. Export a separate function.
        lib = link(self.tmp, "Extra", ".globl _answer\n_answer:\nmov x0,#42\nret",
                   "-dylib", "-install_name", name)
        image = link(self.tmp, "call", "b _answer", "-fixup_chains", str(lib))
        installed = self.root / name.lstrip("/")
        installed.parent.mkdir(parents=True)
        shutil.copy2(lib, installed)
        cmd = (HOST, "--runtime-root", self.root)
        self.assertEqual(run(HOST, image, env=self.env).returncode, 126)
        result = run(*cmd, image, env=self.env)
        self.assertEqual(result.returncode, 42, result.stderr)
        self.assertEqual(run(*cmd, "--dyld-cache", self.cache, image, env=self.env).returncode, 126)
        installed.unlink()
        installed.symlink_to(lib)
        self.assertEqual(run(*cmd, image, env=self.env).returncode, 126)

    def test_invalid_import(self):
        self.invoke("runtime", "import", self.bundle, "--data", self.root, code=1)
        self.assertFalse((self.root / "runtimes").exists())
        link_path = self.root / "bad"
        link_path.symlink_to("../outside")
        self.invoke("runtime", "import", self.root, code=1)
        self.assertEqual(list(self.dest.parent.iterdir()), [])
        link_path.unlink()
        (self.root / "up").symlink_to(".")
        link_path.symlink_to("up/../outside")
        self.invoke("runtime", "import", self.root, code=1)
        self.assertEqual(list(self.dest.parent.iterdir()), [])
        link_path.unlink()
        version = self.root / "System/Library/CoreServices/SystemVersion.plist"
        version.write_bytes(plistlib.dumps(dict(ProductName="iPhone OS", ProductVersion="../bad",
                                               ProductBuildVersion="24B8117")))
        self.invoke("runtime", "import", self.bundle, code=1)
        self.assertFalse(self.dest.exists())

    def remove_cache(self, project):
        self.cache.unlink()
        Path(str(self.cache) + ".01").unlink()
        with (self.root / "usr/lib/dyld_sim").open("ab") as image:
            image.write(f"PROJECT:dyld-{project}.1".encode())

    def test_cache_required(self):
        self.remove_cache(1378)
        report = self.invoke("runtime", "inspect", self.bundle)
        self.assertEqual(report["cacheFiles"], 0)
        self.assertEqual(report["cacheBuilder"], "x86sim-dsc-builder")
        self.invoke("runtime", "import", self.bundle, "--no-build-cache", code=1)
        self.assertFalse(self.data.exists())
        self.env["X86SIM_DSC_BUILDER"] = "/bin/false"
        self.invoke("runtime", "import", self.bundle, code=1)
        self.assertEqual(list(self.dest.parent.iterdir()), [])
        # Even a successful exit is not sufficient without a validated cache.
        self.env["X86SIM_DSC_BUILDER"] = "/bin/true"
        self.invoke("runtime", "import", self.bundle, code=1)
        self.assertEqual(list(self.dest.parent.iterdir()), [])
        self.assertFalse(self.cache.exists())

    def test_cache_directory_link(self):
        self.remove_cache(1340)
        self.cache.parent.rmdir()
        self.cache.parent.symlink_to(self.tmp)
        self.invoke("runtime", "import", self.bundle, code=1)
        self.assertFalse(self.data.exists())

    def build_fixture_cache(self, project):
        app = Path(os.environ.get("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
        suffix = "-1323" if project < 1376 else ""
        builder = "x86sim-dsc-builder" + suffix
        if not (app / "bin" / builder).is_file():
            self.skipTest("requires x86Sim's " + builder)
        self.env[builder.upper().replace("-", "_")] = str(app / "bin" / builder)
        self.remove_cache(project)
        # A constant-return test dylib has no inter-segment references. LLD
        # does not emit split-seg info, so reuse its LC_FUNCTION_STARTS space
        # for an empty v2 relocation list in this unsigned fixture.
        name = "/usr/lib/libSystem.B.dylib"
        image = link(self.tmp, "fixture.dylib", "mov x0,#42\nret", "-dylib",
                     "-install_name", name, "-fixup_chains", "-no_adhoc_codesign")
        raw = bytearray(image.read_bytes())
        pos = 32
        for _ in range(struct.unpack_from("<I", raw, 16)[0]):
            kind, length = struct.unpack_from("<II", raw, pos)
            if kind == 0x26:
                off, size = struct.unpack_from("<II", raw, pos + 8)
                self.assertGreaterEqual(size, 2)
                struct.pack_into("<I", raw, pos, 0x1e)
                raw[off:off+size] = b"\x7f" + bytes(size - 1)
                break
            pos += length
        else:
            self.fail("missing LC_FUNCTION_STARTS")
        (self.root / name[1:]).write_bytes(raw)
        report = self.invoke("simctl", "runtime", "add", self.bundle)
        self.assertEqual(report["cacheBuilder"], builder)
        self.assertEqual(report["cacheFiles"], 1)
        self.assertFalse(self.cache.exists())
        root = Path(report["runtimeRoot"])
        installed = root / self.cache.relative_to(self.root)
        cache = installed.read_bytes()
        off, count = struct.unpack_from("<II", cache, 448)
        self.assertEqual(count, 4)
        mtime, inode, path = struct.unpack_from("<QQI", cache, off + 8)
        self.assertEqual(cache[path:].split(b"\0", 1)[0].decode(), name)
        stat = (root / name[1:]).stat()
        expected = (int(stat.st_mtime), stat.st_ino) if suffix else (0, 0)
        self.assertEqual((mtime, inode), expected)
        shards = self.tmp / "shards"
        built = self.invoke("aot", "cache", root, shards)
        self.assertEqual(built["shards"], 4)
        self.assertGreater(built["blocks"], 0)
        self.assertEqual(self.invoke("aot", "cache", root, shards)["reused"], 4)
        if suffix:
            # A copied on-disk cache would retain the first installation's
            # inode. Verify that import rebuilds it at its new location.
            new = self.invoke("runtime", "import", root, "--data", self.tmp / "second")
            second = Path(new["runtimeRoot"])
            data = (second / self.cache.relative_to(self.root)).read_bytes()
            off, = struct.unpack_from("<I", data, 448)
            updated, = struct.unpack_from("<Q", data, off + 16)
            self.assertNotEqual(updated, inode)
            self.assertEqual(updated, (second / name[1:]).stat().st_ino)

    def test_build_portable_cache(self):
        self.build_fixture_cache(1378)

    def test_build_on_disk_cache(self):
        self.build_fixture_cache(1340)

    def disk_image(self):
        from guest.disk_image import dmg
        app = Path(os.environ.get("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
        if not (self.env.get("BX_7Z") or (app / "bin/7zz").is_file() or
                shutil.which("7zz") or shutil.which("7z")):
            self.skipTest("requires 7-Zip with DMG support")
        volume = self.tmp / "Installer"
        volume.mkdir()
        self.bundle.rename(volume / self.bundle.name)
        image = self.tmp / "Simulator image.dmg"
        image.write_bytes(dmg(volume))
        shutil.rmtree(volume)
        return image

    def test_local_disk_image(self):
        (self.root / "absolute").symlink_to("/usr/lib/dyld_sim")
        (self.root / "usr/lib/link").symlink_to("dyld_sim")
        (self.root / "usr/lib/dyld_sim").chmod(0o755)
        image = self.disk_image()
        original = image.read_bytes()
        result = self.invoke("runtime", "inspect", image)
        self.assertEqual(result["cacheFiles"], 2)
        self.assertEqual(result["image"], str(image))
        self.assertIsNone(result["runtimeRoot"])
        self.assertFalse(self.data.exists())
        report = self.invoke("simctl", "runtime", "add", image, "--no-build-cache")
        root = Path(report["runtimeRoot"])
        self.assertEqual(root, self.dest / "RuntimeRoot")
        self.assertTrue((root.resolve().parent / "profile.plist").is_file())
        binary = root.resolve() / "usr/lib/dyld_sim"
        self.assertTrue(os.access(binary, os.X_OK))
        for path in ("absolute", "usr/lib/link"):
            self.assertEqual((root / path).resolve(), binary)
            self.assertFalse((root / path).readlink().is_absolute())
        run(CLI, "exec", "--runtime-root", root, self.program, env=self.env, check=True)
        self.invoke("runtime", "import", image, code=1)
        self.assertEqual(list(self.data.iterdir()), [self.data / "runtimes"])
        self.assertEqual(image.read_bytes(), original)

    def test_existing_runtimes(self):
        image = self.disk_image()
        self.data.mkdir()
        other = self.tmp / "elsewhere"
        other.mkdir()
        self.dest.parent.symlink_to(other)
        self.invoke("runtime", "import", image, code=1)
        self.assertEqual(list(other.iterdir()), [])
        self.dest.parent.unlink()
        self.dest.parent.mkdir()
        self.invoke("runtime", "import", image)
        self.assertEqual(list(self.dest.parent.iterdir()), [self.dest])

    def test_disk_image_escape(self):
        (self.root / "bad").symlink_to("../outside")
        image = self.disk_image()
        self.invoke("runtime", "import", image, code=1)
        self.assertEqual(list(self.data.iterdir()), [])
        image.write_bytes(image.read_bytes()[:256])
        self.invoke("runtime", "inspect", image, code=1)
        self.assertFalse(self.dest.exists())

    def test_subcache_identity(self):
        part = Path(str(self.cache) + ".01")
        # Honor the suffix table even for a non-numeric suffix and ignore stray files.
        raw = bytearray(self.cache.read_bytes())
        struct.pack_into("<32s", raw, 792, b".data")
        self.cache.write_bytes(raw)
        sub = part.rename(str(self.cache) + ".data")
        part.write_bytes(b"stray")
        out = self.tmp / "shards"
        self.invoke("aot", "cache", self.bundle, out)
        manifest = (out / "manifest.json").read_bytes()
        original = sub.read_bytes()
        for off in (88, 576):
            damaged = bytearray(original)
            damaged[off] ^= 1
            sub.write_bytes(damaged)
            self.invoke("runtime", "import", self.bundle, code=1)
            self.invoke("aot", "cache", self.cache, out, code=1)
            self.assertEqual((out / "manifest.json").read_bytes(), manifest)
        sub.unlink()
        self.invoke("runtime", "inspect", self.bundle, code=1)
        self.assertFalse(self.dest.exists())


if __name__ == "__main__":
    unittest.main()
