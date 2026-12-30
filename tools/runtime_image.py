"""Read a trusted local Simulator DMG with 7-Zip, without mounting it."""
from dataclasses import dataclass
import os
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile


@dataclass
class Entry:
    size: int
    mode: str
    target: str = ""


def records(stream):
    row = {}
    for line in stream:
        line = line.rstrip("\n")
        if not line:
            if row:
                yield row
                row = {}
            continue
        key, sep, value = line.partition(" = ")
        if not sep or key in row:
            raise ValueError("ambiguous 7-Zip listing")
        row[key] = value
    if row:
        yield row


def contents(tool, image):
    # Parse the technical listing one record at a time. The full listing
    # of a simulator image can be much larger than its file name table.
    entries = {}
    roots = set()
    marker = ".simruntime/Contents/Resources/RuntimeRoot"
    with subprocess.Popen([tool, "l", "-slt", "-ba", "-sccUTF-8", image], text=True,
                          encoding="utf-8", stdin=subprocess.DEVNULL, stdout=subprocess.PIPE) as proc:
        try:
            for row in records(proc.stdout):
                name = row.get("Path", "")
                if ".simruntime/" not in name or row.get("Alternate Stream") == "+":
                    continue
                if (not name or name.startswith("/") or "\\" in name or any(ord(c) < 32 or ord(c) == 127 for c in name)
                        or any(part in ("", ".", "..") for part in name.split("/"))):
                    raise ValueError(f"unsafe disk image path: {name!r}")
                head, sep, tail = name.partition(marker)
                if sep and (not tail or tail.startswith("/")):
                    roots.add(Path(head + marker))
                path = Path(name)
                if path in entries:
                    raise ValueError(f"duplicate disk image path: {path}")
                mode = row.get("Mode", "")
                if not mode:
                    mode = "d" if row.get("Folder") == "+" else "-"
                size = int(row.get("Size") or "0")
                target = row.get("Symbolic Link", "")
                if target:
                    mode = "l"
                if row.get("Hard Link") or mode[0] not in "d-l" or size < 0:
                    raise ValueError(f"unsupported disk image entry: {path}")
                entries[path] = Entry(size, mode, target)
        finally:
            proc.stdout.close()
        if proc.wait():
            raise ValueError("7-Zip could not list the disk image")
    if len(roots) != 1:
        raise ValueError(f"expected one .simruntime in the disk image, found {len(roots)}")
    root, = roots
    if root in entries and not entries[root].mode.startswith("d"):
        raise ValueError("RuntimeRoot must be a directory")
    meta = {root.parent / "profile.plist", root.parent / "RuntimeVersion.plist",
            root.parent.parent / "Info.plist"}
    selected = {p: e for p, e in entries.items() if p.is_relative_to(root) or p in meta}
    for path, entry in selected.items():
        if path in meta and entry.mode[0] != "-":
            raise ValueError(f"invalid bundle metadata: {path}")
        for parent in path.parents:
            if parent in entries and not entries[parent].mode.startswith("d"):
                raise ValueError(f"non-directory parent of {path}")
    return root, selected


def unpack(image, tmp, app):
    # The input is a developer-provided, already readable UDIF disk image.
    with image.open("rb") as f:
        if image.stat().st_size < 512:
            raise ValueError("truncated DMG")
        f.seek(-512, os.SEEK_END)
        if f.read(4) != b"koly":
            raise ValueError("expected a readable UDIF disk image")
    tool = os.getenv("BX_7Z") or next((str(p) for p in (app / "bin/7zz", app / "bin/7z")
                                        if p.is_file()), None) or shutil.which("7zz") or shutil.which("7z")
    if not tool:
        raise ValueError("set BX_APP or BX_7Z to use 7-Zip with DMG support")
    root, entries = contents(tool, image)
    out = tmp / "files"
    out.mkdir()
    regular = [p for p, e in entries.items() if e.mode.startswith("-")]
    if not regular:
        raise ValueError("no runtime files on disk image")
    if sum(entries[p].size for p in regular) > shutil.disk_usage(tmp).free:
        raise ValueError("not enough disk space to extract the Simulator Runtime")

    def extract(names, *switches, stdout=subprocess.DEVNULL):
        listing = tmp / "paths.txt"
        with listing.open("w", encoding="utf-8") as f:
            for path in names:
                f.write(str(path) + "\n")
        # Select exact names only. Links are never handed to 7-Zip to
        # create, and are materialized only after file extraction.
        args = [tool, "x", "-ssc", "-spd", "-snl-", "-scsUTF-8", "-y",
                "-i@" + str(listing), *switches, image]
        proc = subprocess.run(args, stdin=subprocess.DEVNULL, stdout=stdout)
        if proc.returncode:
            raise ValueError(f"7-Zip extraction failed ({proc.returncode})")

    extract(regular, "-o" + str(out))
    for path, entry in entries.items():
        file = out / path
        if entry.mode.startswith("d"):
            file.mkdir(parents=True, exist_ok=True)
        elif entry.mode.startswith("-"):
            st = file.lstat()
            if file.resolve() != file or not stat.S_ISREG(st.st_mode) or st.st_size != entry.size:
                raise ValueError(f"invalid extracted file: {path}")
            if "x" in entry.mode:
                file.chmod(0o755)

    # APFS supplies link targets in the listing. HFS+ stores them in
    # file data. Read those short records in archive order, in one pass.
    indirect = [p for p, e in entries.items() if e.mode.startswith("l") and not e.target]
    if indirect:
        if any(not 0 < entries[p].size <= 4096 for p in indirect):
            raise ValueError("invalid HFS+ link length")
        with tempfile.TemporaryFile(dir=tmp) as links:
            extract(indirect, "-so", stdout=links)
            if links.tell() != sum(entries[p].size for p in indirect):
                raise ValueError("incomplete HFS+ link data")
            links.seek(0)
            for path in indirect:
                entries[path].target = links.read(entries[path].size).decode("utf-8")
    for path, entry in entries.items():
        if entry.mode.startswith("l"):
            link = out / path
            link.parent.mkdir(parents=True, exist_ok=True)
            target = entry.target
            if not target or len(os.fsencode(target)) > 4096 or any(ord(c) < 32 or ord(c) == 127 for c in target):
                raise ValueError(f"invalid disk image link: {path}")
            if target.startswith("/"):
                target = os.path.relpath(out / root / target.lstrip("/"), link.parent)
            if not Path(os.path.normpath(link.parent / target)).is_relative_to(out / root):
                raise ValueError(f"link escapes RuntimeRoot: {path}")
            link.symlink_to(target)
    for path, entry in entries.items():
        if entry.mode.startswith("l") and not (out / path).resolve().is_relative_to(out / root):
            raise ValueError(f"link escapes RuntimeRoot: {path}")
    return out / root
