#!/usr/bin/env python3
"""Build independently reusable BAOT shards from an installed ARM64 dyld cache."""
import argparse
from bisect import bisect_right
from collections import Counter
from dataclasses import dataclass
import fcntl
import contextlib
import hashlib
import json
import mmap
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import tempfile
import sys
import time
from concurrent.futures import ThreadPoolExecutor

HERE = Path(__file__).resolve().parent
CLI = HERE / "bloodx86sim" if HERE.name == "target" else HERE.parent / "target/bloodx86sim"
CHUNK = 256 * 1024
CACHE = Path("System/Library/Caches/com.apple.dyld/dyld_sim_shared_cache_arm64")


def runtime_root(path):
    if path.suffix == ".simruntime":
        path = path / "Contents/Resources/RuntimeRoot"
    elif (path / "RuntimeRoot").is_dir():
        path = path / "RuntimeRoot"
    return path.resolve(strict=True)


def cache_parts(main, data, header_size, declared_only):
    offset, count = struct.unpack_from("<II", data, 392) if header_size >= 400 else (0, 0)
    if not count:
        # Legacy loose collections had no table. Never mix those files into
        # an installed runtime or one with explicit subcache identities.
        if not declared_only:
            pattern = re.compile(re.escape(main.name) + r"\.\d+(?:\.[a-zA-Z0-9_]+)*")
            for path in sorted(main.parent.iterdir()):
                if pattern.fullmatch(path.name):
                    yield path, None, None
        return
    stride = 56 if header_size >= 460 else 24
    if count > 128 or offset < header_size or offset + stride * count > len(data):
        raise ValueError("invalid subcache table")
    base, = struct.unpack_from("<Q", data, header_size)
    for i in range(count):
        pos = offset + i * stride
        uuid, delta = struct.unpack_from("<16sQ", data, pos)
        suffix = f".{i+1}"
        if stride == 56:
            raw, sep, _ = data[pos+24:pos+56].partition(b"\0")
            if not sep or not raw.startswith(b".") or b"/" in raw:
                raise ValueError("invalid subcache suffix")
            suffix = raw.decode("ascii")
        yield main.with_name(main.name + suffix), uuid, base + delta


def mappings(stack, main, *, declared_only=False):
    table = []

    def load(path, uuid=None, first_address=None):
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"missing or linked cache file: {path}")
        with path.open("rb") as f:
            data = stack.enter_context(mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ))
        if data[:16] != b"dyld_v1   arm64\0":
            raise ValueError(f"{path} is not an ARM64 dyld cache")
        start, count = struct.unpack_from("<II", data, 16)
        if start < 104 or not 1 <= count <= 512 or start + count * 32 > len(data):
            raise ValueError(f"truncated mapping table in {path}")
        if uuid is not None and (data[88:104] != uuid or struct.unpack_from("<Q", data, start)[0] != first_address):
            raise ValueError(f"subcache UUID or address mismatch: {path}")
        for i in range(count):
            addr, size, offset = struct.unpack_from("<QQQ", data, start + 32 * i)
            if not size or addr + size >= 1 << 64 or offset + size > len(data):
                raise ValueError(f"mapping exceeds {path}")
            table.append((addr, addr + size, offset, path, data))
        return data, start

    data, start = load(main)
    for part in cache_parts(main, data, start, declared_only):
        load(*part)
    table.sort(key=lambda m: m[0])
    for a, b in zip(table, table[1:]):
        if a[1] > b[0]:
            raise ValueError("overlapping cache mappings")
    return table


def resolve(table, addr, size):
    for start, end, offset, path, data in table:
        if start <= addr and addr + size <= end:
            return path, data, offset + addr - start
    raise ValueError(f"missing mapping at {addr:#x}, check subcaches")


def sections(table, addr):
    _, data, base = resolve(table, addr, 32)
    magic, cpu, _, _, ncmd, length = struct.unpack_from("<6I", data, base)
    if (magic, cpu) != (0xfeedfacf, 0x0100000c):
        raise ValueError(f"invalid Mach-O at {addr:#x}")
    resolve(table, addr, 32 + length)
    off = base + 32
    end = off + length
    for _ in range(ncmd):
        if off + 8 > end:
            raise ValueError("truncated load command")
        kind, size = struct.unpack_from("<II", data, off)
        if size < 8 or off + size > end:
            raise ValueError("invalid load command")
        if kind == 0x19:
            if size < 72:
                raise ValueError("truncated LC_SEGMENT_64")
            vm, span = struct.unpack_from("<QQ", data, off + 24)
            prot, count = struct.unpack_from("<II", data, off + 60)
            if 72 + count * 80 > size:
                raise ValueError("truncated section table")
            for index in range(count):
                pos = off + 72 + 80 * index
                if not prot & 4 or data[pos:pos+16].rstrip(b"\0") != b"__text":
                    continue
                pc, length = struct.unpack_from("<QQ", data, pos + 32)
                if pc < vm or pc + length > vm + span or (pc | length) % 4:
                    raise ValueError("invalid __text range")
                yield pc, length
        off += size
    if off != end:
        raise ValueError("unused bytes in load command table")

@dataclass(frozen=True)
class Shard:
    image: str
    path: Path
    offset: int
    pc: int
    size: int
    source: str


def divide(name, path, data, offset, pc, size):
    if (pc | size | offset) % 4 or pc < 0 or pc + size >= 1 << 64 or offset + size > len(data):
        raise ValueError(f"invalid section for {name}")
    for delta in range(0, size, CHUNK):
        n = min(size - delta, CHUNK)
        pos = offset + delta
        yield Shard(name, path, pos, pc + delta, n, hashlib.sha256(data[pos:pos+n]).hexdigest())


def cache_jobs(main):
    runtime = main.is_dir()
    if runtime:
        main = runtime_root(main) / CACHE
    with contextlib.ExitStack() as stack:
        table = mappings(stack, main, declared_only=runtime)
        catalog = subprocess.check_output([CLI, "aot", "images", main], text=True)
        seen = set()
        for line in catalog.splitlines():
            addr, _, name = line.split("\t", 2)
            if addr in seen:
                continue
            seen.add(addr)
            for pc, size in sections(table, int(addr)):
                path, data, offset = resolve(table, pc, size)
                yield from divide(name, path, data, offset, pc, size)


def arm_slice(data):
    magic, n = struct.unpack_from(">II", data)
    if magic not in (0xcafebabe, 0xcafebabf):
        return 0, len(data)
    fmt = ">IIIII" if magic == 0xcafebabe else ">IIQQII"
    stride = struct.calcsize(fmt)
    if n > 128 or 8 + stride * n > len(data):
        raise ValueError("invalid universal header")
    for i in range(n):
        arch, _, pos, length, *_ = struct.unpack_from(fmt, data, 8 + i * stride)
        if arch == 0x0100000c and pos >= 8 + stride * n and pos + length <= len(data):
            return pos, length
    raise ValueError("no arm64 slice")


def program_jobs(path, base=None, span=None):
    """Standalone executable or a dylib at its assigned load address."""
    with path.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        begin, length = arm_slice(data)
        magic, cpu, _, _, ncmd, cmds = struct.unpack_from("<6I", data, begin)
        if (magic, cpu) != (0xfeedfacf, 0x0100000c) or 32 + cmds > length:
            raise ValueError(f"invalid ARM64 image {path}")
        start, end = begin + 32, begin + 32 + cmds
        table = []
        text = None
        for _ in range(ncmd):
            if start + 8 > end:
                raise ValueError("truncated load command")
            kind, size = struct.unpack_from("<II", data, start)
            if size < 8 or start + size > end or kind == 25 and size < 72:
                raise ValueError("invalid load command")
            if kind == 25:
                addr, vsz, offset, count = struct.unpack_from("<4Q", data, start + 24)
                if offset + count > length or count > vsz or addr + vsz >= 1 << 64:
                    raise ValueError("invalid segment")
                if not offset and count and data[start+8:start+24].rstrip(b"\0") == b"__TEXT":
                    text = addr
                if count:
                    table.append((addr, addr+count, begin+offset, path, data))
            start += size
        if text is None:
            raise ValueError("missing __TEXT")
        for pc, size in sections(table, text):
            if pc < text or span is not None and pc + size > text + span:
                raise ValueError(f"code does not fit the placement for {path}")
            _, _, offset = resolve(table, pc, size)
            located = pc if base is None else base + pc - text
            yield from divide(str(path), path, data, offset, located, size)


def placed_jobs(root, placement):
    root = root.resolve()
    for line in placement.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        fields = line.split(None, 4)
        if len(fields) == 5 and fields[2].isdigit() and fields[3].isdigit():
            addr, reserved, length, _, name = fields
            span = int(reserved, 16)
        else:
            addr, name = line.split(None, 1)
            span = length = None
        path = (root / name.lstrip("/")).resolve(strict=True)
        if not path.is_relative_to(root):
            raise ValueError(f"placement escapes runtime root: {name}")
        if length is not None and path.stat().st_size != int(length):
            raise ValueError(f"image length does not match placement: {name}")
        yield from program_jobs(path, int(addr, 16), span)


def trace_key(jobs):
    h = hashlib.sha256()
    for job in jobs:
        h.update(struct.pack("<QQ", job.pc, job.size))
        h.update(bytes.fromhex(job.source))
    return int.from_bytes(h.digest()[:8], "little") | 1


def hot_addresses(jobs, profiles, resident, limit):
    key = trace_key(jobs)
    hits = Counter()
    starts = [job.pc for job in jobs]
    for weight, inputs in ((1, profiles), (4, resident)):
        for path in inputs:
            with open(path, "rb", opener=lambda p, flags: os.open(p, flags | os.O_NONBLOCK)) as f:
                if not stat.S_ISREG(os.fstat(f.fileno()).st_mode):
                    raise ValueError(f"expected a regular profile: {path}")
                data = f.read((1 << 20) + 1)
            if not 16 <= len(data) <= 1 << 20 or len(data) % 8:
                raise ValueError(f"invalid profile length: {path}")
            if int.from_bytes(data[:8], "little") != key:
                raise ValueError(f"profile does not match this code placement: {path}")
            for pc, in struct.iter_unpack("<Q", memoryview(data)[8:]):
                if pc % 4:
                    raise ValueError(f"misaligned PC {pc:#x} in {path}")
                index = bisect_right(starts, pc) - 1
                if index >= 0 and pc - starts[index] < jobs[index].size:
                    hits[(index, pc - starts[index])] += weight
    if (profiles or resident) and not hits:
        raise ValueError("profiles contain no PCs in the supplied images")
    plans = [[] for _ in jobs]
    for i, offset in sorted(hits, key=lambda item: (-hits[item], item))[:limit]:
        plans[i].append(offset)
    return plans


def sha(path):
    with path.open("rb") as f:
        digest = hashlib.sha256()
        for chunk in iter(lambda: f.read(1 << 20), b""):
            digest.update(chunk)
        return digest.hexdigest()


def compile_job(job, offsets, args, previous, compiler):
    out = args.output
    plan = b"".join(struct.pack("<Q", n) for n in offsets)
    mode = "hot" if args.hot_only or args.index_only else "all"
    identity = hashlib.sha256(compiler + mode.encode() + struct.pack("<QQ", job.pc, job.size)
                              + bytes.fromhex(job.source) + plan).hexdigest()
    name = identity + ".baot"
    dest = out / name
    key = int(identity[:16], 16) or 1
    meta = dict(image=job.image, pc=job.pc, size=job.size, file=name, source=job.source)
    if mode == "hot" and not plan:
        return dict(meta, blocks=0, skipped=0, sha256="0" * 64), False

    old = previous.get(name)
    if (old and all(old.get(k) == v for k, v in meta.items() if k != "image")
            and dest.is_file() and not dest.is_symlink() and sha(dest) == old["sha256"]):
        return dict(old, **meta), True
    # The compiler only reads this chunk. Do not commit an index for an
    # image replaced under us during a long cache build.
    with tempfile.TemporaryDirectory(dir=out, prefix=".compile-") as scratch:
        scratch = Path(scratch)
        args_cli = [CLI, "aot", "shard", job.path, str(job.offset), str(job.size),
                    str(job.pc), str(key), scratch / name]
        if plan:
            (scratch / "plan").write_bytes(plan)
            args_cli.extend([mode, scratch / "plan"])
        skipped = int(subprocess.check_output(args_cli, text=True))
        with job.path.open("rb") as f:
            f.seek(job.offset)
            if hashlib.sha256(f.read(job.size)).hexdigest() != job.source:
                raise ValueError(f"source changed during compilation: {job.path}")
        with (scratch / name).open("rb") as f:
            header = f.read(64)
        if header[:8] != b"BAOT0001" or struct.unpack_from("<3Q", header, 16) != (key, job.pc, job.size):
            raise ValueError(f"invalid generated shard {name}")
        blocks, = struct.unpack_from("<Q", header, 40)
        digest = sha(scratch / name)
        os.replace(scratch / name, dest)
    return dict(meta, blocks=blocks, skipped=skipped, sha256=digest), False


def build(args):
    if args.placement:
        source = placed_jobs(args.cache, args.placement)
    elif args.image:
        source = program_jobs(args.cache, args.base)
    else:
        source = cache_jobs(args.cache)
    jobs = sorted(source, key=lambda item: item.pc)
    if not jobs or len(jobs) > 65536:
        raise ValueError("expected 1..65536 nonempty code shards")
    for left, right in zip(jobs, jobs[1:]):
        if left.pc + left.size > right.pc:
            raise ValueError(f"overlapping code: {left.image} / {right.image}")
    plans = hot_addresses(jobs, args.live, args.resident, args.limit)
    manifest = args.output / "manifest.json"
    previous = json.loads(manifest.read_text()) if manifest.is_file() else []
    known = {item["file"]: item for item in previous}
    # Only the PIC generator ABI and the bytes going into this shard can
    # affect the output. Rebuilding an unrelated CLI command is free.
    version = int(subprocess.check_output([CLI, "aot", "version"], text=True))
    compiler = b"BAOT/shard/3" + struct.pack("<I", version)

    def task(pair):
        return compile_job(*pair, args, known, compiler)

    with ThreadPoolExecutor(max_workers=args.j) as pool:
        results = list(pool.map(task, zip(jobs, plans)))
    entries = [item for item, _ in results]
    with tempfile.TemporaryDirectory(dir=args.output, prefix=".manifest-") as scratch:
        temp = Path(scratch) / "index"
        temp.write_text(json.dumps(entries, indent=2))
        if temp.stat().st_size > 32 << 20:
            raise ValueError("manifest exceeds 32 MiB")
        os.replace(temp, manifest)
    print(json.dumps(dict(shards=len(entries), reused=sum(hit for _, hit in results),
                          blocks=sum(item["blocks"] for item in entries),
                          skipped=sum(item["skipped"] for item in entries))), flush=True)


def snapshot(folder):
    # Profile writers publish with rename. Ignore their temporary files,
    # links, pipes and subdirectories. Include inode to notice replacements.
    files = {}
    for path in sorted(folder.glob("*.live")):
        try:
            info = path.lstat()
        except FileNotFoundError:
            continue
        if stat.S_ISREG(info.st_mode):
            files[path] = (info.st_ino, info.st_mtime_ns, info.st_size)
    return files


def watch(args, fd):
    folder = args.watch_live
    folder.mkdir(parents=True, exist_ok=True)
    previous = None
    while True:
        files = snapshot(folder)
        if previous != files:
            # Keep serving the last valid catalog when profiles are rotated
            # away. Hold the writer lock only during an actual update.
            fcntl.flock(fd, fcntl.LOCK_EX)
            try:
                if files or not (args.output / "manifest.json").exists():
                    args.resident = [p for p in files if p.name.endswith(".resident.live")]
                    args.live = [p for p in files if not p.name.endswith(".resident.live")]
                    args.hot_only = bool(files)
                    args.index_only = not files
                    build(args)
            except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as exc:
                if not (args.output / "manifest.json").is_file():
                    raise
                print(f"dyld AOT: retaining previous catalog: {exc}", file=sys.stderr, flush=True)
            finally:
                fcntl.flock(fd, fcntl.LOCK_UN)
            previous = files
        time.sleep(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache", type=Path, help="dyld cache, RuntimeRoot, .simruntime, image or placement root")
    parser.add_argument("output", type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--image", action="store_true", help="standalone Mach-O executable or dylib")
    group.add_argument("--placement", type=Path, help="x86Sim placement file, supply runtime root as input")
    parser.add_argument("--base", type=lambda v: int(v, 0), help="assigned __TEXT vmaddr with --image")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--index-only", action="store_true", help="catalog for initial .live collection")
    mode.add_argument("--hot-only", action="store_true", help="compile just the observed PCs")
    mode.add_argument("--watch-live", type=Path, metavar="DIR",
                      help="maintain hot shards from DIR/*.live at low priority until stopped")
    parser.add_argument("--live", action="append", type=Path, default=[], help="add a matching .live file")
    parser.add_argument("--resident", action="append", type=Path, default=[], help="resident profile, weight 4")
    parser.add_argument("--limit", type=int, help="maximum number of ranked entry points")
    parser.add_argument("--idle", action="store_true", help="deprioritize the builder and its workers")
    parser.add_argument("-j", type=int, choices=range(1, 33), default=4)
    args = parser.parse_args()
    if args.base is not None and not args.image:
        parser.error("--base requires --image")
    if args.hot_only and not (args.live or args.resident):
        parser.error("--hot-only requires a matching profile")
    if args.index_only and (args.live or args.resident):
        parser.error("--index-only cannot consume profiles")
    if args.limit is not None and args.limit <= 0:
        parser.error("--limit must be positive")
    if args.watch_live and (args.live or args.resident):
        parser.error("--watch-live reads its own profiles, use *.resident.live for resident code")
    if args.idle or args.watch_live:
        os.nice(15)
    args.output.mkdir(parents=True, exist_ok=True)
    # A lock on the directory does not create a mutable lockfile beside
    # trusted executable shards. Readers always see one complete manifest.
    fd = os.open(args.output, os.O_DIRECTORY | os.O_RDONLY)
    try:
        if args.watch_live:
            return watch(args, fd)
        fcntl.flock(fd, fcntl.LOCK_EX)
        build(args)
    finally:
        os.close(fd)


if __name__ == "__main__":
    try:
        main()
    except (KeyError, OSError, ValueError, TypeError, struct.error, subprocess.CalledProcessError) as e:
        sys.exit(f"dyld AOT: {e}")
