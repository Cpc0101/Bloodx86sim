"""Exercise A64 decoder masks against an independent LLVM disassembler.

Bits 23..10 vary exhaustively under each selected high byte. Bits 9..0 are
fixed to Rn=1 and Rd=0 unless --operands is supplied. This is an encoding
sample, not a claim of exhaustive coverage for every operand combination.
"""
import argparse
from collections import Counter
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from isa import ROOT, compare_qemu

FEATURES = ("+v8.5a,+fullfp16,+fp16fml,+i8mm,+bf16,+sha3,+sm4,+crypto,+dotprod,"
            "+fp-armv8,+neon,+cssc,+pauth,+flagm,+altnzcv,+complxnum,+rcpc,"
            "+fptoint,+rdm,+lse,+specrestrict,+sb,+crc")
FP_SIMD = [prefix | suffix for suffix in (14, 15)
           for prefix in (0x00, 0x20, 0x40, 0x60, 0x50, 0x70, 0x10, 0x90)]


def disassemble(words):
    """Write synthetic data to an ELF text section. No input file is executed."""
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        raw = tmp / "words.bin"
        obj = tmp / "words.o"
        raw.write_bytes(struct.pack(f"<{len(words)}I", *words))
        subprocess.run(["llvm-objcopy", "-I", "binary", "-O", "elf64-littleaarch64",
                        "--rename-section", ".data=.text,alloc,load,code,readonly,contents",
                        raw, obj], check=True)
        result = {}
        command = ["llvm-objdump", "-d", "--mattr=" + FEATURES, "--no-leading-addr", obj]
        with subprocess.Popen(command, stdout=subprocess.PIPE, text=True) as proc:
            for line in proc.stdout:
                fields = line.strip().split(None, 1)
                if len(fields) != 2 or len(fields[0]) != 8:
                    continue
                result[int(fields[0], 16)] = fields[1].strip().replace("\t", " ")
            if proc.wait():
                raise RuntimeError("LLVM disassembly failed")
        if set(result) != set(words):
            raise RuntimeError("incomplete disassembly or incompatible llvm-objdump output format")
        return {word: asm for word, asm in result.items() if asm != "<unknown>"}


def accepted(words):
    probe = subprocess.run([ROOT / "target/differential", "--probe"], check=True, text=True,
                           input="".join(f"{word:08x}\n" for word in words), stdout=subprocess.PIPE)
    rejected = {int(line, 16) for line in probe.stdout.splitlines()}
    return set(words).difference(rejected)


def exercise(valid, samples):
    # Only FP and SIMD. No branches or memory operations can appear here.
    # Batches fit between .cases at 0x10000 and .text at 0x80000.
    words = list(valid)
    env = dict(os.environ, BX_ISA_FLAGS="2", BX_ISA_FPCR="0", BX_ISA_FPSR="0",
               BX_ISA_SAMPLES=str(samples), BX_ISA_SEED=str(0x96DD720F9BCB419B))
    status = 0
    for base in range(0, len(words), 8192):
        batch = words[base:base + 8192]
        data = "".join(f"{word:08x} {valid[word]}\n" for word in batch)
        status |= compare_qemu(batch, data, env)
    return status


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--operands", type=lambda s: int(s, 0), default=0x20,
                        help="low ten bits of each word")
    parser.add_argument("--samples", type=int, default=0,
                        help="also compare all supported forms with QEMU at this many states per form")
    args = parser.parse_args()
    if not 0 <= args.operands < 1024 or not 0 <= args.samples <= 65536:
        parser.error("expected ten operand bits and 0..65536 samples")
    if args.samples and 28 in (args.operands >> 5, args.operands & 31):
        parser.error("the QEMU dispatcher reserves X28")
    words = [(header << 24) | (op << 10) | args.operands
             for header in FP_SIMD for op in range(1 << 14)]
    valid = disassemble(words)
    supported = accepted(words)
    missing = set(valid).difference(supported)
    unexpected = supported.difference(valid)
    print(f"{len(words)} words, {len(valid)} decoded by LLVM, {len(supported)} accepted by Blood, "
          f"{len(missing)} missing, {len(unexpected)} unexpectedly accepted", flush=True)
    for group in (missing, unexpected):
        if group:
            counts = Counter(valid.get(w, "<unknown>").split()[0] for w in group)
            print(counts.most_common(15))
            for word in sorted(group)[:12]:
                print(f"{word:08x}  {valid.get(word, '<unknown>')}")
    if missing or unexpected:
        return 1
    return exercise(valid, args.samples) if args.samples else 0


if __name__ == "__main__":
    raise SystemExit(main())
