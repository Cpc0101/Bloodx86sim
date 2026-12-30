"""Check RSP over a Unix socket against native ARM64 guest test programs."""
from contextlib import contextmanager
import os
import select
import shutil
import socket
import subprocess
import tempfile
import unittest
from pathlib import Path

from standalone import HOST, link, system_stub, run


def u64(value):
    return value.to_bytes(8, "little").hex()


class Client:
    def __init__(self, sock):
        self.sock = sock
        self.noack = False

    def send(self, command):
        data = command.encode()
        self.sock.sendall(b"$" + data + b"#%02x" % (sum(data) & 255))
        if not self.noack:
            assert self.sock.recv(1) == b"+"

    def recv(self):
        assert self.sock.recv(1) == b"$"
        data = bytearray()
        while (c := self.sock.recv(1)) != b"#":
            if not c:
                raise EOFError("host closed during packet")
            data += c
        assert self.sock.recv(2, socket.MSG_WAITALL) == b"%02x" % (sum(data) & 255)
        return data.decode()

    def __call__(self, command):
        self.send(command)
        data = self.recv()
        if command == "QStartNoAckMode" and data == "OK":
            self.noack = True
        return data

    def word(self, index):
        return int.from_bytes(bytes.fromhex(self(f"p{index:x}")), "little")

    def monitor(self, command):
        self.send("qRcmd," + command.encode().hex())
        data = bytearray()
        while (packet := self.recv()) != "OK":
            assert packet.startswith("O"), packet
            data.extend(bytes.fromhex(packet[1:]))
            if not self.noack:
                self.sock.sendall(b"+")
        return data.decode()


@unittest.skipUnless(shutil.which("ld64.lld"), "requires the LLVM Mach-O linker")
class Debugger(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.tmp = Path(d.name)
        self.path = self.tmp / "debug.sock"

    @contextmanager
    def host(self, image):
        env = dict(os.environ, BLOODX86SIM_GDB=str(self.path), BLOODX86SIM_COMPILERS="2")
        with subprocess.Popen([HOST, image], env=env, stderr=subprocess.PIPE) as proc:
            try:
                self.assertTrue(select.select([proc.stderr], [], [], 6)[0])
                self.assertIn(b"waiting for GDB", proc.stderr.readline())
                self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)
                yield proc
            finally:
                if proc.poll() is None:
                    proc.terminate()
                proc.wait(timeout=4)

    @contextmanager
    def debug(self, image, result=0):
        with self.host(image) as proc, socket.socket(socket.AF_UNIX) as sock:
            sock.settimeout(6)
            sock.connect(str(self.path))
            rsp = Client(sock)
            sock.sendall(b"$bad#ff")
            self.assertEqual(sock.recv(1), b"-")
            self.assertEqual(rsp("QStartNoAckMode"), "OK")
            self.assertEqual(rsp("?"), "T05thread:1;")
            yield rsp
            self.assertEqual(proc.wait(timeout=5), result, proc.stderr.read())
            self.assertFalse(self.path.exists())

    def test_registers_memory_and_step(self):
        image = link(self.tmp, "regs", "mov x0, #1\nadd x0, x0, #9\nret")
        with self.debug(image, 27) as rsp:
            self.assertEqual(rsp("qC"), "QC1")
            self.assertIn("Guest registers", rsp.monitor("help"))
            self.assertIn("regs", rsp.monitor("images"))
            for invalid in ("1", "gg", b"gbt\0extra".hex(), b"other".hex(), "2a"*20):
                self.assertEqual(rsp("qRcmd," + invalid), "E01")
            self.assertEqual(rsp("qfThreadInfo"), "m1")
            self.assertEqual(rsp("Hg123"), "E01")
            self.assertEqual(rsp("T1"), "OK")
            self.assertEqual(rsp("T2"), "E01")
            self.assertEqual(rsp("p44"), "E01")
            registers = rsp("g")
            self.assertEqual(len(registers), 2 * 788)
            self.assertEqual(rsp("G" + registers), "OK")
            self.assertEqual(rsp("G" + "f" * (len(registers)-1) + "g"), "E01")
            self.assertEqual(rsp("g"), registers)
            pc, sp = rsp.word(32), rsp.word(31)
            self.assertEqual(rsp(f"m{pc:x},4"), "200080d2")
            self.assertEqual(rsp(f"M{pc:x},4:00000000"), "E14")
            self.assertEqual(rsp(f"m{pc:x},4"), "200080d2")
            self.assertEqual(rsp(f"M{sp-16:x},4:1234abcd"), "OK")
            self.assertEqual(rsp(f"M{sp-16:x},4:ffaabbzz"), "E01")
            self.assertEqual(rsp(f"m{sp-16:x},4"), "1234abcd")
            self.assertEqual(rsp("m0,4"), "E14")
            self.assertEqual(rsp("m10000000000000000,4"), "E01")
            self.assertEqual(rsp("Z0,0,4"), "E14")
            self.assertEqual(rsp("P22=" + u64(5) + u64(8)), "OK")
            self.assertEqual(rsp("p22"), u64(5) + u64(8))
            self.assertEqual(rsp("P43=ffffffff"), "OK")
            self.assertEqual(rsp.word(67), 0x07C80000)
            self.assertEqual(rsp("vCont;s:1;c"), "T05thread:1;")
            self.assertEqual(rsp.word(0), 1)
            self.assertEqual(rsp("P0=" + u64(18)), "OK")
            self.assertEqual(rsp(f"Z1,{pc+8:x},4"), "OK")
            self.assertEqual(rsp("c"), "T05thread:1;")
            self.assertEqual(rsp.word(0), 27)
            self.assertEqual(rsp(f"z1,{pc+8:x},4"), "OK")
            self.assertEqual(rsp("c"), "W1b")

    def test_live_thread_selection(self):
        # The main thread waits for the worker, whose return value is set
        # by the debugger. The thread ID must disappear after pthread_join.
        stub = system_stub(self.tmp, ["pthread_create", "pthread_join"])
        image = link(self.tmp, "worker", """
            stp x29, x30, [sp, #-32]!
            mov x29, sp
            add x0, sp, #16
            mov x1, #0
            adr x2, Lworker
            mov x3, #71
            bl _pthread_create
            ldr x0, [sp, #16]
            add x1, sp, #24
            bl _pthread_join
            brk #6
            ldr x0, [sp, #24]
            ldp x29, x30, [sp], #32
            ret
        Lworker:
            brk #3
            add x0, x0, #2
            ret
        """, "-fixup_chains", str(stub))
        with self.debug(image, 44) as rsp:
            self.assertEqual(rsp("vCont;c"), "T05thread:2;")
            self.assertEqual(rsp("qfThreadInfo"), "m1,2")
            self.assertEqual(rsp("qC"), "QC2")
            self.assertEqual(rsp("T2"), "OK")
            self.assertEqual(rsp("Hg2"), "OK")
            trace = rsp.monitor("gbt")
            self.assertIn("  thread 0 port", trace)
            self.assertIn("* thread 1 port", trace)
            self.assertIn("worker", trace)
            self.assertEqual(rsp.word(0), 71)
            self.assertEqual(rsp("P0=" + u64(42)), "OK")
            self.assertEqual(rsp("Hg1"), "OK")
            self.assertIn("* thread 0 port", rsp.monitor("gbt"))
            self.assertNotEqual(rsp.word(0), 42)
            self.assertEqual(rsp("qThreadExtraInfo,2"), b"worker".hex())
            self.assertEqual(rsp("vCont;s:2;c"), "T05thread:2;")
            self.assertEqual(rsp.word(0), 44)
            self.assertEqual(rsp("c"), "T05thread:1;")
            self.assertEqual(rsp("qfThreadInfo"), "m1")
            self.assertEqual(rsp("T2"), "E01")
            self.assertEqual(rsp("D"), "OK")

    def test_interrupt_and_kill(self):
        image = link(self.tmp, "busy", "Lloop: b Lloop")
        with self.debug(image, 125) as rsp:
            rsp.send("c")
            rsp.sock.sendall(b"\x03")
            self.assertEqual(rsp.recv(), "T02thread:1;")
            self.assertEqual(rsp("k"), "OK")

    def test_monitor_retransmit(self):
        image = link(self.tmp, "ack", "mov x0, #0\nret")
        with self.host(image) as proc, socket.socket(socket.AF_UNIX) as sock:
            sock.settimeout(6)
            sock.connect(str(self.path))
            rsp = Client(sock)
            rsp.send("qRcmd," + b"images".hex())
            first = rsp.recv()
            self.assertIn(b"ack", bytes.fromhex(first[1:]))
            sock.sendall(b"-")
            self.assertEqual(rsp.recv(), first)
            sock.sendall(b"+")
            self.assertEqual(rsp.recv(), "OK")
            self.assertEqual(rsp("D"), "OK")
            self.assertEqual(proc.wait(timeout=5), 0)

    def test_fault_recovery(self):
        image = link(self.tmp, "fault", "ldr x0, [x10]\nmov x0,#0\nret")
        with self.debug(image) as rsp:
            pc = rsp.word(32)
            self.assertEqual(rsp("c"), "T0bthread:1;")
            self.assertEqual(rsp.word(32), pc)
            self.assertEqual(rsp("P20=" + u64(pc+4)), "OK")
            self.assertEqual(rsp("c"), "W00")

    @unittest.skipUnless(shutil.which("gdb-multiarch"), "requires gdb-multiarch")
    def test_real_gdb_write_and_neon(self):
        image = link(self.tmp, "edit", "movi v0.16b,#0x5a\nadd x0,x0,#1\nret")
        with self.host(image) as proc:
            gdb = Path(shutil.which("gdb-multiarch"))
            result = run(gdb, "--data-directory=" + str(gdb.parent.parent / "share/gdb"),
                         "-nx", "-q", "-batch", "-ex", "set debuginfod enabled off",
                         "-ex", "target remote " + str(self.path), "-ex", "stepi",
                         "-ex", "monitor images", "-ex", "monitor gbt",
                         "-ex", "p/x $v0.u64[1]", "-ex", "set $x0 = 40",
                         "-ex", "stepi", "-ex", "p/x $x0", "-ex", "continue")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(b"=== guest images", result.stdout + result.stderr)
            self.assertIn(b'"_main"', result.stdout + result.stderr)
            self.assertIn(b"0x5a5a5a5a5a5a5a5a", result.stdout, result.stderr)
            self.assertIn(b"0x29", result.stdout)
            self.assertEqual(proc.wait(timeout=4), 41)


if __name__ == "__main__":
    unittest.main()
