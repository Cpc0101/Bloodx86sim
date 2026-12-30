"""Run an SDK-free ARM64 MH_BUNDLE in the standalone runner or a hosted app."""
from contextlib import nullcontext
import json
import os
from pathlib import Path
import plistlib
import re
import select
import struct
import subprocess
import sys
import time
import tempfile
import xml.etree.ElementTree as ET
from xml.parsers.expat import ExpatError

from app_session import HERE, AppError, launch_command
from guest_app import container_directory, executable, simulator_platform


def arguments(p):
    p.add_argument("bundle", type=Path, metavar="TESTS.xctest")
    p.add_argument("--data-dir", type=Path, metavar="DIR", help="persist host app data across test runs")
    p.add_argument("--host", type=Path, metavar="HOST.app", help="hosted app for UI tests")
    p.add_argument("--darling", type=Path, metavar="PREFIX", help="use staged Darling with DPREFIX")
    p.add_argument("--library-path", type=Path, default=HERE / "guest")
    p.add_argument("--only-testing", action="append", default=[], metavar="CLASS[/TEST]")
    p.add_argument("--skip-testing", action="append", default=[], metavar="CLASS[/TEST]")
    p.add_argument("--list", action="store_true", help="discover methods without invoking them")
    p.add_argument("--repeat", type=int, default=1, help="run the selection in fresh processes")
    p.add_argument("--timeout", type=float, default=60, help="maximum seconds per process")
    p.add_argument("--json", type=Path, metavar="FILE", help="write a new report or use - for stdout")
    p.add_argument("--minimum-coverage", type=float, metavar="PERCENT", help="require minimum executable line coverage")
    p.add_argument("--coverage", type=Path, metavar="DIR", help="write LLVM, LCOV and JSON coverage to a new directory")
    p.add_argument("--junit", type=Path, metavar="FILE", help="write a new JUnit XML file")


def xml_text(value):
    return re.sub(r"[^\x09\x0a\x0d\x20-\ud7ff\ue000-\ufffd\U00010000-\U0010ffff]", "\ufffd", str(value))


def junit(report):
    suite = ET.Element("testsuite", name=xml_text(report["suite"]), tests=str(report["tests"]),
                       failures=str(report["failed"]), skipped=str(report["skipped"]), errors="0",
                       time=f'{report["duration_ns"]/1e9:.9f}')
    for item in report["cases"]:
        cls, method = item["name"].split("/", 1)
        if report["repeat"] > 1:
            method += f' [{item["iteration"]}]'
        case = ET.SubElement(suite, "testcase", classname=xml_text(cls), name=xml_text(method),
                             time=f'{item["duration_ns"]/1e9:.9f}')
        if item["status"] == "skipped":
            ET.SubElement(case, "skipped", message=xml_text(item["reason"]))
        for failure in item["failures"]:
            message = xml_text(failure["message"])
            tag = ET.SubElement(case, "failure", message=message,
                                type="Assertion" if failure["expected"] else "Exception")
            tag.text = xml_text(f'{failure["file"]}:{failure["line"]} {message}')
    ET.indent(suite)
    return ET.tostring(suite, encoding="utf-8", xml_declaration=True) + b"\n"


def check(item, listing):
    if (not isinstance(item, dict) or not isinstance(item.get("name"), str)
            or not re.fullmatch(r"[^/\s]+/test[^/\s:]*", item["name"])):
        raise AppError("invalid test identifier")
    status = item.get("status")
    if listing:
        if status != "discovered":
            raise AppError("unexpected execution during discovery")
        return
    if (status not in ("passed", "failed", "skipped") or type(item.get("duration_ns")) is not int
            or item["duration_ns"] < 0 or not isinstance(item.get("reason"), str)
            or not isinstance(item.get("failures"), list) or bool(item["failures"]) != (status == "failed")):
        raise AppError("invalid test result")
    for failure in item["failures"]:
        if (not isinstance(failure, dict) or not isinstance(failure.get("message"), str)
                or not isinstance(failure.get("file"), str) or type(failure.get("line")) is not int
                or type(failure.get("expected")) is not bool):
            raise AppError("invalid test failure")


def execute(cmd, env, timeout, listing, coverage=None):
    deadline = time.monotonic() + timeout
    buf = bytearray()
    with tempfile.TemporaryDirectory(prefix="bx-fonts-") as cache, subprocess.Popen(
            cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, env=dict(env, XDG_CACHE_HOME=cache)) as proc:
        try:
            while True:
                remain = deadline - time.monotonic()
                if remain <= 0 or not select.select([proc.stdout], [], [], remain)[0]:
                    raise AppError(f"test runner exceeded {timeout:g} seconds")
                block = os.read(proc.stdout.fileno(), 65536)
                if not block:
                    break
                if len(buf) + len(block) > 16 * 1024 * 1024:
                    raise AppError("test output exceeds 16 MiB")
                buf.extend(block)
            code = proc.wait(timeout=max(.01, deadline-time.monotonic()))
        finally:
            if proc.poll() is None:
                proc.kill()
    cases = []
    seen = set()
    for raw in buf.split(b"\n"):
        if coverage and raw.startswith(b"BX-COVERAGE "):
            coverage.record(raw)
            continue
        if not raw.startswith(b"BX-XCTEST "):
            if raw:
                print(raw.decode(errors="replace"), file=sys.stderr)
            continue
        item = json.loads(raw[len(b"BX-XCTEST "):])
        check(item, listing)
        if item["name"] in seen:
            raise AppError("duplicate test identifier")
        seen.add(item["name"])
        cases.append(item)
    if code != int(any(t["status"] == "failed" for t in cases)):
        raise AppError(f"incomplete test run (guest exit {code})")
    if not cases:
        raise AppError("no matching tests in this bundle")
    if coverage:
        coverage.finish_process()
    return cases


def run(args):
    if not 1 <= args.repeat <= 100 or not 0 < args.timeout <= 86400:
        raise ValueError("repeat must be 1..100 and timeout must be positive and at most one day")
    collect = args.coverage is not None or args.minimum_coverage is not None
    if args.minimum_coverage is not None and not 0 <= args.minimum_coverage <= 100:
        raise ValueError("--minimum-coverage must be between 0 and 100")
    if args.list and (args.junit or collect or args.repeat != 1):
        raise ValueError("--list cannot be combined with --junit, coverage or --repeat")
    destinations = [p.absolute() for p in (args.json, args.junit) if p and p != Path("-")]
    if args.coverage:
        destinations.append(args.coverage.absolute())
    if (args.junit == Path("-") or args.coverage == Path("-") or
            len({p.resolve() for p in destinations}) != len(destinations)):
        raise ValueError("select distinct report files (only --json accepts -)")
    for path in destinations:
        if not path.parent.is_dir():
            raise ValueError(f"missing report parent directory: {path.parent}")
        if os.path.lexists(path):
            raise ValueError(f"report already exists: {path}")
    lib = args.library_path.resolve(strict=True)
    try:
        bundle = executable(args.bundle, tests=True)
        host = executable(args.host) if args.host else lib / "xctest.sim"
        if simulator_platform(bundle, 8) != simulator_platform(host):
            raise ValueError("test bundle and host target different platforms")
    except (struct.error, plistlib.InvalidFileException, ExpatError) as exc:
        raise ValueError("invalid simulator bundle") from exc
    if ":" in str(bundle) or ":" in str(lib):
        raise ValueError("bundle and library paths cannot contain colons")
    env = {k: os.environ[k] for k in ("LANG", "PATH", "LD_LIBRARY_PATH", "TZ") if k in os.environ}
    env["BX_XCTEST"] = "list" if args.list else "run"
    if args.host:
        env["BLOODX86SIM_APP_IMAGE"] = str(host)
    for key, selectors in (("ONLY", args.only_testing), ("SKIP", args.skip_testing)):
        if selectors:
            if any(not re.fullmatch(r"[^/:\s]+(?:/test[^/:\s]*)?", s) for s in selectors):
                raise ValueError("test selection must be CLASS or CLASS/testMethod")
            env["BX_XCTEST_"+key] = ":".join(selectors)
    cmd = launch_command(env, args.darling)
    if args.data_dir is not None:
        if not args.host or args.list:
            raise ValueError("--data-dir requires hosted tests without --list")
        cmd += ["--app-container", container_directory(host, args.data_dir)]
    preload = "/Volumes/SystemRoot" + str(bundle) if args.darling else str(bundle)
    cmd += ["--library-path", f"{lib}:{bundle.parent}", "--load-dylib", preload, "--", host]
    rows = []
    coverage_info = None
    parent = args.coverage.parent if args.coverage else None
    work = tempfile.TemporaryDirectory(dir=parent, prefix=".bx-cov-") if collect else nullcontext()
    with work as folder:
        coverage = None
        if collect:
            from app_coverage import Coverage
            coverage = Coverage(folder, args.coverage, host if args.host else None, bundle)
            env["BX_XCTEST_COVERAGE"] = "1"
        for i in range(1, args.repeat + 1):
            result = execute(cmd, env, args.timeout, args.list, coverage)
            rows.extend(dict(item, iteration=i) for item in result)
        if coverage:
            coverage_info = coverage.finish()
    report = dict(suite=args.bundle.stem, repeat=args.repeat, tests=len(rows), cases=rows,
                  duration_ns=sum(t.get("duration_ns", 0) for t in rows))
    for status in ("passed", "failed", "skipped"):
        report[status] = sum(t["status"] == status for t in rows)
    if coverage_info:
        report["coverage"] = coverage_info
    if args.junit:
        data = junit(report)
        with args.junit.open("xb") as file:
            file.write(data)
    if args.json:
        data = json.dumps(report, indent=2, ensure_ascii=False)
        if args.json == Path("-"):
            print(data)
        else:
            with args.json.open("x", encoding="utf-8") as file:
                file.write(data + "\n")
    if args.json != Path("-"):
        for item in rows:
            print(f'{item["status"]:10} {item["name"]}')
            for issue in item.get("failures", []):
                path = f'{issue["file"]}:{issue["line"]} ' if issue["file"] else ""
                print(f'  {path}{issue["message"]}')
        if not args.list:
            print(f'{len(rows)} tests, {report["failed"]} failed, {report["skipped"]} skipped')
        if coverage_info:
            totals = coverage_info["totals"]
            print("Coverage " + ", ".join(f'{name} {totals[name]["percent"]:.2f}%'
                                         for name in ("lines", "functions", "branches")))
    if args.minimum_coverage is not None:
        lines = coverage_info["lines"]
        actual = 100 * lines["covered"] / lines["executable"]
        if actual < args.minimum_coverage:
            print(f"line coverage {actual:g}% below {args.minimum_coverage:g}%", file=sys.stderr)
            return 1
    return int(report["failed"] != 0)
