"""Build a small, uncompressed UDIF/HFS+ fixture entirely from local files."""
import plistlib
import stat
import struct
import zlib

BLOCK = 4096
NODE = 32768


def write(buf, offset, fmt, *values):
    struct.pack_into(">" + fmt, buf, offset, *values)


def fork(buf, offset, start, size):
    blocks = (size + BLOCK - 1) // BLOCK
    write(buf, offset, "QIIII", size, 0, blocks, start, blocks)


def tree(buf, base, records):
    """One HFS+ B-tree header and room for a single leaf."""
    used = int(bool(records))
    write(buf, base, "IIbBH", 0, 0, 1, 0, 3)
    write(buf, base + 14, "HIIIIHHII", used, used, len(records), used, used, NODE, 516, 2, 1 - used)
    write(buf, base + 50, "BBI", 0, 207, 6)
    for i, offset in enumerate((14, 120, 248, NODE - 8)):
        write(buf, base + NODE - 2 - 2 * i, "H", offset)
    buf[base + 248] = 0xc0 if records else 0x80
    if not records:
        return
    leaf = base + NODE
    write(buf, leaf, "IIbBH", 0, 0, -1, 1, len(records))
    offset = 14
    for i, (_, _, data) in enumerate(sorted(records)):
        write(buf, leaf + NODE - 2 - 2 * i, "H", offset)
        buf[leaf+offset:leaf+offset+len(data)] = data
        offset += len(data)
    assert offset + 2 * len(records) + 2 <= NODE
    write(buf, leaf + NODE - 2 - 2 * len(records), "H", offset)


def hfs(root):
    catalog = 4 * BLOCK
    buf = bytearray(catalog + 4 * NODE)
    records = []
    next_id, files, folders = 16, 0, 0

    def add(path, parent, fid):
        nonlocal next_id, files, folders
        name = path.name.encode("utf-16be")
        key = struct.pack(">HIH", 6 + len(name), parent, len(name) // 2) + name
        mode = path.lstat().st_mode
        is_dir = stat.S_ISDIR(mode)
        row = bytearray(88 if is_dir else 248)
        children = sorted(path.iterdir()) if is_dir else []
        write(row, 0, "HHII", 1 if is_dir else 2, 0, len(children), fid)
        write(row, 12, "IIII", *([3700000000] * 4))
        write(row, 42, "H", mode & 65535)
        if is_dir:
            folders += 1
            for child in children:
                next_id += 1
                add(child, fid, next_id - 1)
        else:
            files += 1
            if stat.S_ISLNK(mode):
                raw = str(path.readlink()).encode()
                row[48:56] = b"slnkrhap"
            else:
                raw = path.read_bytes()
            fork(row, 88, len(buf) // BLOCK, len(raw))
            buf.extend(raw)
            buf.extend(bytes(-len(buf) % BLOCK))
        records.append((parent, path.name.lower(), key + row))

    add(root, 1, 2)
    tree(buf, catalog, records)
    tree(buf, catalog + 2 * NODE, [])
    buf.extend(bytes(BLOCK))
    # Primary volume header, allocation bitmap, extent and catalog trees.
    n = len(buf) // BLOCK
    write(buf, 1024, "2sHI4s", b"H+", 4, 0x100, b"10.0")
    write(buf, 1056, "IIIII", files, folders - 1, BLOCK, n, 0)
    write(buf, 1088, "I", next_id)
    fork(buf, 1136, 1, (n + 7) // 8)
    buf[BLOCK:BLOCK+(n+7)//8] = bytes([255]) * ((n+7)//8)
    fork(buf, 1216, (catalog + 2 * NODE) // BLOCK, 2 * NODE)
    fork(buf, 1296, catalog // BLOCK, 2 * NODE)
    buf[-1024:-512] = buf[1024:1536]
    return bytes(buf)


def dmg(root):
    raw = hfs(root)
    sectors = len(raw) // 512
    # One copy run and the terminating block descriptor.
    table = bytearray(284)
    write(table, 0, "4sIQQQII", b"mish", 1, 0, sectors, 0, 512, 0xfffffffe)
    write(table, 64, "III", 2, 32, zlib.crc32(raw))
    write(table, 200, "I", 2)
    write(table, 204, "IIQQQQ", 1, 0, 0, sectors, 0, len(raw))
    write(table, 244, "IIQQQQ", 0xffffffff, 0, sectors, 0, len(raw), 0)
    name = "whole disk (Apple_HFS : 0)"
    partition = dict(Attributes="0x0050", ID="0", Name=name, CFName=name, Data=bytes(table))
    xml = plistlib.dumps({"resource-fork": {"blkx": [partition]}})
    trailer = bytearray(512)
    write(trailer, 0, "4sIIIQQQ", b"koly", 4, 512, 1, 0, 0, len(raw))
    write(trailer, 56, "II", 1, 1)
    write(trailer, 80, "III", 2, 32, zlib.crc32(raw))
    write(trailer, 216, "QQ", len(raw), len(xml))
    write(trailer, 352, "III", 2, 32, zlib.crc32(table[72:76]))
    write(trailer, 488, "IQ", 1, sectors)
    return raw + xml + trailer
