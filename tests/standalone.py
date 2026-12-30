"""Link actual ARM64 Simulator executables using LLVM. No Apple SDK required."""
from collections import Counter
import json
import os
import plistlib
from pathlib import Path
import select
import shutil
import struct
import subprocess
import tempfile
import time
import uuid
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOLS = Path(os.environ.get("BX_TEST_TOOLS", ROOT / "target"))
HOST = TOOLS / "arm64host"
CLI = TOOLS / "bloodx86sim"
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

    def test_app_bundle(self):
        app = self.tmp / "Demo App.app"
        app.mkdir()
        info = app / "Info.plist"
        image = link(app, "Demo App", GUEST / "arguments.c")
        cfg = dict(CFBundleExecutable=image.name, CFBundlePackageType="APPL",
                   CFBundleIdentifier="org.example.Demo", CFBundleSupportedPlatforms=["iPhoneSimulator"])
        for fmt in (plistlib.FMT_BINARY, plistlib.FMT_XML):
            info.write_bytes(plistlib.dumps(cfg, fmt=fmt))
            a = run(CLI, "exec", "--stats", "--app", app, "--app", "", check=True)
            self.assertEqual(a.stdout, b"--appexecutable_path=" + bytes(image))
            self.assertTrue(json.loads(a.stderr)["instructions"])
        frameworks = app / "Frameworks/Math.framework"
        frameworks.mkdir(parents=True)
        lib = link(frameworks, "Math", ".globl _calculate\n_calculate:\nmov w0,#42\nret",
                   "-dylib", "-install_name", "@rpath/Math.framework/Math")
        link(app, image.name, "b _calculate", "-rpath", "@executable_path/Frameworks",
             "-fixup_chains", str(lib))
        a = run(CLI, "exec", "--dyld-trace", "--app", app)
        self.assertEqual(a.returncode, 42, a.stderr)
        self.assertIn(bytes(lib), a.stderr)

    def test_invalid_app_bundle(self):
        app = self.tmp / "Demo.app"
        app.mkdir()
        info = app / "Info.plist"
        image = link(self.tmp, "Demo", GUEST / "arguments.c")
        (app / "jump").symlink_to(image)
        (app / "Demo").write_bytes(image.read_bytes())
        cmd = (CLI, "exec", "--app", app, "one", "two")
        for cfg in ([], {}, dict(CFBundleExecutable="jump"), dict(CFBundleExecutable="../Demo"),
                    dict(CFBundleExecutable=str(image)), dict(CFBundleExecutable="Demo", CFBundlePackageType="FMWK"),
                    dict(CFBundleExecutable="Demo", CFBundleSupportedPlatforms=["iPhoneOS"])):
            info.write_bytes(plistlib.dumps(cfg))
            self.assertEqual(run(*cmd).returncode, 1)
        info.write_bytes(plistlib.dumps(dict(CFBundleExecutable="Demo")))
        data = bytearray(image.read_bytes())
        offset = 32
        for _ in range(struct.unpack_from("<I", data, 16)[0]):
            kind, size = struct.unpack_from("<II", data, offset)
            if kind == 0x32:
                struct.pack_into("<I", data, offset + 8, 2)  # physical iOS
                break
            offset += size
        else:
            self.fail("missing LC_BUILD_VERSION")
        (app / "Demo").write_bytes(data)
        self.assertIn(b"Simulator build", run(*cmd).stderr)
        info.unlink()
        info.symlink_to(image)
        self.assertIn(b"regular non-setuid", run(*cmd).stderr)

    def test_darling_preflight(self):
        image = link(self.tmp, "arguments", GUEST / "arguments.c")
        cmd = (CLI, "exec", "--darling", self.tmp)
        result = run(*cmd, "--children", "2", image)
        self.assertEqual(result.returncode, 2)
        self.assertIn(b"requires standalone", result.stderr)
        env = dict(os.environ, DPREFIX="relative")
        check = run(CLI, "check", "--darling", "--json")
        result = run(*cmd, image, env=env)
        if json.loads(check.stdout)["supported"]:
            self.assertEqual(result.returncode, 2)
            self.assertIn(b"DPREFIX", result.stderr)
            env["DPREFIX"] = str(self.tmp / "dprefix")
            self.assertIn(b"non-setuid executable", run(*cmd, image, env=env).stderr)
        else:
            self.assertEqual(result.returncode, 126)
            self.assertIn(b"process_vm", result.stderr)
        self.assertFalse((self.tmp / "dprefix").exists())

    def test_interleaved_pixel_kernel(self):
        image = link(self.tmp, "pixels", GUEST / "pixel_kernel.s")
        data = bytes((j * 137 + 23) & 255 for j in range(4096))
        expected = bytearray()
        for k in range(0, len(data), 4):
            b, g, r, a = data[k:k+4]
            expected.extend((min(255, b+7), (g+r+1)//2, abs(r-b), max(64, a)))
        live, cache = self.tmp / "pixels.live", self.tmp / "pixels.baot"
        before = run(HOST, "--stats", "--profile", live, image, check=True)
        self.assertEqual(before.stdout, expected)
        self.assertEqual(json.loads(before.stderr)["interpreted"], 0)
        run(CLI, "aot", "maintain", image, live, cache, check=True)
        after = run(HOST, "--stats", "--aot", cache, image, check=True)
        stats = json.loads(after.stderr)
        self.assertEqual(after.stdout, expected)
        self.assertEqual(stats["instructions"], json.loads(before.stderr)["instructions"])
        self.assertEqual(stats["interpreted"], 0)
        self.assertEqual(stats["jit_compiles"], 0)
        self.assertGreaterEqual(stats["aot_hits"], 2048 * 64)

    def test_long_profile_both_engines(self):
        # Memory operations keep these loops from fusing. The second loop
        # begins beyond the file size limit and runs three times as often.
        image = link(self.tmp, "late", """
            mov x10, #0x20000
        Lfirst:
            ldr x2, [sp]
            subs x10, x10, #1
            b.ne Lfirst
            mov x10, #0x60000
        Llast:
            ldr x2, [sp]
            subs x10, x10, #1
            b.ne Llast
            mov x0, #0
            mov x16, #1
            svc #0x80
        """)
        live, cache = self.tmp / "late.live", self.tmp / "late.baot"
        for flat in (True, False):
            with self.subTest(flat=flat):
                def execute(*opts):
                    if flat:
                        return run(CLI, "run-macho", image, *opts, check=True)
                    return run(HOST, "--stats", *opts, image, check=True)
                execute("--profile", live)
                data = live.read_bytes()
                self.assertEqual(len(data), 1 << 20)
                hits = Counter(k for k, in struct.iter_unpack("<Q", data[8:]))
                self.assertEqual(len(hits), 5)
                self.assertEqual(sorted(hits.values())[:3], [1, 1, 1])
                first, last = sorted(hits.values())[-2:]
                self.assertAlmostEqual(last / first, 3, places=3)
                run(CLI, "aot", "maintain", image, live, cache, check=True)
                after = execute("--aot", cache)
                if flat:
                    self.assertIn(b"jit_compiles=0", after.stdout)
                else:
                    self.assertEqual(json.loads(after.stderr)["jit_compiles"], 0)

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

    def test_unicode_mask(self):
        image = system_guest(self.tmp, GUEST / "unicode.c", ["__bx_text_mask"])
        result = run(HOST, image)
        if result.returncode == 77:
            import ctypes.util
            if not ctypes.util.find_library("pangocairo-1.0"):
                self.skipTest("optional Pango/Cairo renderer unavailable")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_idle_trim(self):
        image = system_guest(self.tmp, GUEST / "idle.c", ["usleep", "clock_gettime_nsec_np"])
        for invalid in ("0", "5x", "-1", "+1", "86400001"):
            proc = run(HOST, "--trim-idle-ms", invalid, image)
            self.assertEqual(proc.returncode, 126)
            self.assertIn(b"--trim-idle-ms", proc.stderr)
        for flags, count in (([], 0), (["--trim-idle-ms", "2"], 2),
                             (["--trim-idle-ms", "2", "--compilers", "2"], 2)):
            proc = run(HOST, "--stats", *flags, image)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            stats = json.loads(proc.stderr)
            self.assertEqual(stats["idle_trims"], count)
            self.assertLessEqual(stats["measured_trims"], count)
            if count and stats["measured_trims"] and "--compilers" not in flags:
                self.assertGreater(stats["reclaimed_bytes"], 0)

    def test_native_callbacks(self):
        image = link(self.tmp, "callback", GUEST / "native_abi.c")
        harness = ROOT / "target/test_native_abi"
        if not harness.exists():
            harness = self.tmp / "test_native_abi"
            subprocess.run(["clang", "-I", ROOT / "runtime", ROOT / "tests/c_harness/test_native_abi.c",
                            "-L", ROOT / "target", "-lblood_arm64jit", "-Wl,-z,now,-rpath," +
                            str(ROOT / "target"), "-o", harness], check=True)
        result = run(harness, image, "x")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"native ABI ok\n")
        self.assertIn(b"=== gbt guest threads", result.stderr)
        self.assertIn(b'"_main"', result.stderr)

    def test_failure_backtrace(self):
        image = link(self.tmp, "trace", """
            stp x29,x30,[sp,#-16]!
            mov x29,sp
            bl _inner
            ldp x29,x30,[sp],#16
            ret
        .globl _inner
        _inner:
            stp x29,x30,[sp,#-16]!
            mov x29,sp
            brk #123
        """)
        default = run(HOST, image)
        self.assertEqual(default.returncode, 133)
        self.assertNotIn(b"=== gbt", default.stderr)
        result = run(HOST, "--backtrace", image)
        self.assertEqual(result.returncode, 133, result.stderr)
        self.assertRegex(result.stderr, rb'#0 .*"_inner"')
        self.assertRegex(result.stderr, rb'#1 .*"_main"')

    def test_guest_relaunch(self):
        names = ("setenv unsetenv getenv execve execv posix_spawn getpid getrusage wait4 __error close dup pipe "
                 "open unlink rename fcntl strcmp snprintf atoi read write environ memset bzero").split()
        image = system_guest(self.tmp, GUEST / "exec.c", names)
        for spelling in (image, "./exec"):
            result = run(HOST, "--children", "1", spelling, cwd=self.tmp)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_spawn_open(self):
        names = ("posix_spawn posix_spawnattr_init posix_spawnattr_setflags posix_spawnattr_destroy "
                 "waitpid close open dup pipe fcntl read write pread strcmp __error memset bzero memcpy "
                 "fopen fdopen fileno fclose fputs fread rewind").split()
        names.extend("posix_spawn_file_actions_" + name for name in
                     "init destroy addclose addopen adddup2 addinherit_np".split())
        image = system_guest(self.tmp, GUEST / "spawn_open.c", names)
        for options, args in ((["--children", "1"], []), ([], ["setexec"])):
            proc = run(HOST, *options, image, *args)
            self.assertEqual(proc.returncode, 0, (proc.stdout, proc.stderr))
            self.assertEqual(proc.stdout, b"open ok\n")
            self.assertEqual(proc.stderr, b"")

    def test_spawn_actions(self):
        names = ("posix_spawn getpid waitpid close open unlink dup dup2 pipe fcntl read write pwrite "
                 "strcmp snprintf printf puts perror atoi __error signal sigprocmask memset bzero memcpy").split()
        names.extend("posix_spawnattr_" + name for name in
                     "init destroy getflags setflags getsigdefault setsigdefault getsigmask setsigmask".split())
        names.extend("posix_spawn_file_actions_" + name for name in
                     "init destroy addclose adddup2 addinherit_np".split())
        image = system_guest(self.tmp, GUEST / "spawn.c", names)
        for options, args in ((["--children", "1"], []), ([], ["setexec"])):
            result = run(HOST, *options, image, *args)
            self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
            self.assertEqual(result.stdout, b"alive\nspawn ok\n")
            self.assertEqual(result.stderr, b"")

    def test_port_notifications(self):
        names = ("mach_task_self_ mach_msg mach_port_allocate mach_port_deallocate mach_port_destroy "
                 "mach_port_request_notification mach_port_insert_right mach_port_get_refs "
                 "mach_port_set_attributes mach_port_mod_refs mach_port_type memset bzero").split()
        image = system_guest(self.tmp, GUEST / "notifications.c", names)
        for extra in ([], ["--children", "2"]):
            result = run(HOST, *extra, image)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_port_rights(self):
        names = ("mach_task_self_ mach_msg mach_port_allocate mach_port_deallocate mach_port_destroy "
                 "mach_port_request_notification mach_port_extract_right mach_port_get_refs mach_port_type task_for_pid "
                 "task_name_for_pid pid_for_task getpid fork waitpid kill pause _exit memcpy memset bzero").split()
        image = system_guest(self.tmp, GUEST / "rights.c", names)
        for args in ([image, "local"], ["--children", "1", image]):
            result = run(HOST, *args)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_process_events(self):
        names = ("fork getpid waitpid close __error proc_pid_rusage kqueue kevent64 "
                 "mach_task_self_ mach_port_construct mach_port_destruct mach_port_deallocate "
                 "task_set_special_port task_get_special_port _exit memcpy memset bzero").split()
        image = system_guest(self.tmp, GUEST / "process_events.c", names)
        result = run(HOST, "--children", "1", image)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_process_family(self):
        names = ("fork waitpid wait getpid getppid kill pipe close pause __error "
                 "write read _exit signal").split()
        image = system_guest(self.tmp, GUEST / "process.c", names)
        for opts in (["--children", "0"], ["--children", "33"], ["--children", "-1"],
                     ["--children", "1", "--compilers", "1"]):
            self.assertEqual(run(HOST, *opts, image, "disabled").returncode, 126)
        result = run(HOST, image, "disabled")
        self.assertEqual(result.returncode, 0, result.stderr)
        result = run(HOST, "--children", "1", image)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_fixed_mappings(self):
        from guest.cache import cache_fixture
        image = system_guest(self.tmp, GUEST / "fixed.c",
                             ["mmap", "mprotect", "munmap", "sys_icache_invalidate"])
        cache, _ = cache_fixture(self.tmp / "cache")
        for args in ([image], ["--compilers", "2", image], ["--dyld-cache", cache, image, "cache"]):
            p = run(HOST, *args)
            self.assertEqual(p.returncode, 0, p.stderr)

    def test_threaded_stdio(self):
        symbols = ("pthread_create pthread_join pthread_kill pthread_self sigaction pthread_mutex_lock "
                   "pthread_mutex_unlock pthread_cond_wait usleep read write").split()
        image = system_guest(self.tmp, GUEST / "stdio.c", symbols)
        with subprocess.Popen([CLI, "exec", image], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as p:
            try:
                self.assertTrue(select.select([p.stdout], [], [], 4)[0])
                self.assertEqual(p.stdout.read(5), b"ready")
                p.communicate(b"!", timeout=4)
                self.assertEqual(p.returncode, 0)
            finally:
                if p.poll() is None:
                    p.kill()

    def test_guest_frame_ring(self):
        names = ("getpid getenv open close ftruncate rename unlink __error snprintf read write mmap "
                 "clock_gettime_nsec_np").split()
        image = system_guest(self.tmp, GUEST / "frame.c", names)
        name = "/bloodx86sim-" + uuid.uuid4().hex + ".ring"
        path = Path("/dev/shm" + name)
        self.addCleanup(path.unlink, missing_ok=True)
        args = [CLI, "exec", "--frame-ring", name, image]
        for invalid in ("/", "relative", "/../wrong", "/nested/name"):
            self.assertNotEqual(run(HOST, "--frame-ring", invalid, image).returncode, 0)
        env = dict(os.environ, SIMFB_RING="/Volumes/SystemRoot/dev/shm" + name)
        self.assertEqual(run(HOST, image, env=env).returncode, 13)
        self.assertEqual(run(*args, "bad-header").returncode, 0)
        self.assertFalse(path.exists())

        def frame(n):
            return b"".join(bytes((x, y, n * 53, 255)) for y in range(96) for x in range(192))

        def info():
            return json.loads(run(CLI, "frame", "info", path, check=True).stdout)

        with subprocess.Popen([*args, "wait"], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as producer:
            try:
                self.assertTrue(select.select([producer.stdout], [], [], 5)[0])
                self.assertEqual(producer.stdout.read(1), b"!")
                self.assertEqual(info()["seq"], 1)
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)
                self.assertEqual(run(CLI, "frame", "snapshot", path, check=True).stdout, frame(1))
                # A snapshot also advertises interest. Wait until this
                # particular live reader has registered its own request.
                previous = info()["want_ns"]
                with subprocess.Popen([CLI, "frame", "stream", path, "--frames", "3", "--after", "1",
                                       "--timeout", "4000"], stdout=subprocess.PIPE) as consumer:
                    try:
                        deadline = time.monotonic() + 3
                        while info()["want_ns"] <= previous:
                            self.assertLess(time.monotonic(), deadline)
                            time.sleep(.01)
                        producer.communicate(b"!", timeout=5)
                        self.assertEqual(producer.returncode, 0)
                        frames, _ = consumer.communicate(timeout=5)
                        self.assertEqual(consumer.returncode, 0)
                        self.assertEqual(frames, frame(2) + frame(3) + frame(4))
                    finally:
                        if consumer.poll() is None:
                            consumer.kill()
            finally:
                if producer.poll() is None:
                    producer.kill()
        self.assertEqual((info()["version"], info()["submits"], info()["copied"]), (3, 4, 0))
        self.assertEqual(run(*args).returncode, 17)  # refuse to replace a live or stale object
        self.assertEqual(run(CLI, "frame", "snapshot", path, check=True).stdout, frame(4))
        if shutil.which("ffmpeg"):
            png = run(CLI, "frame", "snapshot", path, "--format", "png", check=True).stdout
            self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
            self.assertEqual(struct.unpack_from(">II", png, 16), (192, 96))

    def test_task_local_sockets(self):
        names = ("kqueue kevent64 socket socketpair bind unlink listen connect accept shutdown close dup getsockname "
                 "getpeername setsockopt getsockopt poll fcntl __error read write send recv sendto "
                 "recvfrom pthread_create pthread_join memcmp memcpy memset").split()
        image = system_guest(self.tmp, GUEST / "sockets.c", names)
        result = run(HOST, image)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_file_attributes(self):
        names = ("statfs fstatfs getfsstat stat fstat close unlink open mkstemp read __error "
                 "setattrlist getattrlist fsetattrlist fgetattrlist memset memcpy").split()
        image = system_guest(self.tmp, GUEST / "attributes.c", names)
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
        self.assertEqual(result.stderr.count(b"cannot read"), 2)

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

    def test_explicit_guest_dylibs(self):
        source = self.tmp / "owner.c"
        source.write_text('extern int puts(const char *);\n'
                          '__attribute__((constructor)) static void ready(void) { puts("owner init"); }\n'
                          'int main(void) { puts("main"); return 0; }')
        stub = system_stub(self.tmp, ["puts", "__cxa_atexit"])
        plugin = link(self.tmp, "leaf.dylib", GUEST / "leaf.c", "-dylib", "-install_name",
                      "@rpath/leaf.dylib", "-fixup_chains", str(stub))
        image = link(self.tmp, "owner", source, "-rpath", "@executable_path", "-fixup_chains", str(stub))
        extra = "@rpath/leaf.dylib:@executable_path/leaf.dylib"
        self.assertEqual(run(CLI, "exec", "--load-dylib", extra, image, check=True).stdout,
                         b"leaf init\nowner init\nmain\nleaf fini\n")
        for request in (extra + ":missing", extra + ":", str(image), "/usr/lib/missing.dylib"):
            result = run(HOST, "--load-dylib", request, image)
            self.assertEqual(result.returncode, 126, result.stderr)
            self.assertEqual(result.stdout, b"")
        # The environment option must not let a guest load a library
        # outside the same roots that apply to regular dependencies.
        with tempfile.TemporaryDirectory() as directory:
            external = Path(directory) / "other.dylib"
            shutil.copyfile(plugin, external)
            args = ["--load-dylib", external, image]
            self.assertEqual(run(HOST, *args).returncode, 126)
            self.assertIn(b"leaf init", run(HOST, "--library-path", directory, *args, check=True).stdout)

    def test_export_trie_layout(self):
        from guest.cache import cache_fixture
        main, program = cache_fixture(self.tmp)
        data = bytearray(main.read_bytes())
        # root -> "_" at 10 -> "cached_A" at 5. The terminal is
        # physically before its parent, as emitted by Apple's linker.
        trie = b"\0\1_\0\x0a\3\0\x80\x10\0\0\1cached_A\0\5"
        struct.pack_into("<I", data, 0x410c, len(trie))
        data[0x8000:0x8000+len(trie)] = trie
        main.write_bytes(data)
        args = (HOST, "--dyld-cache", main, program)
        run(*args, check=True)
        for child in (0, 10, len(trie)):
            data[0x8000+len(trie)-1] = child
            main.write_bytes(data)
            self.assertEqual(run(*args).returncode, 126)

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
