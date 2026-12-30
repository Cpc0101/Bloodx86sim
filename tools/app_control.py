"""Local app automation, loopback viewer and stdio MCP endpoint."""
import argparse
import base64
import http.server
import json
from pathlib import Path
import secrets
import signal
import subprocess
import sys
import threading

from app_session import AppError, AppSession, HERE, LIMIT


def interact(app, action, data):
    if action == "tap" and set(data) == {"x", "y"}:
        return app.tap(data["x"], data["y"])
    if action == "swipe" and set(data) == {"x", "y", "x2", "y2"}:
        return app.swipe(data["x"], data["y"], data["x2"], data["y2"])
    if action == "adjust" and set(data) == {"id", "position"}:
        return app.adjust(data["id"], data["position"])
    if action == "press" and set(data) == {"id"}:
        return app.press(data["id"])
    if action == "type" and set(data) == {"text"}:
        return app.type_text(data["text"])
    if action == "key" and set(data) == {"name"}:
        return app.key(data["name"])
    if action in ("foreground", "background") and not data:
        return app.lifecycle(action)
    raise ValueError("expected tap(x,y), swipe(x,y,x2,y2), adjust(id,position), press(id), type(text), key(name), foreground or background")


class ViewRequest(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def setup(self):
        super().setup()
        self.connection.settimeout(5)

    def send(self, code, body, mime="text/plain; charset=utf-8", *, nonce=None):
        if not isinstance(body, bytes):
            body = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        policy = "default-src 'none'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'"
        if nonce:
            policy += ("; connect-src 'self'; img-src 'self' blob:; "
                       f"style-src 'nonce-{nonce}'; script-src 'nonce-{nonce}'")
        self.send_header("Content-Security-Policy", policy)
        self.end_headers()
        self.wfile.write(body)

    def reply(self, value):
        self.send(200, json.dumps(value), "application/json")

    def allowed(self):
        peer = self.server.peer
        if self.headers.get_all("Host") != [peer]:
            return False
        origin = self.headers.get_all("Origin")
        if origin and origin != ["http://" + peer]:
            return False
        if self.headers.get("Sec-Fetch-Site") not in (None, "none", "same-origin"):
            return False
        if self.command == "GET" and self.path == "/":
            return True
        return self.headers.get_all("X-Blood-Session") == [self.server.key]

    def do_GET(self):
        if not self.allowed():
            return self.send(403, "Local viewer only")
        if self.path == "/":
            nonce = secrets.token_hex(24)
            page = self.server.page.replace(b"PAGE_NONCE", nonce.encode())
            return self.send(200, page, "text/html; charset=utf-8", nonce=nonce)
        try:
            app = self.server.app
            with self.server.lock:
                if self.path == "/state":
                    app.frames()
                    data = dict(seq=app.seq, width=app.width, height=app.height, name=self.server.title)
                elif self.path == "/tree":
                    data = app.tree()
                elif self.path == "/screen.png":
                    data = app.snapshot()
                else:
                    return self.send(404, "Not found")
        except (AppError, OSError, subprocess.SubprocessError) as exc:
            return self.send(502, str(exc))
        if isinstance(data, bytes):
            return self.send(200, data, "image/png")
        self.reply(data)

    def do_POST(self):
        if not self.allowed():
            return self.send(403, "Local viewer only")
        if self.path != "/event":
            return self.send(404, "Not found")
        if (self.headers.get_content_type() != "application/json" or
                self.headers.get("Transfer-Encoding") or len(self.headers.get_all("Content-Length", [])) != 1):
            return self.send(400, "Expected a JSON request")
        try:
            n = int(self.headers["Content-Length"])
            if not 0 < n <= 32768:
                return self.send(413, "Invalid body length")
            data = json.loads(self.rfile.read(n))
            if not isinstance(data, dict):
                raise ValueError("expected JSON object")
            action = data.pop("action", None)
            with self.server.lock:
                reply = interact(self.server.app, action, data)
        except (AppError, ValueError, RecursionError) as exc:
            return self.send(400, str(exc))
        except (OSError, subprocess.SubprocessError) as exc:
            return self.send(502, str(exc))
        self.reply(reply)


def serve(app, port, title):
    class Server(http.server.ThreadingHTTPServer):
        daemon_threads = False
        request_queue_size = 8

    with Server(("127.0.0.1", port), ViewRequest) as server:
        server.title, server.app = title, app
        server.lock = threading.Lock()
        server.peer = f"127.0.0.1:{server.server_port}"
        server.key = secrets.token_hex(24)
        server.page = (HERE / "app_viewer.html").read_bytes().replace(b"SESSION_KEY", server.key.encode())
        print(f"http://{server.peer}/", flush=True)
        server.serve_forever(poll_interval=0.2)


def tool(name, description, properties=None):
    return {"name": name, "description": description,
            "inputSchema": {"type": "object", "properties": properties or {},
                            "required": list(properties or {}), "additionalProperties": False}}


TOOLS = [
    tool("tree", "Get visible labels, identifiers, enabled states and screen frames."),
    tool("snapshot", "Capture the current app screen as a PNG."),
    tool("tap", "Tap the app screen at a pixel location.", {"x": {"type": "integer", "minimum": 0},
                                                             "y": {"type": "integer", "minimum": 0}}),
    tool("press", "Press an enabled control by accessibility identifier.",
         {"id": {"type": "string", "minLength": 1}}),
    tool("swipe", "Drag from (x,y) to (x2,y2) on a scroll view, switch or slider.",
         {key: {"type": "integer", "minimum": 0} for key in ("x", "y", "x2", "y2")}),
    tool("adjust", "Adjust a slider to a normalized position between 0 and 1.",
         {"id": {"type": "string", "minLength": 1}, "position": {"type": "number", "minimum": 0, "maximum": 1}}),
    tool("type", "Insert a single line into the focused text field (up to 4096 UTF-8 bytes).",
         {"text": {"type": "string", "minLength": 1, "maxLength": 4096}}),
    tool("key", "Delete the previous character or submit the focused text field.",
         {"name": {"type": "string", "enum": ["delete", "return"]}}),
    tool("background", "Send this app to the background."),
    tool("foreground", "Return this app to the foreground."),
]
PROTOCOLS = ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")


def handle_rpc(app, message):
    def error(code, text):
        return {"jsonrpc": "2.0", "id": request_id, "error": {"code": code, "message": text}}

    request_id = None
    if not isinstance(message, dict) or message.get("jsonrpc") != "2.0" or not isinstance(message.get("method"), str):
        return error(-32600, "Invalid request")
    if "id" not in message:
        return None
    if type(message["id"]) not in (str, int):
        return error(-32600, "Invalid request id")
    request_id = message["id"]
    method, params = message["method"], message.get("params", {})
    if not isinstance(params, dict):
        return error(-32602, "Expected object parameters")
    if method == "initialize":
        version = params.get("protocolVersion")
        result = {"protocolVersion": version if version in PROTOCOLS else PROTOCOLS[0],
                  "capabilities": {"tools": {"listChanged": False}},
                  "serverInfo": {"name": "bloodx86sim-app", "version": "1.0.0"}}
    elif method == "ping":
        result = {}
    elif method == "tools/list":
        result = {"tools": TOOLS}
    elif method == "tools/call":
        name, args = params.get("name"), params.get("arguments", {})
        if not isinstance(args, dict) or not any(t["name"] == name for t in TOOLS):
            return error(-32602, "Unknown tool or invalid arguments")
        try:
            if name == "snapshot" and not args:
                item = {"type": "image", "mimeType": "image/png",
                        "data": base64.b64encode(app.snapshot()).decode("ascii")}
            else:
                data = app.tree() if name == "tree" and not args else interact(app, name, args)
                item = {"type": "text", "text": json.dumps(data, ensure_ascii=False)}
            result = {"content": [item], "isError": False}
        except (ValueError, AppError, OSError, subprocess.SubprocessError) as exc:
            result = {"content": [{"type": "text", "text": str(exc)}], "isError": True}
    else:
        return error(-32601, "Method not found")
    return {"jsonrpc": "2.0", "id": request_id, "result": result}


def mcp(app):
    # JSON-RPC over stdio only. The session owns one bundle chosen at
    # startup. No tool accepts an executable path or arbitrary shell input.
    while line := sys.stdin.buffer.readline(LIMIT + 1):
        if len(line) > LIMIT:
            raise ValueError("MCP request exceeds 4 MiB")
        try:
            message = json.loads(line)
        except (ValueError, RecursionError):
            response = {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "Parse error"}}
        else:
            response = handle_rpc(app, message)
        if response:
            print(json.dumps(response, separators=(",", ":")), flush=True)


class Event(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        steps = getattr(namespace, self.dest, None) or []
        steps.append((option_string[2:], values))
        setattr(namespace, self.dest, steps)


def parse_args():
    parser = argparse.ArgumentParser(prog="bloodx86sim app",
        description="Run a trusted SDK-free UIKit bundle. Commands target a new private instance.")
    commands = parser.add_subparsers(dest="action", required=True)
    for name in ("capture", "tree", "serve", "mcp"):
        p = commands.add_parser(name)
        p.add_argument("bundle", type=Path, metavar="BUNDLE.app")
        p.add_argument("--library-path", type=Path, help="guest compatibility library directory")
        p.add_argument("--simfb", type=Path, metavar="FRAMEWORK", help="use x86Sim SimFramebuffer.framework")
        p.add_argument("--darling", type=Path, metavar="PREFIX")
        p.add_argument("--data-dir", type=Path, metavar="DIR",
                       help="persist this bundle's Documents and Library between launches")
        p.add_argument("--trim-idle-ms", type=int, metavar="N", help="reclaim private code in idle waits")
        p.add_argument("--size", nargs=2, type=int, metavar=("WIDTH", "HEIGHT"))
        if name == "serve":
            p.add_argument("--port", type=int, default=0, help="loopback port (default automatic)")
        if name in ("capture", "tree"):
            p.add_argument("--press", dest="steps", action=Event, metavar="ID")
            p.add_argument("--tap", dest="steps", action=Event, nargs=2, type=int, metavar=("X", "Y"))
            p.add_argument("--swipe", dest="steps", action=Event, nargs=4, type=int, metavar=("X", "Y", "X2", "Y2"))
            p.add_argument("--adjust", dest="steps", action=Event, nargs=2, metavar=("ID", "POSITION"))
            p.add_argument("--type", dest="steps", action=Event, metavar="TEXT")
            p.add_argument("--key", dest="steps", action=Event, choices=("delete", "return"))
            p.add_argument("--wait", dest="steps", action=Event, type=int, metavar="MS")
        if name == "capture":
            p.add_argument("--output", "-o", type=Path, required=True)
            p.add_argument("--format", choices=("png", "bgra"), default="png")
    import app_build
    app_build.arguments(commands.add_parser("build", help="compile local .m, .c or assembly sources"))
    import test_bundle
    test_bundle.arguments(commands.add_parser("test", help="run an SDK-free ARM64 .xctest"))
    return parser.parse_args()


def main():
    args = parse_args()
    if args.action == "build":
        import app_build
        return app_build.run(args)
    if args.action == "test":
        import test_bundle
        sys.exit(test_bundle.run(args))
    if args.action == "serve" and not 0 <= args.port <= 65535:
        raise ValueError("expected a port in 0..65535")
    with AppSession(args.bundle, library_path=args.library_path, display=args.simfb,
                    darling=args.darling, size=args.size, trim_idle_ms=args.trim_idle_ms, data_dir=args.data_dir) as app:
        for step, value in getattr(args, "steps", None) or ():
            if step == "press":
                app.press(value)
            elif step == "tap":
                app.tap(*value)
            elif step == "swipe":
                app.swipe(*value)
            elif step == "adjust":
                app.adjust(value[0], float(value[1]))
            elif step == "type":
                app.type_text(value)
            elif step == "key":
                app.key(value)
            elif 0 <= value <= 60000:
                app.frames(value / 1000)
            else:
                raise ValueError("expected a wait in 0..60000 ms")
        if args.action == "tree":
            print(json.dumps(app.tree(), ensure_ascii=False, indent=2))
        elif args.action == "capture":
            data = app.snapshot(args.format)
            with args.output.open("xb") as out:
                out.write(data)
            print(json.dumps({"path": str(args.output), "size": len(data), "seq": app.seq}))
        else:
            if args.action == "serve":
                serve(app, args.port, args.bundle.stem)
            else:
                mcp(app)


if __name__ == "__main__":
    try:
        signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except (AppError, OSError, ValueError, subprocess.SubprocessError) as exc:
        print(f"bloodx86sim app: {exc}", file=sys.stderr)
        sys.exit(2)
