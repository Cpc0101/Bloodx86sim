"""Control one trusted SDK-free ARM64 app over its private guest pipes."""
from contextlib import suppress
import json
import math
import os
from pathlib import Path
import select
import signal
import subprocess
import tempfile
import time
import uuid

HERE = Path(__file__).resolve().parent
LIMIT = 4 * 1024 * 1024


class AppError(RuntimeError):
    """An application, display or control protocol failure."""


def launch_command(env, darling):
    cmd = [str(HERE / "arm64host")]
    if darling:
        cmd += ["--darling", str(Path(darling).resolve(strict=True))]
        for key in ("HOME", "USER", "LOGNAME", "DPREFIX", "XDG_RUNTIME_DIR"):
            if key in os.environ:
                env[key] = os.environ[key]
    return cmd


class AppSession:
    def __init__(self, bundle, *, library_path=None, display=None, darling=None, timeout=15, size=None,
                 trim_idle_ms=None, data_dir=None):
        self.ring = Path("/dev/shm") / ("bx-app-" + uuid.uuid4().hex + ".ring")
        self.buffer = bytearray()
        self.seq = 0
        self.timeout = timeout
        self.closed = False
        self.identity = None
        self.last_png = (None, None)
        # Provide a small explicit environment instead of exposing the caller's
        # shell (including credentials) to a guest via getenv and _NSGetEnviron.
        env = {k: os.environ[k] for k in ("PATH", "LANG", "LD_LIBRARY_PATH", "TZ") if k in os.environ}
        paths = [str(Path(library_path or HERE / "guest").resolve(strict=True))]
        cmd = launch_command(env, darling) + ["--frame-ring", "/" + self.ring.name]
        if data_dir is not None:
            cmd += ["--data-dir", str(data_dir)]
        if trim_idle_ms is not None:
            if type(trim_idle_ms) is not int or not 1 <= trim_idle_ms <= 86400000:
                raise ValueError("expected --trim-idle-ms in 1..86400000")
            cmd += ["--trim-idle-ms", str(trim_idle_ms)]
        if display:
            path = Path(display).resolve(strict=True)
            if not (path / "SimFramebuffer").is_file():
                raise ValueError("--simfb needs a SimFramebuffer.framework directory")
            paths.append(str(path))
            cmd += ["--load-dylib", "/usr/lib/system/libsystem_blocks.dylib:"
                    "/System/Library/PrivateFrameworks/SimFramebuffer.framework/SimFramebuffer"]
            env["BX_UI_DISPLAY"] = "simfb"
        if size:
            width, height = size
            if not (1 <= width <= 4096 and 1 <= height <= 4096 and width * height <= 8388608):
                raise ValueError("invalid display dimensions")
            env.update(SIMULATOR_MAINSCREEN_WIDTH=str(width), SIMULATOR_MAINSCREEN_HEIGHT=str(height))
        if any(":" in item for item in paths):
            raise ValueError("library directory contains a colon")
        cmd += ["--library-path", ":".join(paths), "--app", str(bundle)]
        if self.ring.exists():
            raise AppError("frame ring name already in use")
        # Fontconfig needs a writable cache for optional Unicode shaping.
        # The runner inherits neither the user's home nor their cache.
        self.cache = tempfile.TemporaryDirectory(prefix="bx-fonts-")
        env["XDG_CACHE_HOME"] = self.cache.name
        try:
            self.process = subprocess.Popen(cmd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                            bufsize=0, start_new_session=True)
        except BaseException:
            self.cache.cleanup()
            raise
        try:
            ready = self.receive()
            if ready.get("event") != "ready" or self.seq != 1:
                raise AppError("expected a UIKit ready event")
            self.width, self.height = ready.get("width"), ready.get("height")
            if not all(type(x) is int and 1 <= x <= 4096 for x in (self.width, self.height)):
                raise AppError("invalid screen geometry")
            st = self.ring.lstat()
            self.identity = (st.st_dev, st.st_ino)
        except BaseException:
            self.close()
            raise

    def __enter__(self):
        return self

    def __exit__(self, kind, exc, tb):
        code = self.close()
        if kind is None and code:
            raise AppError(f"guest exited with status {code}")

    def close(self):
        p = self.process
        if self.closed:
            return p.returncode
        self.closed = True
        if p.poll() is None:
            with suppress(OSError):
                p.stdin.write(b"quit\n")
            p.stdin.close()
            try:
                p.wait(2)
            except subprocess.TimeoutExpired:
                for sig in (signal.SIGTERM, signal.SIGKILL):
                    with suppress(ProcessLookupError):
                        os.killpg(p.pid, sig)
                    try:
                        p.wait(2)
                        break
                    except subprocess.TimeoutExpired:
                        pass
        p.stdin.close()
        p.stdout.close()
        self.cache.cleanup()
        with suppress(FileNotFoundError):
            st = self.ring.lstat()
            if self.identity is None or self.identity == (st.st_dev, st.st_ino):
                self.ring.unlink()
        return p.returncode

    def _read(self, deadline):
        while True:
            end = self.buffer.find(b"\n")
            if end > LIMIT or end < 0 and len(self.buffer) > LIMIT:
                raise AppError("guest event exceeds 4 MiB")
            if end >= 0:
                line = self.buffer[:end]
                del self.buffer[:end+1]
                try:
                    event = json.loads(line)
                except (ValueError, RecursionError) as exc:
                    raise AppError("invalid guest event") from exc
                if not isinstance(event, dict) or not isinstance(event.get("event"), str):
                    raise AppError("malformed guest control message")
                if event["event"] == "error":
                    raise AppError(str(event.get("message", "guest error")))
                seq = event.get("seq")
                if type(seq) is not int or seq < self.seq:
                    raise AppError("invalid guest frame sequence")
                self.seq = seq
                return event
            pending = max(0, deadline - time.monotonic())
            if not select.select([self.process.stdout], [], [], pending)[0]:
                return None
            data = os.read(self.process.stdout.fileno(), 65536)
            if not data:
                code = self.process.poll()
                raise AppError(f"guest closed the control pipe (exit status {code})")
            self.buffer.extend(data)

    def receive(self):
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            event = self._read(deadline)
            if event is None:
                break
            if event["event"] != "frame":
                return event
        raise AppError("timed out waiting for the app")

    def frames(self, seconds=0):
        """Drain spontaneous updates without consuming an action acknowledgement."""
        deadline = time.monotonic() + seconds
        for _ in range(4096):
            event = self._read(deadline)
            if event is None:
                return
            if event["event"] != "frame":
                raise AppError("unexpected guest response")
            if time.monotonic() >= deadline and seconds:
                return
        raise AppError("too many unsolicited frames")

    def _send(self, command, expected):
        if any(c in command for c in "\r\n\0"):
            raise ValueError("control command must fit on one line")
        data = (command + "\n").encode("utf-8")
        limit = 4102 if command.startswith("text ") else 255
        if len(data) > limit or self.process.stdin.write(data) != len(data):
            raise AppError("could not send control message")
        reply = self.receive()
        if reply["event"] != expected:
            raise AppError(f"{command.split()[0]}: {reply['event']}")
        return reply

    def tree(self):
        reply = self._send("tree", "tree")
        if not isinstance(reply.get("elements"), list):
            raise AppError("malformed accessibility tree")
        return reply

    def _point(self, x, y):
        if type(x) is not int or type(y) is not int or not (0 <= x < self.width and 0 <= y < self.height):
            raise ValueError("point is outside the screen")

    def tap(self, x, y):
        self._point(x, y)
        return self._send(f"tap {x} {y}", "ack")

    def swipe(self, x, y, x2, y2):
        self._point(x, y)
        self._point(x2, y2)
        if (x, y) == (x2, y2):
            raise ValueError("swipe endpoints must differ")
        return self._send(f"swipe {x} {y} {x2} {y2}", "ack")

    def _locate(self, identifier, roles):
        if not isinstance(identifier, str) or not identifier:
            raise ValueError("a nonempty control identifier is required")
        items = [v for v in self.tree()["elements"] if isinstance(v, dict)
                 and v.get("id") == identifier and v.get("role") in roles]
        if len(items) != 1 or items[0].get("enabled") is not True:
            raise AppError(f"expected one enabled control named {identifier!r}")
        frame = items[0].get("visibleFrame", items[0].get("frame"))
        if not isinstance(frame, list) or len(frame) != 4 or not all(
                type(n) in (float, int) and abs(n) < 1e6 and math.isfinite(n) for n in frame):
            raise AppError("invalid control frame")
        x, y, w, h = frame
        if w <= 0 or h <= 0:
            raise AppError("control has no visible size")
        center = int(x + w / 2), int(y + h / 2)
        self._point(*center)
        return center

    def press(self, identifier):
        x, y = self._locate(identifier, ("button", "control", "textField", "secureTextField", "switch", "slider"))
        # Check the identifier again in the guest after hit testing. The
        # center can be obscured or the layout can change between commands.
        return self._send(f"press {x} {y} {identifier}", "ack")

    def adjust(self, identifier, position):
        if type(position) not in (float, int) or not 0 <= position <= 1:
            raise ValueError("slider position must be between 0 and 1")
        x, y = self._locate(identifier, ("slider",))
        return self._send(f"adjust {x} {y} {round(position * 1_000_000)} {identifier}", "ack")

    def type_text(self, text):
        if (not isinstance(text, str) or not text or len(text.encode("utf-8")) > 4096 or
                any(ord(ch) < 32 or ord(ch) == 127 for ch in text)):
            raise ValueError("type requires one line of 1..4096 UTF-8 bytes without control characters")
        return self._send("text " + text, "ack")

    def key(self, name):
        if name not in ("delete", "return"):
            raise ValueError("expected delete or return")
        return self._send(name, "ack")

    def lifecycle(self, state):
        if state not in ("background", "foreground"):
            raise ValueError("expected foreground or background")
        return self._send(state, "ack")

    def snapshot(self, fmt="png"):
        self.frames()
        if fmt == "png" and self.last_png[0] == self.seq:
            return self.last_png[1]
        if fmt not in ("png", "bgra"):
            raise ValueError("expected png or bgra")
        result = subprocess.run([HERE / "simfb", "snapshot", self.ring, "--format", fmt],
                                capture_output=True, timeout=self.timeout)
        if result.returncode or not result.stdout:
            raise AppError("snapshot failed: " + result.stderr.decode(errors="replace").strip())
        if fmt == "png":
            self.last_png = (self.seq, result.stdout)
        return result.stdout
