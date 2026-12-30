"""Assemble the corpus independently then compare Blood with QEMU or Unicorn."""
from pathlib import Path
import argparse
import os
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def integer():
    for r in ("w", "x"):
        a, b, c, d = (r + str(i) for i in range(4))
        for op in ("add", "adds", "sub", "subs", "and", "ands", "orr", "orn", "eor"):
            for shift in ("", ", lsl #7", ", lsr #16", ", asr #3"):
                yield f"{op} {a}, {b}, {c}{shift}"
            yield f"{op} {b}, {b}, {c}"
        for op in ("add", "adds", "sub", "subs"):
            yield f"{op} {a}, {b}, #123"
        for op in ("and", "ands", "orr", "eor"):
            yield f"{op} {a}, {b}, #0xff00"
        for op in ("movk", "movn", "movz"):
            yield f"{op} {b}, #4660, lsl #16"
        for op in ("lslv", "lsrv", "asrv", "rorv", "udiv", "sdiv"):
            yield f"{op} {a}, {b}, {c}"
        for op in ("rbit", "cls", "clz", "rev", "rev16"):
            yield f"{op} {a}, {b}"
        for op in ("madd", "msub"):
            yield f"{op} {a}, {b}, {c}, {d}"
        for op in ("sbfm", "ubfm"):
            yield f"{op} {a}, {b}, #2, #15"
            yield f"{op} {a}, {b}, #18, #7"
        for op in ("csel", "csinc", "csneg", "csinv"):
            for cond in ("eq", "cc", "lt", "gt", "vs", "ls"):
                yield f"{op} {a}, {b}, {c}, {cond}"
    yield "rev32 x0, x1"
    yield "add sp, sp, #16"
    yield "subs xzr, sp, #24"
    yield "orr x0, xzr, x1"
    yield "sub x0, xzr, x1"


def memory():
    for reg in ("w0", "x0", "s0", "d0", "q0"):
        for op in ("ldr", "str"):
            yield f"{op} {reg}, [x20, #32]"
    for r in ("w", "x"):
        for op in ("ldp", "stp"):
            for suffix in ("[sp, #16]", "[x20, #-16]!", "[x20], #16"):
                yield f"{op} {r}0, {r}1, {suffix}"
        for op in ("ldr", "str"):
            for suffix in ("[sp, #-16]!", "[x20], #16", "[x20, x21]"):
                yield f"{op} {r}0, {suffix}"
        for op in ("ldrsb", "ldrsh"):
            yield f"{op} {r}0, [x20, #2]"
        for op in ("ldadd", "swp", "cas"):
            yield f"{op} {r}0, {r}1, [x20]"
    for op in ("ldrb", "strb", "ldrh", "strh"):
        yield f"{op} w0, [sp, #16]"
    yield "ldrsw x0, [x20, #4]"


def atomics():
    for size, r in (("b", "w"), ("h", "w"), ("", "w"), ("", "x")):
        for op in ("ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin", "swp", "cas"):
            for order in ("", "a", "l", "al"):
                yield f"{op}{order}{size} {r}1, {r}2, [x20]"
        for op in ("ldar", "stlr", "ldxr", "ldaxr", "ldapr"):
            yield f"{op}{size} {r}1, [x20]"
    for r in ("w", "x"):
        for op in ("ldxp", "ldaxp"):
            yield f"{op} {r}1, {r}2, [x20]"
        for order in ("", "a", "l", "al"):
            yield f"casp{order} {r}0, {r}1, {r}2, {r}3, [x20]"
    for op in ("clrex", "dmb ish", "dsb sy", "isb"):
        yield op


def addressing():
    for reg in ("b0", "h0", "s0", "d0", "q0", "w0", "x0"):
        for op in ("ldr", "str"):
            for addr in ("[x20, #32]", "[x20, x21]", "[x20, w21, sxtw]",
                         "[sp, #16]!", "[x20], #-32", "[x20, #-8]"):
                yield f"{op} {reg}, {addr}"
    for r in ("s", "d", "q", "w", "x"):
        for op in ("ldp", "stp", "ldnp", "stnp"):
            yield f"{op} {r}0, {r}1, [x20, #32]"
            if "n" not in op:
                yield f"{op} {r}0, {r}1, [sp, #-32]!"
                yield f"{op} {r}0, {r}1, [sp], #16"
    for op in ("ldrsb w0", "ldrsb x0", "ldrsh w0", "ldrsh x0", "ldrsw x0"):
        for addr in ("[x20, #-8]", "[x20, x21]", "[x20, #8]!", "[sp], #8"):
            yield f"{op}, {addr}"
    yield "ldpsw x0, x1, [x20], #16"
    yield "ldr x0, [x20, w21, uxtw #3]"
    yield "str q1, [x20, w21, sxtw #4]"
    yield "ldr d0, [sp, x21, sxtx #3]"


def simd():
    for op in ("orr", "eor", "and", "bic", "orn", "bsl", "bit", "bif"):
        for shape in ("8b", "16b"):
            yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}"
    for op in ("add", "sub", "cmeq", "cmgt", "mul"):
        for shape in ("8b", "16b", "4h", "8h", "2s", "4s", "2d"):
            if shape == "2d" and op == "mul":
                continue
            yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}"


def jit_vectors():
    for length in (8, 16):
        for op in ("tbl", "tbx"):
            yield f"{op} v0.{length}b, {{v30.16b, v31.16b, v0.16b, v1.16b}}, v0.{length}b"
            yield f"{op} v31.{length}b, {{v31.16b}}, v31.{length}b"
    # Explicit source/destination overlap, sign boundaries and the high
    # vector registers. Also exercise the zeroing of unused destination bits.
    for shape in ("8b", "16b", "4h", "8h", "2s", "4s", "2d"):
        lane = shape[-1]
        for op in ("addp", "cmeq", "cmgt", "cmtst", "cmhi", "cmhs", "cmge"):
            yield f"{op} v1.{shape}, v2.{shape}, v1.{shape}"
        for op in ("abs", "neg"):
            yield f"{op} v31.{shape}, v31.{shape}"
        for op in ("cmgt", "cmlt", "cmge", "cmle", "cmeq"):
            yield f"{op} v2.{shape}, v2.{shape}, #0"
        if lane == "d":
            continue
        for op in ("shadd", "uhadd", "uhsub", "shsub", "srhadd", "urhadd", "smin", "umax",
                   "smaxp", "uminp", "sabd", "uabd", "saba", "uaba"):
            yield f"{op} v31.{shape}, v31.{shape}, v2.{shape}"
        for op in ("cls", "clz", "rev64"):
            yield f"{op} v31.{shape}, v31.{shape}"
        if lane == "b":
            for op in ("cnt", "mvn", "rbit", "rev16", "rev32"):
                yield f"{op} v1.{shape}, v1.{shape}"
        if shape != "2s":
            for op in ("sminv", "umaxv", "addv"):
                yield f"{op} {lane}31, v31.{shape}"
        if lane != "d":
            for op in ("saddlp", "uaddlp", "sadalp", "uadalp"):
                dst = f"{int(shape[:-1])//2}{'hsd'['bhs'.index(lane)]}"
                yield f"{op} v31.{dst}, v31.{shape}"
    for lane in "bhsd":
        bits = 8 << "bhsd".index(lane)
        for suffix in ("", "2"):
            width = 128 if suffix else 64
            shape = f"{width // bits}{lane}"
            if bits <= width // 2:
                for op in ("sqadd", "uqadd", "sqsub", "uqsub"):
                    yield f"{op} v1.{shape}, v2.{shape}, v1.{shape}"
                for op in ("sqneg", "sqabs", "usqadd", "suqadd"):
                    yield f"{op} v2.{shape}, v2.{shape}"
                for op in ("sqshl", "uqshl", "sqshlu", "sli", "shl"):
                    for count in (0, bits - 1):
                        yield f"{op} v31.{shape}, v31.{shape}, #{count}"
                for op in ("sshr", "ushr", "srshr", "urshr", "srsra", "ursra", "sri"):
                    for count in (1, bits):
                        yield f"{op} v2.{shape}, v2.{shape}, #{count}"
            if lane == "d":
                continue
            src = f"{64 // bits}{'hsd'['bhs'.index(lane)]}"
            for op in ("shrn", "rshrn", "sqshrn", "sqrshrn", "uqshrn", "uqrshrn", "sqshrun", "sqrshrun"):
                for count in (1, bits):
                    yield f"{op}{suffix} v31.{shape}, v31.{src}, #{count}"
            for op in ("xtn", "sqxtn", "uqxtn", "sqxtun"):
                yield f"{op}{suffix} v1.{shape}, v1.{src}"
            for op in ("addhn", "subhn", "raddhn", "rsubhn"):
                yield f"{op}{suffix} v1.{shape}, v1.{src}, v2.{src}"
            for op in ("sabal", "uabal", "sabdl", "uabdl"):
                yield f"{op}{suffix} v1.{src}, v1.{shape}, v2.{shape}"
        for op in ("sqabs", "sqneg", "suqadd", "usqadd"):
            yield f"{op} {lane}1, {lane}2"
        for op in ("sqadd", "uqadd", "sqsub", "uqsub"):
            yield f"{op} {lane}0, {lane}1, {lane}2"
    yield "fmov v31.d[1], x1"
    yield "fmov x2, v1.d[1]"


def shifts():
    for op in ("sshl", "ushl", "sqrshl", "uqrshl", "sqshl", "uqshl", "srshl", "urshl"):
        for shape in ("8b", "16b", "4h", "8h", "2s", "4s", "2d"):
            yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}"
            yield f"{op} v2.{shape}, v1.{shape}, v2.{shape}"
            yield f"{op} v31.{shape}, v31.{shape}, v31.{shape}"
        yield f"{op} d0, d1, d2"
    for op in ("shrn", "rshrn", "sqshrn", "sqrshrn", "uqshrn", "uqrshrn", "sqshrun", "sqrshrun"):
        for dst, upper, src in (("8b", "16b", "8h"), ("4h", "8h", "4s"), ("2s", "4s", "2d")):
            yield f"{op} v0.{dst}, v1.{src}, #1"
            yield f"{op}2 v0.{upper}, v1.{src}, #7"


def copies():
    for shape in ("8b", "16b", "4h", "8h", "2s", "4s", "2d"):
        lane = shape[-1]
        index = 128 // (8 << "bhsd".index(lane)) - 1
        gp = "x" if lane == "d" else "w"
        for src in (f"{gp}1", f"v1.{lane}[{index}]"):
            yield f"dup v0.{shape}, {src}"
        for src in (f"{gp}1", f"v1.{lane}[0]", f"v0.{lane}[0]"):
            yield f"mov v0.{lane}[{index}], {src}"
        yield f"mov {lane}0, v1.{lane}[{index}]"
        yield f"umov {gp}0, v1.{lane}[{index}]"
        if lane != "d":
            yield f"smov x0, v1.{lane}[{index}]"
        if lane in "bh":
            yield f"smov w0, v1.{lane}[{index}]"
        if lane in "hds":
            yield f"fmov v0.{shape}, #-1.875"
        if lane in "hs":
            for op in ("movi", "mvni", "orr", "bic"):
                yield f"{op} v0.{shape}, #0xac, lsl #8"
    yield "movi v0.4s, #0xa8, msl #16"
    yield "mvni v0.2s, #0x11, msl #8"
    yield "movi v0.16b, #0x55"
    yield "movi d0, #0xff00ff"
    yield "movi v0.2d, #0xff0000ff00ff0000"


def jit_fp_bits():
    for lane in "hsd":
        for op in ("fmov", "fabs", "fneg"):
            yield f"{op} {lane}1, {lane}1"
        for imm in ("-0.125", "1.0", "-31.0"):
            yield f"fmov {lane}31, #{imm}"
        for cond in ("eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
                     "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"):
            yield f"fcsel {lane}2, {lane}1, {lane}2, {cond}"
    for gp in ("w", "x"):
        yield f"fmov {gp}1, h1"
        yield f"fmov h1, {gp}1"
        yield f"fmov h1, {gp}zr"
    for shape in ("4h", "8h", "2s", "4s", "2d"):
        for op in ("fabs", "fneg"):
            yield f"{op} v1.{shape}, v1.{shape}"


def jit_fp_compare():
    for lane in "sd":
        for op in ("fccmp", "fccmpe"):
            for cond in ("eq", "ne", "cs", "hi", "lt", "le", "al", "nv"):
                yield f"{op} {lane}1, {lane}2, #15, {cond}"
    for shape in ("2s", "4s", "2d", "s", "d"):
        left, right = ((f"v1.{shape}", f"v2.{shape}") if len(shape) == 2 else
                       (f"{shape}1", f"{shape}2"))
        for op in ("fcmeq", "facgt", "facge", "fcmgt", "fcmge"):
            yield f"{op} {right}, {left}, {right}"
        for op in ("fcmeq", "fcmgt", "fcmge", "fcmlt", "fcmle"):
            yield f"{op} {left}, {left}, #0.0"


def vectors_fp():
    for shape in ("4h", "8h", "2s", "4s", "2d"):
        lane = shape[-1]
        for op in ("fadd", "fsub", "fmul", "fmulx", "fdiv", "fmla", "fmls",
                   "fabd", "frecps", "frsqrts", "fmax", "fmin", "fmaxnm", "fminnm",
                   "faddp", "fminp", "fmaxp", "fmaxnmp", "fminnmp", "fcmeq", "fcmge",
                   "fcmgt", "facgt", "facge"):
            yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}"
        index = {"h": 7, "s": 3, "d": 1}[lane]
        vec = 12 if lane == "h" else 19
        for op in ("fmul", "fmulx", "fmla", "fmls"):
            yield f"{op} v0.{shape}, v1.{shape}, v{vec}.{lane}[{index}]"
            yield f"{op} {lane}0, {lane}1, v{vec}.{lane}[{index}]"
        for op in ("fcmeq", "fcmge", "fcmgt", "fcmle", "fcmlt"):
            yield f"{op} v0.{shape}, v1.{shape}, #0"
        for op in ("fabs", "fneg", "fsqrt", "frecpe", "frsqrte", "frintm",
                   "frintn", "frintp", "frintz", "frintx", "frinti", "frinta",
                   "scvtf", "ucvtf", "fcvtzs", "fcvtzu", "fcvtns", "fcvtps", "fcvtms",
                   "fcvtas", "fcvtau", "fcvtnu", "fcvtpu", "fcvtmu"):
            yield f"{op} v0.{shape}, v1.{shape}"
        if shape in ("4h", "8h", "4s"):
            for op in ("fmaxv", "fminv", "fminnmv", "fmaxnmv"):
                yield f"{op} {lane}0, v1.{shape}"
    for lane in "hsd":
        for op in ("faddp", "fmaxp", "fminp", "fminnmp", "fmaxnmp"):
            yield f"{op} {lane}0, v1.2{lane}"
        for op in ("fabd", "fmulx", "frecps", "frsqrts", "fcmeq", "fcmge", "fcmgt", "facgt", "facge"):
            yield f"{op} {lane}0, {lane}1, {lane}2"


def floating():
    for fp, gp in (("s", "w"), ("d", "x")):
        for op in ("fadd", "fsub", "fmul", "fdiv"):
            yield f"{op} {fp}0, {fp}1, {fp}2"
        yield f"fmov {fp}0, {fp}1"
        yield f"fmov {gp}0, {fp}1"
        yield f"fmov {fp}0, {gp}1"
        yield f"fcmp {fp}1, {fp}2"
        yield f"scvtf {fp}0, {gp}1"
        yield f"fcvtzs {gp}0, {fp}1"


def extended():
    for r in ("w", "x"):
        for op in ("adc", "adcs", "sbc", "sbcs", "bic", "bics", "eon"):
            yield f"{op} {r}0, {r}1, {r}2"
        for op in ("ccmp", "ccmn"):
            for other in (f"{r}2", "#13"):
                yield f"{op} {r}1, {other}, #10, le"
        for op in ("add", "adds", "sub", "subs"):
            for ext in ("uxtb", "uxth", "uxtw", "sxtb", "sxth", "sxtw"):
                yield f"{op} {r}0, {r}1, w2, {ext} #2"
        yield f"extr {r}0, {r}1, {r}2, #13"
        yield f"bfm {r}0, {r}1, #3, #9"
        yield f"bfm {r}0, {r}1, #25, #10"
    for op in ("smull", "umull"):
        yield f"{op} x0, w1, w2"
    for op in ("smaddl", "umaddl", "smsubl", "umsubl"):
        yield f"{op} x0, w1, w2, x3"
    for op in ("smulh", "umulh"):
        yield f"{op} x0, x1, x2"


def vector_int():
    for shape in ("8b", "16b", "4h", "8h", "2s", "4s", "2d"):
        w = 8 << "bhsd".index(shape[-1])
        for op in ("zip1", "zip2", "uzp1", "uzp2", "trn1", "trn2", "addp",
                   "cmtst", "cmhi", "cmhs", "cmge", "sqadd", "sqsub", "uqadd", "uqsub"):
            yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}"
        for op in ("ushr", "sshr", "usra", "ssra", "srshr", "urshr", "srsra", "ursra", "sri"):
            yield f"{op} v0.{shape}, v1.{shape}, #3"
            yield f"{op} v0.{shape}, v1.{shape}, #{w}"
        for op in ("shl", "sli", "sqshl", "uqshl", "sqshlu"):
            yield f"{op} v0.{shape}, v1.{shape}, #3"
        if w != 8:
            for op in ("ucvtf", "scvtf", "fcvtzs", "fcvtzu"):
                yield f"{op} v0.{shape}, v1.{shape}, #7"
                yield f"{op} v0.{shape}, v1.{shape}, #{w}"
        if w == 64:
            continue
        for op in ("shadd", "uhadd", "srhadd", "urhadd", "shsub", "uhsub", "smax", "umax",
                   "smin", "umin", "smaxp", "sminp", "umaxp", "uminp", "saba", "uaba",
                   "sabd", "uabd", "mla", "mls"):
            yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}"
        if w != 8:
            for op in ("sqdmulh", "sqrdmulh"):
                yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}"
        else:
            yield f"pmul v0.{shape}, v1.{shape}, v2.{shape}"
    for length in (8, 16):
        yield f"ext v0.{length}b, v1.{length}b, v2.{length}b, #{length - 1}"
        for op in ("tbl", "tbx"):
            for n in range(1, 5):
                regs = ", ".join(f"v{i % 32}.16b" for i in range(31, 31+n))
                yield f"{op} v0.{length}b, {{{regs}}}, v4.{length}b"
    for suffix, lanes in (("", ("8b", "4h", "2s")), ("2", ("16b", "8h", "4s"))):
        for src, dst in zip(lanes, ("8h", "4s", "2d")):
            for op in ("saddl", "uaddl", "ssubl", "usubl", "sabal", "uabal", "sabdl",
                       "uabdl", "smull", "umull", "smlal", "umlal", "smlsl", "umlsl"):
                yield f"{op}{suffix} v0.{dst}, v1.{src}, v2.{src}"
            for op in ("saddw", "uaddw", "ssubw", "usubw"):
                yield f"{op}{suffix} v0.{dst}, v1.{dst}, v2.{src}"
            for op in ("sshll", "ushll"):
                yield f"{op}{suffix} v0.{dst}, v1.{src}, #5"
            for op in ("addhn", "raddhn", "subhn", "rsubhn"):
                yield f"{op}{suffix} v0.{src}, v1.{dst}, v2.{dst}"
            if src[-1] != "b":
                for op in ("sqdmull", "sqdmlal", "sqdmlsl"):
                    yield f"{op}{suffix} v0.{dst}, v1.{src}, v2.{src}"
            else:
                yield f"pmull{suffix} v0.{dst}, v1.{src}, v2.{src}"
    for lane in "hsd":
        for op in ("ucvtf", "scvtf"):
            for reg in ("w", "x", lane):
                yield f"{op} {lane}0, {reg}1, #11"
        for op in ("fcvtzu", "fcvtzs"):
            for reg in ("w", "x", lane):
                yield f"{op} {reg}0, {lane}1, #11"
    yield "pmull v0.1q, v1.1d, v2.1d"
    yield "pmull2 v0.1q, v1.2d, v2.2d"


def scalar_fp():
    for lane in "hsd":
        for op in ("fadd", "fsub", "fmul", "fdiv", "fnmul", "fmin", "fmax", "fminnm", "fmaxnm"):
            yield f"{op} {lane}0, {lane}1, {lane}2"
        for op in ("fmadd", "fmsub", "fnmadd", "fnmsub"):
            yield f"{op} {lane}0, {lane}1, {lane}2, {lane}3"
            yield f"{op} {lane}1, {lane}1, {lane}1, {lane}2"
        for op in ("fabs", "fsqrt", "fneg", "frintm", "frinta", "frintn", "frintp", "frintx", "frinti", "frintz"):
            yield f"{op} {lane}0, {lane}1"
        for suffix in ("", "e"):
            yield f"fcmp{suffix} {lane}1, {lane}2"
            yield f"fcmp{suffix} {lane}1, #0.0"
            yield f"fccmp{suffix} {lane}1, {lane}2, #9, hi"
        for target in "hsd":
            if target != lane:
                yield f"fcvt {target}0, {lane}1"
        yield f"fcsel {lane}0, {lane}1, {lane}2, le"
        yield f"fmov {lane}0, #-2.125"
        for typ in ("w", "x"):
            yield f"scvtf {lane}0, {typ}1"
            yield f"ucvtf {lane}0, {typ}1"
            for mode in "azmnp":
                for sign in "us":
                    yield f"fcvt{mode}{sign} {typ}0, {lane}1"


def structures():
    # Start at v31 so multi-register lists exercise wrap and overlap.
    def regs(n, shape):
        return "{" + ", ".join(f"v{(31 + k) % 32}.{shape}" for k in range(n)) + "}"

    def addresses(size):
        return ("[x20]", f"[sp], #{size}", "[x20], x21")

    for n in range(1, 5):
        for lane in "bhsd":
            elem = 1 << "bhsd".index(lane)
            for size in (8, 16):
                shape = f"{size // elem}{lane}"
                for addr in addresses(n * elem):
                    yield f"ld{n}r {regs(n, shape)}, {addr}"
                for addr in addresses(n * size):
                    for op in ("ld", "st"):
                        yield f"{op}1 {regs(n, shape)}, {addr}"
                        if n > 1 and shape != "1d":
                            yield f"{op}{n} {regs(n, shape)}, {addr}"
            for index in sorted({0, 8 // elem - 1, 16 // elem - 1}):
                for addr in addresses(n * elem):
                    for op in ("ld", "st"):
                        yield f"{op}{n} {regs(n, lane)}[{index}], {addr}"


def unary_int():
    for shape in ("8b", "16b", "4h", "8h", "2s", "4s", "2d"):
        elem = shape[-1]
        size = "bhsd".index(elem)
        for op in ("suqadd", "usqadd", "sqabs", "sqneg", "abs", "neg",
                   "cmgt", "cmge", "cmeq", "cmle", "cmlt"):
            zero = ", #0" if op.startswith("cm") else ""
            yield f"{op} v0.{shape}, v1.{shape}{zero}"
            if int(shape[:-1]) << size == 16:
                if op.startswith(("sq", "suq", "usq")) or elem == "d":
                    yield f"{op} {elem}0, {elem}1{zero}"
        if elem == "d":
            continue
        wide = f"{int(shape[:-1]) // 2}{'hsd'[size]}"
        for op in ("saddlp", "uaddlp", "sadalp", "uadalp"):
            yield f"{op} v1.{wide}, v1.{shape}"
        for op in ("cls", "clz", "rev64"):
            yield f"{op} v0.{shape}, v1.{shape}"
        if elem != "s":
            yield f"rev32 v0.{shape}, v1.{shape}"
        else:
            for op in ("urecpe", "ursqrte"):
                yield f"{op} v0.{shape}, v1.{shape}"
        if elem == "b":
            for op in ("cnt", "mvn", "rbit", "rev16"):
                yield f"{op} v0.{shape}, v1.{shape}"
        if shape != "2s":
            for op in ("saddlv", "uaddlv"):
                yield f"{op} {wide[-1]}0, v1.{shape}"
            for op in ("smaxv", "umaxv", "sminv", "uminv", "addv"):
                yield f"{op} {elem}0, v1.{shape}"
    yield "addp d1, v1.2d"
    for size, (small, large, wide) in enumerate((("8b", "16b", "8h"), ("4h", "8h", "4s"),
                                                ("2s", "4s", "2d"))):
        for suffix, shape in (("", small), ("2", large)):
            for op in ("xtn", "sqxtn", "uqxtn", "sqxtun"):
                yield f"{op}{suffix} v1.{shape}, v1.{wide}"
            yield f"shll{suffix} v1.{wide}, v1.{shape}, #{8 << size}"
        for op in ("sqxtn", "uqxtn", "sqxtun"):
            yield f"{op} {small[-1]}0, {wide[-1]}1"


def indexed():
    for size, lane in enumerate("hs", 1):
        n = 8 >> size
        index = n * 2 - 1
        reg = 13 if lane == "h" else 29
        wide = f"{n}{'sd'[size - 1]}"
        last = f"v{reg}.{lane}[{index}]"
        for suffix, shape in (("", f"{n}{lane}"), ("2", f"{2*n}{lane}")):
            for op in ("mul", "mla", "mls", "sqdmulh", "sqrdmulh", "sqrdmlah", "sqrdmlsh"):
                yield f"{op} v0.{shape}, v1.{shape}, {last}"
                yield f"{op} v0.{shape}, v1.{shape}, v0.{lane}[0]"
                if op.startswith("sqrdml"):
                    yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}"
            for op in ("smull", "umull", "smlal", "umlal", "smlsl", "umlsl",
                       "sqdmull", "sqdmlal", "sqdmlsl"):
                yield f"{op}{suffix} v0.{wide}, v1.{shape}, {last}"
                yield f"{op}{suffix} v0.{wide}, v1.{shape}, v0.{lane}[0]"
        for op in ("sqdmulh", "sqrdmulh", "sqrdmlah", "sqrdmlsh"):
            yield f"{op} {lane}0, {lane}1, {last}"
            yield f"{op} {lane}0, {lane}1, {lane}2"
        for op in ("sqdmull", "sqdmlal", "sqdmlsl"):
            yield f"{op} {wide[-1]}0, {lane}1, {last}"
            yield f"{op} {wide[-1]}0, {lane}1, {lane}2"
    for n in (2, 4):
        for op in ("sdot", "udot", "usdot", "sudot"):
            if op != "sudot":
                yield f"{op} v0.{n}s, v1.{4*n}b, v2.{4*n}b"
            for lane in range(4):
                yield f"{op} v0.{n}s, v1.{4*n}b, v29.4b[{lane}]"
    for op in ("smmla", "ummla", "usmmla"):
        yield f"{op} v0.4s, v1.16b, v2.16b"
        yield f"{op} v1.4s, v1.16b, v1.16b"


def fp_extra():
    for dst, upper, src in (("4h", "8h", "4s"), ("2s", "4s", "2d")):
        for suffix, shape in (("", dst), ("2", upper)):
            yield f"fcvtl{suffix} v1.{src}, v1.{shape}"
            yield f"fcvtn{suffix} v1.{shape}, v1.{src}"
            if dst == "2s":
                yield f"fcvtxn{suffix} v1.{shape}, v1.{src}"
            else:
                yield f"bfcvtn{suffix} v1.{shape}, v1.{src}"
    for op in ("frint32x", "frint32z", "frint64x", "frint64z"):
        for lane in "sd":
            yield f"{op} {lane}0, {lane}1"
        for shape in ("2s", "4s", "2d"):
            yield f"{op} v0.{shape}, v1.{shape}"
    for lane in "hsd":
        yield f"frecpx {lane}0, {lane}1"
        for op in ("frecpe", "frsqrte", "scvtf", "ucvtf", "fcvtau", "fcvtas",
                   "fcvtpu", "fcvtps", "fcvtmu", "fcvtms", "fcvtzu", "fcvtzs",
                   "fcvtnu", "fcvtns"):
            yield f"{op} {lane}0, {lane}1"
        for op in ("fcmeq", "fcmge", "fcmgt", "fcmle", "fcmlt"):
            yield f"{op} {lane}0, {lane}1, #0.0"
    for reg in "wx":
        yield f"fmov {reg}0, h1"
        yield f"fmov h0, {reg}1"
    yield "fmov x0, v1.d[1]"
    yield "fmov v0.d[1], x1"
    yield "fcvtxn s0, d1"
    yield "bfcvt h0, s1"
    yield "fjcvtzs w0, d1"


def fp_complex():
    for shape in ("4h", "8h", "2s", "4s", "2d"):
        lane = shape[-1]
        for op in ("fcmla", "fcadd"):
            for rot in ((0, 90, 180, 270) if op == "fcmla" else (90, 270)):
                yield f"{op} v0.{shape}, v1.{shape}, v2.{shape}, #{rot}"
                yield f"{op} v1.{shape}, v1.{shape}, v1.{shape}, #{rot}"
                if op == "fcmla" and shape in ("4h", "8h", "4s"):
                    for index in (0, int(shape[:-1]) // 2 - 1):
                        yield f"fcmla v0.{shape}, v1.{shape}, v19.{lane}[{index}], #{rot}"
    for n in (2, 4):
        for op in ("fmlal", "fmlsl", "fmlal2", "fmlsl2"):
            for product in (f"v2.{n}h", "v0.h[0]", "v15.h[7]"):
                yield f"{op} v0.{n}s, v1.{n}h, {product}"


def integer_ext():
    for suffix, reg in (("b", "w"), ("h", "w"), ("w", "w"), ("x", "x")):
        for op in ("crc32", "crc32c"):
            yield f"{op}{suffix} w0, w1, {reg}2"
            yield f"{op}{suffix} w1, w1, {reg}1"
    for rot in (0, 1, 31, 63):
        for mask in (0, 1, 5, 10, 15):
            yield f"rmif x1, #{rot}, #{mask}"
    for op in ("setf8", "setf16"):
        yield f"{op} w1"
    yield "cfinv"
    yield "axflag"
    yield "xaflag"
    yield "mrs x1, nzcv"
    yield "msr nzcv, x1"
    yield "mrs x1, cntfrq_el0"
    yield "rmif xzr, #63, #15"
    yield "setf16 wzr"
    yield "msr nzcv, xzr"
    for op in ("ssbb", "pssbb", "sb", "esb", "csdb", "dgh", "yield", "sev", "sevl"):
        yield op


def cssc():
    for reg in "wx":
        for op in ("ctz", "cnt", "abs"):
            yield f"{op} {reg}0, {reg}1"
            yield f"{op} {reg}5, {reg}zr"
            yield f"{op} {reg}1, {reg}1"
        for op in ("smax", "smin", "umax", "umin"):
            yield f"{op} {reg}0, {reg}1, {reg}2"
            yield f"{op} {reg}1, {reg}zr, {reg}1"
            for imm in ((-128, 0, 127) if op[0] == "s" else (0, 1, 255)):
                yield f"{op} {reg}0, {reg}1, #{imm}"


def rcpc():
    for suffix, reg in (("b", "w"), ("h", "w"), ("", "w"), ("", "x")):
        for op in ("ldlar", "stllr"):
            yield f"{op}{suffix} {reg}1, [x20]"
        for op in ("ldapur", "stlur"):
            for addr in ("[x20, #-256]", "[sp, #24]"):
                yield f"{op}{suffix} {reg}1, {addr}"
        for op in ("stxr", "stlxr"):
            yield f"{op}{suffix} w0, {reg}1, [x20]"
        for op in ("stadd", "stclr", "steor", "stset", "stsmax", "stsmin", "stumax", "stumin"):
            for order in ("", "l"):
                yield f"{op}{order}{suffix} {reg}1, [x20]"
    for reg in "wx":
        for suffix in ("b", "h", "w"):
            if reg == "x" or suffix != "w":
                for addr in ("[x20, #-256]", "[sp, #24]"):
                    yield f"ldapurs{suffix} {reg}1, {addr}"
        for op in ("stxp", "stlxp"):
            yield f"{op} w0, {reg}1, {reg}2, [x20]"


def rcpc3():
    for reg, size in (("w", 4), ("x", 8)):
        yield f"stlr {reg}0, [x20, #-{size}]!"
        yield f"ldapr {reg}0, [x20], #{size}"
        for op in ("stilp", "ldiapp"):
            yield f"{op} {reg}0, {reg}1, [x20]"
            addr = f"[x20], #{2*size}" if op == "ldiapp" else f"[x20, #-{2*size}]!"
            yield f"{op} {reg}0, {reg}1, {addr}"
    for reg in "bhsdq":
        for op in ("stlur", "ldapur"):
            for offset in (-256, 0, 240):
                yield f"{op} {reg}0, [x20, #{offset}]"
    for op in ("stl1", "ldap1"):
        for lane in (0, 1):
            yield f"{op} {{v0.d}}[{lane}], [x20]"


def lse128():
    for op in ("ldclrp", "ldsetp", "swpp"):
        for order in ("", "a", "l", "al"):
            yield f"{op}{order} x0, x1, [x20]"


def cache_line():
    # QEMU's max CPU advertises 512-byte lines. The Cortex-A76 advertises
    # the same 64-byte zeroing block as Blood.
    yield "mrs x1, dczid_el0"
    yield "dc zva, x20"


def mops():
    for phase in "pme":
        for op in ("cpyf", "cpy"):
            for access in ("", "wt", "rt", "t"):
                for hint in ("", "wn", "rn", "n"):
                    yield f"{op}{phase}{access}{hint} [x0]!, [x1]!, x2!"
        for hints in ("", "t", "n", "tn"):
            for value in ("x1", "xzr"):
                yield f"set{phase}{hints} [x0]!, x2!, {value}"


def bfloat():
    for n in (2, 4):
        for other in (f"v2.{n * 2}h", "v0.2h[0]", "v30.2h[3]"):
            yield f"bfdot v0.{n}s, v1.{n * 2}h, {other}"
    yield "bfmmla v0.4s, v1.8h, v2.8h"
    yield "bfmmla v1.4s, v1.8h, v1.8h"
    for op in ("bfmlalb", "bfmlalt"):
        for other in ("v2.8h", "v0.h[0]", "v15.h[7]"):
            yield f"{op} v0.4s, v1.8h, {other}"


def crypto():
    for d, n, m, a in ((0, 1, 2, 3), (1, 1, 2, 1), (2, 1, 2, 3), (31, 31, 31, 31)):
        for op in ("aese", "aesd", "aesmc", "aesimc"):
            yield f"{op} v{d}.16b, v{n}.16b"
        for op in ("sha1c", "sha1p", "sha1m"):
            yield f"{op} q{d}, s{n}, v{m}.4s"
        yield f"sha1h s{d}, s{n}"
        for op in ("sha1su0", "sha256su1"):
            yield f"{op} v{d}.4s, v{n}.4s, v{m}.4s"
        for op in ("sha1su1", "sha256su0"):
            yield f"{op} v{d}.4s, v{n}.4s"
        for bits, shape in ((256, "4s"), (512, "2d")):
            for suffix in ("h", "h2"):
                yield f"sha{bits}{suffix} q{d}, q{n}, v{m}.{shape}"
        yield f"sha512su0 v{d}.2d, v{n}.2d"
        for op in ("sha512su1", "rax1"):
            yield f"{op} v{d}.2d, v{n}.2d, v{m}.2d"
        for count in (0, 1, 13, 63):
            yield f"xar v{d}.2d, v{n}.2d, v{m}.2d, #{count}"
        for op in ("eor3", "bcax"):
            yield f"{op} v{d}.16b, v{n}.16b, v{m}.16b, v{a}.16b"


def sm():
    for d, n, m, a in ((0, 1, 2, 3), (2, 2, 2, 2), (30, 31, 30, 29)):
        yield f"sm3ss1 v{d}.4s, v{n}.4s, v{m}.4s, v{a}.4s"
        for op in ("sm3tt1a", "sm3tt1b", "sm3tt2a", "sm3tt2b"):
            for lane in range(4):
                yield f"{op} v{d}.4s, v{n}.4s, v{m}.s[{lane}]"
        for op in ("sm3partw1", "sm3partw2", "sm4ekey"):
            yield f"{op} v{d}.4s, v{n}.4s, v{m}.4s"
        yield f"sm4e v{d}.4s, v{n}.4s"


def scalar_int():
    for lane in "bhsd":
        bits = 8 << "bhsd".index(lane)
        for op in ("sqadd", "uqadd", "sqsub", "uqsub", "sqshl", "uqshl", "sqrshl", "uqrshl"):
            yield f"{op} {lane}0, {lane}1, {lane}2"
        for op in ("sqshl", "uqshl", "sqshlu"):
            for amount in (0, bits - 1):
                yield f"{op} {lane}0, {lane}1, #{amount}"
        if lane != "d":
            wide = "hsd"["bhs".index(lane)]
            for op in ("sqshrn", "uqshrn", "sqshrun", "sqrshrn", "uqrshrn", "sqrshrun"):
                for amount in (1, bits):
                    yield f"{op} {lane}0, {wide}1, #{amount}"
    for op in ("add", "sub", "cmeq", "cmgt", "cmge", "cmhi", "cmhs", "cmtst"):
        yield f"{op} d0, d1, d2"
    for op in ("sshr", "ushr", "ssra", "usra", "srshr", "urshr", "srsra", "ursra", "sri"):
        for amount in (1, 32, 64):
            yield f"{op} d0, d1, #{amount}"
    for op in ("shl", "sli"):
        for amount in (0, 31, 63):
            yield f"{op} d0, d1, #{amount}"


def control():
    # Each 16-byte oracle slot has independently observed exits at -4,
    # +4 and +8. Compare both outcomes, all NZCV combinations and LR.
    for target in (".-4", ".+8"):
        for op in ("b", "bl"):
            yield f"{op} {target}"
        for op in ("b", "bc"):
            for cond in ("eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
                         "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"):
                yield f"{op}.{cond} {target}"
        for reg in ("w1", "x1", "wzr", "xzr"):
            for op in ("cbz", "cbnz"):
                yield f"{op} {reg}, {target}"
        for bit in range(64):
            reg = "w1" if bit < 32 else "x1"
            for op in ("tbz", "tbnz"):
                yield f"{op} {reg}, #{bit}, {target}"
    for op in ("br", "blr", "ret"):
        for reg in ("x1", "x30"):
            yield f"{op} {reg}"
    for word in (0x90000000, 0xb0000000, 0xf0ffffe0, 0x90800000, 0xf07fffe0):
        yield f".inst 0x{word:08x} // adrp x0, PC-relative page"


def boundaries():
    for r, bits in (("w", 32), ("x", 64)):
        for op in ("add", "sub", "adds", "subs", "ands", "bics", "orr", "orn", "bic", "eon"):
            for kind in ("asr", "lsl", "lsr"):
                yield f"{op} {r}1, {r}2, {r}1, {kind} #{bits - 1}"
            if op not in ("add", "sub", "adds", "subs"):
                yield f"{op} {r}1, {r}2, {r}1, ror #{bits - 1}"
        for op in ("sbfm", "ubfm", "bfm"):
            for first, last in ((0, bits - 1), (bits - 1, 0), (bits - 1, bits - 1), (0, 0)):
                yield f"{op} {r}1, {r}1, #{first}, #{last}"
        for op in ("sdiv", "udiv", "rorv"):
            yield f"{op} {r}1, {r}1, {r}2"
            yield f"{op} {r}1, {r}1, {r}zr"
        yield f"extr {r}1, {r}1, {r}2, #0"
        yield f"extr {r}1, {r}1, {r}2, #{bits - 1}"
    yield "mrs x0, fpcr"
    yield "mrs x0, fpsr"
    yield "msr fpcr, x24"
    yield "msr fpsr, x25"
    yield "adr x0, .+7"
    yield "adr x0, .-5"
    yield "ldr s0, ."
    yield "ldr w0, ."
    yield "ldrsw x0, ."
    yield "prfm pldl1keep, ."
    yield "prfm pldl1strm, [x20, x21]"
    yield "prfum pstl3keep, [x20, #-8]"
    for op in ("ldtr", "sttr"):
        for fmt in ("b w0", "h w0", " w0", " x0"):
            yield f"{op}{fmt}, [x20, #-16]"
    for fmt in ("sb w0", "sh w0", "sb x0", "sh x0", "sw x0"):
        yield f"ldtr{fmt}, [x20, #8]"


def assemble(lines):
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        source = ".text\n" + "\n".join(lines) + "\n"
        march = "armv8.5-a+cssc+fp16+fp16fml+crypto+dotprod+rdm+i8mm+bf16+sha3+sm4+rcpc3+lse128+mops+hbc"
        subprocess.run(["clang", "--target=aarch64-linux-gnu", "-march=" + march,
                        "-x", "assembler", "-c", "-", "-o", tmp / "arm.o"],
                       input=source.encode(), check=True)
        subprocess.run(["llvm-objcopy", "-O", "binary", "--only-section=.text",
                        tmp / "arm.o", tmp / "arm.bin"], check=True)
        raw = (tmp / "arm.bin").read_bytes()
        return struct.unpack(f"<{len(lines)}I", raw)


def compare_qemu(words, data, env, cpu="max"):
    # .cases is linked at the same addresses as the Blood instruction array.
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        src = (ROOT / "tests/guest/oracle.S").read_text()
        if len(words) * 16 > 0x70000:
            raise ValueError("case section would overlap the oracle text")
        src += "".join(f"    b backward\n    .inst 0x{word:08x}\n    b collect\n    b forward\n"
                       for word in words)
        subprocess.run(["clang", "--target=aarch64-linux-gnu", "-x", "assembler", "-c",
                        "-", "-o", tmp / "ref.o"], input=src.encode(), check=True)
        subprocess.run(["ld.lld", "-static", "-m", "aarch64elf", "-Tdata=0x200000",
                        "-Ttext=0x80000", "--section-start=.cases=0x10000", tmp / "ref.o",
                        "-o", tmp / "ref"], check=True)
        with subprocess.Popen(["qemu-aarch64", "-cpu", cpu, tmp / "ref"],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as ref:
            fds = (ref.stdin.fileno(), ref.stdout.fileno())
            try:
                result = subprocess.run([ROOT / "target/differential", *map(str, fds)],
                                        input=data.encode(), pass_fds=fds, env=env,
                                        timeout=max(180, len(words) * int(env["BX_ISA_SAMPLES"]) // 1000))
            finally:
                ref.stdin.close()
                ref.stdout.close()
                if ref.wait(timeout=10):
                    raise RuntimeError("QEMU reference program failed")
            return result.returncode


def main():
    groups = (scalar_fp, vector_int, jit_vectors, integer, memory, addressing, atomics, simd, shifts,
              floating, extended, copies, vectors_fp, structures, unary_int, indexed, fp_extra,
              fp_complex, integer_ext, cssc, rcpc, rcpc3, lse128, mops, bfloat, crypto, sm, scalar_int,
              boundaries, control, jit_fp_bits, jit_fp_compare, cache_line)
    parser = argparse.ArgumentParser()
    parser.add_argument("group", nargs="*")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--require-jit", action="store_true",
                        help="fail if the engine cannot compile a case or uses the interpreter as fallback")
    parser.add_argument("--oracle", choices=("qemu", "unicorn", "interp"), default="qemu",
                        help="interp checks native code against Blood for extensions absent in the external engines")
    parser.add_argument("--flags", choices=("off", "interp", "both"), default="both",
                        help="compare FPCR and cumulative FPSR flags via the vCPU interface")
    parser.add_argument("--fpcr", type=lambda s: int(s, 0), default=0)
    parser.add_argument("--fpsr", type=lambda s: int(s, 0), default=0)
    parser.add_argument("--seed", type=lambda s: int(s, 0), default=0x96DD720F9BCB419B)
    parser.add_argument("--samples", type=int, default=16)
    args = parser.parse_args()
    if not 1 <= args.samples <= 65536 or not 0 < args.seed < 1 << 64:
        parser.error("expected 1..65536 samples and a nonzero 64-bit seed")
    if args.fpcr & ~0x07c80000 or args.fpsr & ~0xf800009f:
        parser.error("unsupported control or status bits")
    env = dict(os.environ, BX_ISA_INTERP=str(int(args.oracle == "interp")),
               BX_ISA_REQUIRE_JIT=str(int(args.require_jit)), BX_ISA_SEED=str(args.seed), BX_ISA_SAMPLES=str(args.samples),
               BX_ISA_FPCR=str(args.fpcr), BX_ISA_FPSR=str(args.fpsr),
               BX_ISA_FLAGS=str(("off", "interp", "both").index(args.flags)))
    for name in args.group:
        if name not in [group.__name__ for group in groups]:
            parser.error("unknown test group " + name)
    # QEMU user 10.0 does not expose CSSC, LRCPC3 or LSE128. Their unit
    # tests run in Blood. Keep assembly selectable for newer oracles.
    selected = [group for group in groups
                if (not args.group and group not in (cssc, rcpc3, lse128)) or group.__name__ in args.group]
    if args.oracle == "qemu" and not args.list and cache_line in selected:
        selected.remove(cache_line)
        cache = list(cache_line())
        words = assemble(cache)
        data = "".join(f"{word:08x} {line}\n" for word, line in zip(words, cache))
        rc = compare_qemu(words, data, env, "cortex-a76")
        if rc or not selected:
            return rc
    lines = [line for group in selected for line in group()]
    words = assemble(lines)
    data = "".join(f"{word:08x} {line}\n" for word, line in zip(words, lines))
    if args.list:
        print(data, end="")
        return 0
    if args.oracle == "qemu":
        return compare_qemu(words, data, env)
    return subprocess.run([ROOT / "target/differential"], input=data.encode(), env=env).returncode


if __name__ == "__main__":
    raise SystemExit(main())
