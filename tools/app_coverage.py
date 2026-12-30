"""Collect Clang frontend counters from SDK-free Simulator test runs."""
import json
from pathlib import Path
import re
import subprocess

from app_build import publish
from app_session import HERE, AppError


class Coverage:
    def __init__(self, work, output, host, bundle):
        self.output = output.absolute() if output else None
        self.work = Path(work)
        self.images = {b"A": host, b"T": bundle}
        self.current = {}
        self.raw = []
        self.size = 0
        self.selected = None

    def record(self, line):
        # The guest selects neither a filename nor a tool argument. Each
        # process can supply one stream per known image, split into lines.
        item = re.fullmatch(rb"BX-COVERAGE ([AT]) ([a-f0-9]{2,4080})", line)
        if not item or not self.images[item[1]] or len(item[2]) % 2:
            raise AppError("invalid coverage event")
        self.size += len(item[2]) // 2
        if self.size > 128 * 1024 * 1024:
            raise AppError("coverage data exceeds 128 MiB")
        self.current.setdefault(item[1], bytearray()).extend(bytes.fromhex(item[2].decode("ascii")))

    def finish_process(self):
        if not self.current:
            raise AppError("no coverage counters, rebuild the host or test bundle with app build --coverage")
        if self.selected is not None and self.selected != set(self.current):
            raise AppError("inconsistent coverage images across test runs")
        self.selected = set(self.current)
        for data in self.current.values():
            path = self.work / f"{len(self.raw)}.profraw"
            path.write_bytes(data)
            self.raw.append(path)
        self.current.clear()

    def finish(self):
        out = self.work / "results"
        # Use the same Blood exporter, tool overrides and line counts as
        # device XCTest. Only publish after every subprocess and parse succeeds.
        images = [self.images[k] for k in sorted(self.selected)]
        cmd = [HERE / "bloodx86sim", "coverage", "export", out.absolute(), images[0],
               *(p.absolute() for p in self.raw), "--full", "--json"]
        for image in images[1:]:
            cmd.extend(["--object", image])
        result = subprocess.run(cmd, stdout=subprocess.PIPE, check=True, timeout=120)
        lines = json.loads(result.stdout)
        with (out / "coverage.json").open("rb") as f:
            totals = json.load(f)["data"][0]["totals"]
        info = dict(images=[str(path) for path in images], lines=lines, totals=totals)
        if self.output:
            publish(out, self.output)
            info["directory"] = str(self.output)
        return info
