"""Link actual ARM64 Simulator executables using LLVM. No Apple SDK required."""
import json
import os
from pathlib import Path
import select
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "target/arm64host"
CLI = ROOT / "target/bloodx86sim"
GUEST = ROOT / "tests/guest"


def link(tmp, name, source, *options):
    obj = tmp / (name + ".o")
    program = tmp / name
    if isinstance(source, str):
        assembly = tmp / (name + ".s")
        assembly.write_text(".text\n.globl _main\n_main:\n" + source + "\n")
        source = assembly
    subprocess.run(["clang", "-target", "arm64-apple-ios17.0-simulator", "-ffreestanding",
                    "-fno-stack-protector", "-Oz", "-c", source, "-o", obj], check=True)
    subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "ios-simulator",
                    "17.0", "17.0", "-e", "_main", "-o", program, obj, *options], check=True)
    return program


def system_stub(tmp, symbols):
    # An export declaration for the linker, no SDK or implementations.
    stub = tmp / "libSystem.tbd"
    stub.write_text("--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios-simulator ]\n"
                    "install-name: '/usr/lib/libSystem.B.dylib'\nexports:\n"
                    "  - targets: [ arm64-ios-simulator ]\n"
                    "    symbols: [ " + ", ".join("_" + s for s in symbols) + " ]\n...\n")
    return stub


def system_guest(tmp, source, symbols):
    return link(tmp, source.stem, source, "-fixup_chains", str(system_stub(tmp, symbols)))


def run(*args, **kwargs):
    return subprocess.run(args, capture_output=True, timeout=8, **kwargs)


@unittest.skipUnless(shutil.which("ld64.lld"), "requires LLVM's Darwin linker ld64.lld")
class Standalone(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)

    def test_compiled_c(self):
        image = link(self.tmp, "arguments", GUEST / "arguments.c")
        args = ["hello ", "world\n"]
        expected = b"hello world\nexecutable_path=" + bytes(image)
        self.assertEqual(run(HOST, image, *args, check=True).stdout, expected)
        self.assertEqual(run(CLI, "exec", image, *args, check=True).stdout, expected)
        self.assertEqual(run(HOST, image).returncode, 30)
        # mldr supplies an executable separately from the guest's argv[0].
        env = dict(os.environ, X86SIM_A64_EXE=str(image))
        self.assertEqual(run(HOST, *args, env=env, check=True).stdout, expected)

    def test_profile_to_aot(self):
        image = link(self.tmp, "profile", GUEST / "arguments.c")
        args = (HOST, image, "one", "two")
        live, cache = self.tmp / "app.live", self.tmp / "app.baot"
        env = dict(os.environ, BLOODX86SIM_STATS="1")
        before = run(*args, env=dict(env, BLOODX86SIM_PROFILE=str(live)), check=True)
        first = json.loads(before.stderr)
        self.assertGreater(first["jit_compiles"], 0)
        self.assertGreaterEqual(struct.unpack_from("<Q", live.read_bytes(), 8)[0], 1 << 32)
        build = (CLI, "aot", "maintain", image, live, cache)
        run(*build, check=True)
        self.assertNotIn(b"reused=0", run(*build, check=True).stdout)
        env.update(BLOODX86SIM_AOT=str(cache))
        after = run(*args, env=env, check=True)
        second = json.loads(after.stderr)
        self.assertEqual(before.stdout, after.stdout)
        self.assertEqual(first["instructions"], second["instructions"])
        self.assertEqual(second["jit_compiles"], 0)
        self.assertGreater(second["aot_hits"], 0)
        self.assertGreater(second["chained"], 0)
        for protected in (image, cache):
            prior = protected.read_bytes()
            self.assertEqual(run(*args, env=dict(env, BLOODX86SIM_PROFILE=str(protected))).returncode, 126)
            self.assertEqual(prior, protected.read_bytes())
        other = link(self.tmp, "new", "mov x0,#0\nret")
        self.assertEqual(run(HOST, other, env=env).returncode, 126)

    def test_environment(self):
        image = link(self.tmp, "env", """
            ldr x1, [x2]
            ldr x8, [x2, #8]
            cbnz x8, Lfail
            mov x0, #1
            mov x2, #8
            mov x16, #4
            svc #0x80
            mov x0, #0
            ret
        Lfail:
            mov x0, #42
            ret""")
        env = {"NAME": "old", "X86SIM_A64_GENV_NAME": "new", "X86SIM_A64_JIT": "host only"}
        self.assertEqual(run(HOST, image, env=env, check=True).stdout, b"NAME=new")

    def test_stdio_and_time(self):
        image = link(self.tmp, "stdio", """
            sub sp, sp, #64
            mov x0, sp
            mov x1, #0
            mov x16, #116
            svc #0x80
            b.cs Lfail
            ldr x5, [sp]
            cbz x5, Lfail
            mov x0, #0
            mov x1, sp
            mov x2, #16
            mov x16, #3
            svc #0x80
            b.cs Lfail
            mov x2, x0
            mov x0, #2
            mov x16, #4
            svc #0x80
            mov x0, #37
            mov x16, #1
            svc #0x80
        Lfail:
            mov x0, #1
            ret""")
        payload = b"\0abc\xff\x80"
        result = run(HOST, image, input=payload)
        self.assertEqual(result.returncode, 37, result.stderr)
        self.assertEqual(result.stderr, payload)

    def test_vm(self):
        image = link(self.tmp, "vm", GUEST / "vm.s")
        result = run(HOST, image)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"")
        cases = ["mov x1, #0\nldr x0, [x1]", "adr x1, _main\nstr x0, [x1]",
                 "mov x1, sp\nbr x1", """mov x0,#0
                 mov x1,#8
                 mov x2,#1
                 mov x3,#0x1002
                 mov x16,#197
                 svc #0x80
                 str x1,[x0]"""]
        for i, src in enumerate(cases):
            with self.subTest(case=i):
                image = link(self.tmp, "fault", src + "\nret")
                failure = run(HOST, image)
                self.assertEqual(failure.returncode, 139, failure.stderr)
                self.assertIn(b"reason=6", failure.stderr)

    def test_fat_and_invalid(self):
        image = link(self.tmp, "thin", "mov x0,#17\nret")
        thin = image.read_bytes()
        for wide in (False, True):
            fmt = ">IIQQII" if wide else ">IIIII"
            offset = 16384
            header = struct.pack(">II", 0xcafebabe + wide, 2)
            for cpu, start in [(0x1000007, 4096), (0x100000c, offset)]:
                header += struct.pack(fmt, cpu, 0, start, len(thin) if start == offset else 32,
                                      12, *([0] if wide else []))
            fat = self.tmp / "fat"
            data = header.ljust(offset, b"\0") + thin
            fat.write_bytes(data)
            for tool in [(HOST,), (CLI, "run-macho")]:
                self.assertEqual(run(*tool, fat).returncode, 17)
            for bad in [data[:16], data[:-1], data[:offset] + b"bad!" + thin[4:]]:
                fat.write_bytes(bad)
                self.assertNotIn(run(HOST, fat).returncode, (0, 17))
        # Locate the __TEXT segment and LC_MAIN using their on-disk fields.
        commands = {}
        pos = 32
        for _ in range(struct.unpack_from("<I", thin, 16)[0]):
            cmd, size = struct.unpack_from("<II", thin, pos)
            commands[thin[pos + 8:pos + 24].rstrip(b"\0") if cmd == 25 else cmd] = pos
            pos += size
        text = commands[b"__TEXT"]
        tests = [(16, "I", 1 << 30), (text + 4, "I", 16), (text + 32, "Q", 2**64 - 1),
                 (text + 40, "Q", 2**64 - 1), (text + 60, "I", 1), (text + 64, "I", 3000),
                 (commands[0x80000028] + 8, "Q", len(thin) + 4)]
        for offset, fmt, value in tests:
            broken = bytearray(thin)
            struct.pack_into("<" + fmt, broken, offset, value)
            image.write_bytes(broken)
            self.assertEqual(run(HOST, image).returncode, 126)
            self.assertEqual(run(CLI, "run-macho", image).returncode, 1)

    @unittest.skipUnless(shutil.which("gdb-multiarch"), "requires gdb-multiarch")
    def test_gdb(self):
        image = link(self.tmp, "step", "mov x0,#5\nadd x0,x0,#1\nmov x0,#0\nret")
        path = self.tmp / "gdb.sock"
        env = dict(os.environ, BLOODX86SIM_GDB=str(path))
        with subprocess.Popen([HOST, image], env=env, stderr=subprocess.PIPE) as host:
            try:
                self.assertTrue(select.select([host.stderr], [], [], 5)[0])
                self.assertIn(b"waiting for GDB", host.stderr.readline())
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)
                gdb = Path(shutil.which("gdb-multiarch"))
                result = run(gdb, "--data-directory=" + str(gdb.parent.parent / "share/gdb"),
                             "-nx", "-q", "-batch", "-ex", "set debuginfod enabled off",
                             "-ex", "target remote " + str(path), "-ex", "stepi", "-ex", "p/x $x0",
                             "-ex", "break *($pc+4)", "-ex", "continue", "-ex", "p/x $x0",
                             "-ex", "continue")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(b"$1 = 0x5", result.stdout)
                self.assertIn(b"$2 = 0x6", result.stdout)
                self.assertIn(b"exited normally", result.stdout)
                self.assertEqual(host.wait(timeout=3), 0)
                self.assertFalse(path.exists())
            finally:
                if host.poll() is None:
                    host.terminate()

    def test_guest_runtime(self):
        names = ("malloc calloc realloc free posix_memalign getenv pthread_create pthread_join "
                 "pthread_self pthread_get_stacksize_np pthread_key_create pthread_key_delete "
                 "pthread_getspecific pthread_setspecific pthread_mutex_lock pthread_mutex_unlock "
                 "pthread_cond_wait pthread_cond_signal printf").split()
        program = system_guest(self.tmp, GUEST / "threads.c", names)
        result = run(HOST, program, env=dict(os.environ, BX_VALUE="value"))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"guest threads 42, destructors 2\n")

    def test_guest_signals(self):
        names = ("sigaction sigaltstack sigsetjmp siglongjmp raise puts qsort").split()
        program = system_guest(self.tmp, GUEST / "signals.c", names)
        result = run(HOST, program)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"signal recovery ok\n")

    def test_events(self):
        names = ("kqueue kevent64 poll select pipe close pthread_create pthread_join __ulock_wait "
                 "read write os_sync_wake_by_address_all __error").split()
        image = system_guest(self.tmp, GUEST / "events.c", names)
        result = run(HOST, image)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_dispatch(self):
        names = ("dispatch_semaphore_create dispatch_semaphore_wait dispatch_semaphore_signal "
                 "dispatch_group_create dispatch_group_wait dispatch_group_async_f dispatch_group_notify_f "
                 "dispatch_queue_create dispatch_get_global_queue dispatch_sync_f dispatch_source_create "
                 "_dispatch_source_type_timer dispatch_set_context dispatch_resume dispatch_release "
                 "dispatch_source_set_timer dispatch_source_set_event_handler_f dispatch_source_cancel "
                 "dispatch_source_testcancel dispatch_time dispatch_walltime pthread_main_np").split()
        image = system_guest(self.tmp, GUEST / "dispatch.c", names)
        result = run(HOST, image)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_darwin_api(self):
        guest = system_guest(self.tmp, GUEST / "darwin_calls.c", ["getpid", "sysctlbyname"])
        bridge = self.tmp / "bridge"
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "runtime",
                        GUEST / "darwin_api.c", ROOT / "target/libblood_arm64jit.so", "-o", bridge],
                       check=True)
        result = run(bridge, guest)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr.count(b"cannot read"), 1)

    def test_shared_memory(self):
        names = ("open close unlink dup pwrite pread ftruncate munmap mprotect mmap mach_task_self_ "
                 "mach_make_memory_entry_64 mach_vm_map mach_port_deallocate").split()
        guest = system_guest(self.tmp, GUEST / "sharing.c", names)
        sentinel = self.tmp / "existing"
        sentinel.write_bytes(b"unmodified")
        result = run(HOST, guest, sentinel, env=dict(os.environ, TMPDIR=str(self.tmp)))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(sentinel.read_bytes(), b"unmodified")

    def test_dynamic_dependencies(self):
        names = ("puts strcmp atexit dlopen dlsym dlerror dlclose dladdr _dyld_image_count "
                 "_dyld_get_image_header _dyld_get_image_name _dyld_get_image_vmaddr_slide "
                 "_dyld_register_func_for_add_image _NSGetExecutablePath _NSGetArgc "
                 "_NSGetArgv _NSGetEnviron __cxa_atexit").split()
        stub = system_stub(self.tmp, names)
        # dyld_stub_binder is an assembly symbol without the C underscore.
        stub.write_text(stub.read_text().replace("_puts,", "_puts, dyld_stub_binder,"))
        (self.tmp / "plugins").mkdir()
        (self.tmp / "libs").mkdir()
        for style in ("-fixup_chains", "-no_fixup_chains"):
            with self.subTest(fixups=style):
                def library(directory, name, source, *args):
                    return link(self.tmp, directory + "/" + name, GUEST / source,
                                "-dylib", "-install_name", "@rpath/" + name, style,
                                str(stub), *args)
                leaf = library("libs", "libleaf.dylib", "leaf.c")
                branch = library("libs", "libbranch.dylib", "branch.c", str(leaf))
                library("plugins", "extra.dylib", "extra.c", str(branch))
                image = link(self.tmp, "multi", GUEST / "dependencies.c", style,
                             "-rpath", "@executable_path/libs", str(branch), str(stub))
                (self.tmp / "invalid.dylib").write_bytes(b"bad!" * 4096)
                result = run(HOST, image, "x")
                self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
                self.assertEqual(result.stdout, b"leaf init\nbranch init\nmain init\n"
                                 b"plugin init\nmain\nbye\nbranch fini\nleaf fini\n")
                for protected in (leaf, self.tmp / "plugins/extra.dylib"):
                    before = protected.read_bytes()
                    env = dict(os.environ, BLOODX86SIM_PROFILE=str(protected))
                    self.assertEqual(run(HOST, image, "x", env=env).returncode, 126)
                    self.assertEqual(protected.read_bytes(), before)
                old = leaf.read_bytes()
                for data in (old[:128], b"bad!" + old[4:]):
                    leaf.write_bytes(data)
                    result = run(HOST, image, "x")
                    self.assertEqual(result.returncode, 126, result.stderr)
                    self.assertEqual(result.stdout, b"")

    def test_dyld_cache(self):
        from guest.cache import cache_fixture
        main, image = cache_fixture(self.tmp)
        sub = Path(str(main) + ".01")
        env = dict(os.environ, BLOODX86SIM_DYLD_CACHE=str(main))
        result = run(HOST, image, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(run(HOST, image).returncode, 126)
        for protected in (main, sub):
            before = protected.read_bytes()
            settings = dict(env, BLOODX86SIM_PROFILE=str(protected))
            self.assertEqual(run(HOST, image, env=settings).returncode, 126)
            self.assertEqual(protected.read_bytes(), before)
        # Slide data applies only to the second non-executable mapping.
        names = ("_dyld_get_shared_cache_range _dyld_get_shared_cache_uuid "
                 "__shared_region_check_np").split()
        probe = system_guest(self.tmp, GUEST / "cache_probe.c", names)
        original = main.read_bytes()
        for version in (2, 3, 5):
            with self.subTest(version=version):
                data = bytearray(original)
                struct.pack_into("<QQ", data, 56, 1024, 64)
                base = 0x180000000
                if version == 2:
                    struct.pack_into("<6IQQH", data, 1024, 2, 16384, 40, 1, 42, 0,
                                     0xffff << 40, base, 0x80)
                    values = (0x4800 | (2 << 40), 0x10800)
                else:
                    struct.pack_into("<4IQH", data, 1024, version, 16384, 1, 0, base, 0x200)
                    values = ((base + 0x4800) | (1 << 51), base + 0x10800) if version == 3 else (
                        0x4800 | (1 << 52), 0x10800)
                struct.pack_into("<QQ", data, 0x8200, *values)
                main.write_bytes(data)
                result = run(HOST, probe, env=env)
                self.assertEqual(result.returncode, 0, result.stderr)
                # A chain crossing the mapping, or requiring authentication,
                # must fail without executing any guest instruction.
                struct.pack_into("<H", data, 1024 + (40 if version == 2 else 24), 0x3fff)
                main.write_bytes(data)
                self.assertEqual(run(HOST, probe, env=env).returncode, 126)
        main.write_bytes(original)
        content = sub.read_bytes()
        for offset, fmt, value in [(88, "Q", 0), (576, "Q", 0x180000000),
                                   (584, "Q", 2**64 - 1), (604, "I", 7),
                                   (0x4108, "I", 2**32 - 1)]:
            data = bytearray(content)
            struct.pack_into("<" + fmt, data, offset, value)
            sub.write_bytes(data)
            self.assertEqual(run(HOST, image, env=env).returncode, 126)
        sub.unlink()
        self.assertEqual(run(HOST, image, env=env).returncode, 126)

    def test_tlv(self):
        names = "pthread_create pthread_join _tlv_bootstrap _tlv_atexit printf".split()
        result = run(HOST, system_guest(self.tmp, GUEST / "tlv.c", names))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"TLS 64, cleanups 5\n")

    def test_requires_dyld(self):
        dylib = link(self.tmp, "test.dylib", "ret", "-dylib", "-install_name", "/test.dylib")
        image = link(self.tmp, "dynamic", "mov x0,#0\nret", str(dylib))
        result = run(HOST, image)
        self.assertEqual(result.returncode, 126)
        self.assertIn(b"dyld", result.stderr)


if __name__ == "__main__":
    unittest.main()
