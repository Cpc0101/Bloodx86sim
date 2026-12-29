"""Report instructions seen in local ARM64 Mach-O text but missing in Tier 0.

This is an opcode inventory. Each distinct word runs in an isolated test
state and cannot execute a second instruction. No guest is launched. A word
accepted by this probe still needs independent semantic tests.
"""
import argparse
from collections import Counter
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
APP = Path(os.environ.get("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
FILE = re.compile(r"^(.+?)(?: \(architecture arm64\))?:$")
RAW = re.compile(r"^\s*([0-9a-f]+):\s+\.long\s+0x([0-9a-f]{1,8})\s*$")
UNPARSED = re.compile(r"^\s*[0-9a-f]+:\s+\S")
WORD = re.compile(r"^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2} ){3}[0-9a-f]{2})\s+(\S+)")


def macho_files(paths):
    for item in paths:
        if item.is_dir():
            yield from sorted(item.rglob("*.sim"))
            yield from sorted(item.rglob("*.dylib"))
        else:
            yield item


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="*", type=Path, default=[APP / "tests/arm64"],
                        help="ARM64 Mach-O file(s), or directories containing .sim and .dylib files")
    parser.add_argument("--strict", action="store_true", help="fail on an unsupported word")
    args = parser.parse_args()
    files = list(macho_files(args.paths))
    if not files:
        parser.error("no input binaries, pass ARM64 Mach-O paths or set BX_APP")
    counts = Counter()
    examples = {}
    for base in range(0, len(files), 96):
        chunk = files[base:base + 96]
        names = {str(path) for path in chunk}
        command = ["llvm-objdump", "--macho", "--arch=arm64",
                   "--mattr=+v8.5a,+fullfp16,+fp16fml,+i8mm,+bf16,+sha3,+sm4,+crypto",
                   "-d", *chunk]
        seen = set()
        name = None
        with subprocess.Popen(command, stdout=subprocess.PIPE, text=True) as objdump:
            for line in objdump.stdout:
                if (header := FILE.match(line)) and header.group(1) in names:
                    name = header.group(1)
                    continue
                if match := WORD.match(line):
                    pc, word, mnemonic = match.groups()
                    word = bytes.fromhex(word)[::-1].hex()
                elif match := RAW.match(line):
                    # Unsupported by the disassembler, still valid probe input.
                    pc, word = match.groups()
                    word = word.zfill(8)
                    mnemonic = ".long"
                elif UNPARSED.match(line):
                    objdump.kill()
                    parser.error(f"unknown text record in {name}: {line.strip()}")
                else:
                    continue
                seen.add(name)
                counts[word] += 1
                if word not in examples:
                    examples[word] = (Path(name).name, pc, mnemonic)
            if objdump.wait():
                parser.error("llvm-objdump failed")
        for path in chunk:
            if str(path) not in seen:
                parser.error(f"no ARM64 Mach-O text decoded for {path}")
    missing = subprocess.run([ROOT / "target/differential", "--probe"],
                             input="\n".join(counts) + "\n", text=True, check=True,
                             stdout=subprocess.PIPE).stdout.splitlines()
    # UDF #imm16 must exit as an illegal instruction. A successful
    # fall-through for any such word is itself an inventory failure.
    undefined = {word for word in counts if int(word, 16) <= 0xffff}
    accepted_udf = undefined.difference(missing)
    if accepted_udf:
        parser.error(f"UDF did not raise EXIT_UNIMPL for {sorted(accepted_udf)}")
    missing = set(missing).difference(undefined)
    print(f"{len(files)} files, {sum(counts.values())} instructions, "
          f"{len(counts)} distinct encodings, {len(undefined)} UDF, {len(missing)} unsupported encodings")
    for word in sorted(missing, key=lambda w: (-counts[w], w)):
        name, pc, mnemonic = examples[word]
        print(f"{word}  {mnemonic:16s}  {counts[word]:6d} occurrences  {name} at 0x{pc}")
    return int(args.strict and bool(missing))


if __name__ == "__main__":
    raise SystemExit(main())
