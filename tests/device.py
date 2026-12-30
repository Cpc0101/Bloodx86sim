"""Opt-in guest test on a new device. Keep its files and reports after shutdown."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import uuid
from xml.etree import ElementTree

CLI = Path(__file__).resolve().parents[1] / "target/bloodx86sim"


def command(*args, capture=False, timeout=300):
    return subprocess.run([CLI, *args], check=True, timeout=timeout,
                          stdout=subprocess.PIPE if capture else None).stdout


def device_entry(udid):
    data = json.loads(command("simctl", "list", "devices", udid, "-j", capture=True))
    matches = [row for rows in data["devices"].values() for row in rows if row["udid"] == udid]
    if len(matches) != 1 or not matches[0]["isAvailable"]:
        raise ValueError(f"Expected one available simulator with UDID {udid}, got {matches}")
    return matches[0]


def check_screen(device, out, video_seconds):
    png = out / "screenshot.png"
    command("simctl", "io", device, "screenshot", png, "--populated=30")
    data = png.read_bytes()
    if (data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR"
            or not all(struct.unpack_from(">II", data, 16)) or data[-8:-4] != b"IEND"):
        raise ValueError("incomplete device screenshot")
    info = json.loads(command("simctl", "io", device, "enumerate", capture=True))
    if info["width"] <= 0 or info["height"] <= 0:
        raise ValueError("invalid guest frame dimensions")
    tree = json.loads(command("ax", device, "snapshot", "--json", capture=True))
    if not isinstance(tree, (dict, list)) or not tree:
        raise ValueError("empty accessibility snapshot")
    (out / "snapshot.json").write_text(json.dumps(tree, ensure_ascii=False, indent=2) + "\n")
    if not video_seconds:
        return
    video = out / "recording.mp4"
    command("simctl", "io", device, "recordVideo", "--codec", "h264",
            "--secs", str(video_seconds), video, timeout=video_seconds + 120)
    with video.open("rb") as stream:
        if stream.read(8)[4:] != b"ftyp":
            raise ValueError("incomplete MP4 recording")
    if shutil.which("ffprobe"):
        probe = subprocess.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0",
                                         "-show_entries", "stream=codec_name,width,height,duration",
                                         "-of", "json", video], timeout=30)
        stream = json.loads(probe)["streams"][0]
        if (stream["codec_name"] != "h264" or min(stream["width"], stream["height"]) <= 0
                or float(stream["duration"]) <= 0):
            raise ValueError(f"invalid H.264 recording: {stream}")


def run_tests(args, device, out):
    results, junit = out / "summary.json", out / "junit.xml"
    options = ["--xctestrun", args.xctestrun.resolve(), "--out", out / "xctest",
               "--json", results, "--junit", junit]
    if args.coverage or args.minimum_coverage is not None:
        options.append("--coverage")
    if args.minimum_coverage is not None:
        options.extend(["--minimum-coverage", str(args.minimum_coverage)])
    command("xctest", device, *options, timeout=1800)
    if not isinstance(json.loads(results.read_text()), dict):
        raise ValueError("expected an XCTest summary")
    if ElementTree.parse(junit).getroot().tag not in ("testsuites", "testsuite"):
        raise ValueError("expected a JUnit report")
    if "--coverage" in options:
        command("coverage", "summary", results, "--minimum", str(args.minimum_coverage or 0))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", default="iPhone 16 Pro")
    parser.add_argument("--runtime", help="installed runtime version or CoreSimulator identifier")
    parser.add_argument("--app", type=Path)
    parser.add_argument("--bundle")
    parser.add_argument("--xctestrun", type=Path)
    parser.add_argument("--coverage", action="store_true")
    parser.add_argument("--minimum-coverage", type=float, metavar="PERCENT")
    parser.add_argument("--video-seconds", type=int, default=0)
    args = parser.parse_args()
    if bool(args.app) != bool(args.bundle):
        parser.error("provide both --app and --bundle")
    if (args.coverage or args.minimum_coverage is not None) and not args.xctestrun:
        parser.error("coverage requires --xctestrun")
    if args.minimum_coverage is not None and not 0 <= args.minimum_coverage <= 100:
        parser.error("provide --minimum-coverage between 0 and 100")
    if not 0 <= args.video_seconds <= 300:
        parser.error("provide --video-seconds between 0 and 300")
    for path in (args.app, args.xctestrun):
        if path and not path.exists():
            parser.error(f"missing input: {path}")

    # Report independent prerequisites together, before creating a profile.
    failed = []
    for probe in (("check", "--darling"), ("upstream", "check", "--no-aot")):
        if subprocess.run([CLI, *probe], timeout=120).returncode:
            failed.append(" ".join(probe))
    if failed:
        raise SystemExit("device preflight failed, no device created: " + ", ".join(failed))
    name = "bx-test-" + uuid.uuid4().hex
    out = CLI.parent / name
    out.mkdir(mode=0o700)
    print("Test device", name, "reports", out, flush=True)
    runtime = [args.runtime] if args.runtime else []
    command("simctl", "create", name, args.model, *runtime)
    # Resolve the unique name once. Never select users' existing devices via
    # the global default or the 'booted' alias, including during cleanup.
    device = command("simctl", "getenv", name, "SIMULATOR_UDID", capture=True).decode().strip()
    uuid.UUID(device)
    initial = device_entry(device)
    if initial["name"] != name or initial["state"] != "Shutdown":
        raise ValueError(f"unexpected new device: {initial}")
    try:
        command("simctl", "boot", device)
        command("simctl", "bootstatus", device, "--timeout", "240")
        if device_entry(device)["state"] != "Booted":
            raise ValueError("guest did not reach Booted")
        if args.app:
            command("simctl", "install", device, args.app.resolve())
            command("simctl", "appinfo", device, args.bundle)
            listing = json.loads(command("simctl", "listapps", device, "-j", capture=True))
            if args.bundle not in json.dumps(listing):
                raise ValueError("new app missing from the guest LaunchServices database")
            command("simctl", "launch", device, args.bundle)
            command("simctl", "wait", device, "app", "60")
        check_screen(device, out, args.video_seconds)
        if args.app:
            command("simctl", "terminate", device, args.bundle)
        if args.xctestrun:
            run_tests(args, device, out)
    finally:
        command("simctl", "shutdown", device)


if __name__ == "__main__":
    main()
