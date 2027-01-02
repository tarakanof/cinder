"""Turns the ESP32-S3 code of an ELF into C that runs on the host and counts instructions and modelled cycles per function (docs/workflow.md, Drawing cost)."""
import re
import struct
import subprocess
import sys

FP_LAT, LOAD_LAT, MUL_LAT, TAKEN, CALL = 4, 2, 2, 2, 3
INTRINSIC = {"__divsf3": ("F(R[b + callinc + 2]) / F(R[b + callinc + 3])", 30, 45), "__ieee754_sqrtf": ("sqrtf(F(R[b + callinc + 2]))", 30, 50)}


def load(elf):
    raw = open(elf, "rb").read()
    phoff, phnum = struct.unpack_from("<I", raw, 28)[0], struct.unpack_from("<H", raw, 44)[0]
    seg = []
    for i in range(phnum):
        kind, off, va, _, fsz, msz, _, _ = struct.unpack_from("<8I", raw, phoff + 32 * i)
        if kind == 1:
            seg.append((va, raw[off:off + fsz], msz))
    return seg


def word(seg, va):
    for at, data, _ in seg:
        if at <= va <= at + len(data) - 4:
            return struct.unpack_from("<I", data, va - at)[0]
    raise SystemExit("s3_to_c: no data at %x" % va)


def main(elf, objdump, out):
    text = subprocess.run([objdump, "-d", elf], capture_output=True, text=True, check=True).stdout
    fns, code, cur, taken_names = [], [], None, set()
    for line in text.splitlines():
        m = re.match(r"^([0-9a-f]+) <(.+)>:$", line)
        if m:
            cur = m[2] if m[2] not in taken_names else "%s@%s" % (m[2], m[1])
            taken_names.add(cur)
            fns.append((int(m[1], 16), cur))
            continue
        m = re.match(r"^\s*([0-9a-f]+):\t([0-9a-f]+)\s*\t(\S+)\s*(.*)$", line)
        if m:
            code.append((int(m[1], 16), len(m[2].strip()) // 2, m[3], m[4], cur))
    addr = {c[0] for c in code}
    names = dict((n, a) for a, n in fns)
    leaders = {a for a, _ in fns}
    ends = {}
    def tgt(s):
        return int(re.match(r"([0-9a-f]+)", s.strip())[1], 16)
    for a, n, op, args, f in code:
        ops = args.split(",")
        if op.startswith(("call", "retw", "j", "b", "loop")) and not op.startswith(".b"):
            leaders.add(a + n)
        if op.startswith(("b", "loop", "call")) or op == "j":
            if not op.startswith("callx") and re.search(r"[0-9a-f]{8}", ops[-1]):
                t = tgt(ops[-1])
                leaders.add(t)
                if op.startswith("loop"):
                    ends[t] = a + n
    seg = load(elf)
    begin, literal = None, {}
    for a, n, op, args, f in code:
        ops = [x.strip() for x in args.split(",")]
        if op.startswith("loop"):
            begin = tgt(ops[-1])
        elif op == "l32r":
            literal[ops[0]] = word(seg, tgt(ops[1]))
        elif op == "wsr.lend":
            end = literal.get(ops[0])
            if begin is not None and end in addr:
                ends[end] = begin
                leaders.add(end)
    idx = {n: i for i, (_, n) in enumerate(fns)}
    o = []
    o.append("static const char *FN[] = {%s};\n#define NFN %d\nuint64_t ins[NFN], cyc[NFN];" % (",".join('"%s"' % n for _, n in fns), len(fns)))
    o.append("""static void known_end(uint32_t a)
{
    static const uint32_t END[] = {%s};
    for (unsigned i = 0; i < sizeof END / sizeof *END; i++) if (END[i] == a) return;
    if (a) printf("a loop ends at %%x, which was not translated\\n", a), exit(1);
}""" % ",".join("0x%xu" % e for e in sorted(ends) or [0]))
    o.append("static void load(void) {")
    for i, (va, d, _) in enumerate(seg):
        o.append("  { static const uint8_t d[] = {%s}; memcpy(MEM(0x%xu), d, sizeof d); }" % (",".join(map(str, d)) or "0", va))
    o.append("}")
    span = {n: (a, (fns[i + 1][0] if i + 1 < len(fns) else code[-1][0] + 1)) for i, (a, n) in enumerate(fns)}
    opened = None
    ready, now, acc = {}, 0, [0, 0]
    def flush(f):
        if acc[0]:
            o.append("  ins[%d] += %d; cyc[%d] += %d;" % (idx[f], acc[0], idx[f], acc[1]))
        acc[0] = acc[1] = 0
    for a, n, op, args, f in code:
        if f != opened:
            if opened:
                flush(opened)
                o.append("  pc = 0x%xu; break;\n }\n}" % a)
            o.append("static uint32_t fn_%d(uint32_t pc) {\n for (;;) switch (pc) {\n default: return pc;" % idx[f])
            opened = f
        if a in leaders:
            flush(f)
            ready.clear()
            now = 0
            o.append(" case 0x%xu: L%x:;" % (a, a))
        if a == names[f] and f in INTRINSIC:
            value, count, cycles = INTRINSIC[f]
            o.append("  ins[%d] += %d; cyc[%d] += %d; pc = R[b + callinc]; R[b + callinc + 2] = U(%s); pc = (pc & 0x3fffffff) | 0x40000000; break;" %
                     (idx[f], count, idx[f], cycles, value))
        p = [x.strip() for x in args.split(",")] if args else []
        base = op[:-2] if op.endswith(".n") else op
        def r(i):
            s = p[i]
            if re.fullmatch(r"a\d+", s): return "A(%s)" % s[1:]
            if re.fullmatch(r"f\d+", s): return "f[%s]" % s[1:]
            if re.fullmatch(r"b\d+", s): return "B[%s]" % s[1:]
            return "(%s)" % int(s.split()[0], 0)
        go = lambda t: "goto L%x;" % t if span[f][0] <= t < span[f][1] else "{ pc = 0x%xu; break; }" % t
        s, taken, jump, lat, dst = None, 0, None, 1, None
        is_store = base in ("s32i", "s16i", "s8i", "ssi")
        srcs = [x for x in p if re.fullmatch(r"[afb]\d+", x)]
        if srcs and not is_store and not base.startswith(("b", "loop", "ss")): dst = srcs[0]
        BR = {"beqz": "!x", "bnez": "x", "bltz": "(int32_t)x < 0", "bgez": "(int32_t)x >= 0"}
        BC = {"beq": "x == y", "bne": "x != y", "blt": "(int32_t)x < (int32_t)y", "bge": "(int32_t)x >= (int32_t)y", "bltu": "x < y", "bgeu": "x >= y",
              "ball": "!(~x & y)", "bnall": "(~x & y)", "bany": "x & y", "bnone": "!(x & y)"}
        TRI = {"add": "x + y", "sub": "x - y", "addx2": "x * 2 + y", "addx4": "x * 4 + y", "addx8": "x * 8 + y", "subx2": "x * 2 - y", "subx4": "x * 4 - y", "subx8": "x * 8 - y",
               "or": "x | y", "and": "x & y", "xor": "x ^ y",
               "addi": "x + y", "addmi": "x + y", "slli": "x << y", "srli": "x >> y", "srai": "(int32_t)x >> y", "mull": "x * y", "mul16u": "(x & 65535) * (y & 65535)",
               "mul16s": "(int16_t)x * (int16_t)y", "muluh": "(uint64_t)x * y >> 32", "mulsh": "(int64_t)(int32_t)x * (int32_t)y >> 32",
               "min": "(int32_t)x < (int32_t)y ? x : y", "max": "(int32_t)x > (int32_t)y ? x : y", "minu": "x < y ? x : y", "maxu": "x > y ? x : y",
               "salt": "(int32_t)x < (int32_t)y", "saltu": "x < y", "src": "(((uint64_t)x << 32 | y) >> sar)", "sext": "(int32_t)(x << (31 - y)) >> (31 - y)",
               "quou": "x / y", "remu": "x % y", "quos": "(int32_t)x / (int32_t)y", "rems": "(int32_t)x % (int32_t)y"}
        TWO = {"mov": "x", "movsp": "x", "neg": "-x", "abs": "(int32_t)x < 0 ? -x : x", "sll": "(uint64_t)x << (32 - sar)", "srl": "(uint64_t)x >> sar", "sra": "(int64_t)(int32_t)x >> sar", "nsau": "x ? __builtin_clz(x) : 32"}
        FT = {"add.s": "x + y", "sub.s": "x - y", "mul.s": "x * y"}
        FC = {"olt.s": "x < y", "ole.s": "x <= y", "oeq.s": "x == y", "un.s": "x != x || y != y", "ult.s": "!(x >= y)", "ule.s": "!(x > y)", "ueq.s": "!(x < y || x > y)"}
        CM = {"moveqz": "!x", "movnez": "x", "movltz": "(int32_t)x < 0", "movgez": "(int32_t)x >= 0", "movt": "x", "movf": "!x"}
        if op in FT: s, lat = "{ float x = %s, y = %s; %s = %s; }" % (r(1), r(2), r(0), FT[op]), FP_LAT
        elif op in FC: s, lat = "{ float x = %s, y = %s; %s = %s; }" % (r(1), r(2), r(0), FC[op]), 2
        elif op == "madd.s": s, lat = "%s = fmaf(%s, %s, %s);" % (r(0), r(1), r(2), r(0)), FP_LAT
        elif op == "msub.s": s, lat = "%s = fmaf(-%s, %s, %s);" % (r(0), r(1), r(2), r(0)), FP_LAT
        elif op == "mov.s": s = "%s = %s;" % (r(0), r(1))
        elif op == "abs.s": s = "%s = fabsf(%s);" % (r(0), r(1))
        elif op == "neg.s": s = "%s = -%s;" % (r(0), r(1))
        elif op == "const.s": s = "%s = %s;" % (r(0), ["0", "1", "2", "0.5f"][int(p[1])])
        elif op in ("float.s", "ufloat.s"): s, lat = "%s = ldexpf((float)(%s)%s, -%s);" % (r(0), "int32_t" if op[0] == "f" else "uint32_t", r(1), r(2)), FP_LAT
        elif op in ("trunc.s", "utrunc.s", "round.s", "floor.s", "ceil.s"):
            fn = {"trunc.s": "truncf", "utrunc.s": "truncf", "round.s": "rintf", "floor.s": "floorf", "ceil.s": "ceilf"}[op]
            s, lat = "%s = (uint32_t)%s(%s(ldexpf(%s, %s)));" % (r(0), "clampu" if op[0] == "u" else "clampi", fn, r(1), r(2)), FP_LAT
        elif op == "wfr": s = "%s = F(%s);" % (r(0), r(1))
        elif op == "rfr": s, lat = "%s = U(%s);" % (r(0), r(1)), 2
        elif op == "lsi": s, lat = "%s = *(float *)MEM(%s + %s);" % (r(0), r(1), r(2)), LOAD_LAT
        elif op == "lsx": s, lat = "%s = *(float *)MEM(%s + %s);" % (r(0), r(1), r(2)), LOAD_LAT
        elif op == "ssi": s = "*(float *)MEM(%s + %s) = %s;" % (r(1), r(2), r(0))
        elif op == "ssx": s = "*(float *)MEM(%s + %s) = %s;" % (r(1), r(2), r(0))
        elif op.split(".")[0] in CM: s = "{ uint32_t x = %s; if (%s) %s = %s; }" % (r(2), CM[op.split(".")[0]], r(0), r(1))
        elif base in ("l32i", "l16ui", "l16si", "l8ui"):
            t = {"l32i": "uint32_t", "l16ui": "uint16_t", "l16si": "int16_t", "l8ui": "uint8_t"}[base]
            s, lat = "%s = (uint32_t)*(%s *)MEM(%s + %s);" % (r(0), t, r(1), r(2)), LOAD_LAT
        elif base in ("s32i", "s16i", "s8i"):
            s = "*(%s *)MEM(%s + %s) = %s;" % ({"s32i": "uint32_t", "s16i": "uint16_t", "s8i": "uint8_t"}[base], r(1), r(2), r(0))
        elif base == "l32r": s, lat = "%s = *(uint32_t *)MEM(0x%xu);" % (r(0), tgt(p[1])), LOAD_LAT
        elif base == "movi": s = "%s = (uint32_t)%s;" % (r(0), r(1))
        elif base == "extui": s = "%s = %s >> %s & ((1ull << %s) - 1);" % (r(0), r(1), r(2), r(3))
        elif base in TRI: s, lat = "{ uint32_t x = %s, y = %s; %s = %s; }" % (r(1), r(2), r(0), TRI[base]), MUL_LAT if base.startswith("mul") else 12 if base[:3] in ("quo", "rem") else 1
        elif base in TWO: s = "{ uint32_t x = %s; %s = %s; }" % (r(1), r(0), TWO[base])
        elif base == "ssl": s = "sar = 32 - (%s & 31);" % r(0)
        elif base == "ssr": s = "sar = %s & 31;" % r(0)
        elif base == "ssai": s = "sar = %s;" % r(0)
        elif base == "ssa8l": s = "sar = (%s & 3) * 8;" % r(0)
        elif base in ("nop", "memw", "isync"): s = ";"
        elif base in BR: jump = ("uint32_t x = %s;" % r(0), BR[base], tgt(p[1]))
        elif base in BC or (base.endswith("i") and base[:-1] in BC) or base in ("bltui", "bgeui"):
            k = base if base in BC else base[:-1]
            if base in ("bltui", "bgeui"): k = base[:-1]
            jump = ("uint32_t x = %s, y = %s;" % (r(0), r(1)), BC[k], tgt(p[2]))
        elif base in ("bbsi", "bbci"): jump = ("uint32_t x = %s;" % r(0), ("" if base == "bbsi" else "!") + "(x >> %s & 1)" % r(1), tgt(p[2]))
        elif base in ("bbs", "bbc"): jump = ("uint32_t x = %s;" % r(0), ("" if base == "bbs" else "!") + "(x >> (%s & 31) & 1)" % r(1), tgt(p[2]))
        elif base in ("bt", "bf"): jump = ("uint32_t x = %s;" % r(0), "x" if base == "bt" else "!x", tgt(p[1]))
        elif op in ("rsr.lend", "rsr.lbeg", "rsr.lcount"): s = "%s = %s;" % (r(0), op[4:])
        elif op == "wsr.lend": s = "lend = %s; known_end(lend);" % r(0)
        elif op in ("wsr.lbeg", "wsr.lcount"): s = "%s = %s;" % (op[4:], r(0))
        elif base == "entry": s = "R[b + callinc + 1] = A(1) - %s; b += callinc; if (b > top) top = b;" % r(1)
        need = max([ready.get(x, 0) for x in (srcs if dst is None or op in ("madd.s", "msub.s") or op.split(".")[0] in CM else srcs[1:])] or [0])
        stall = max(0, need - now)
        now += stall + 1
        acc[0] += 1
        acc[1] += 1 + stall
        if dst: ready[dst] = now + lat - 1
        if s: o.append("  " + s)
        elif jump:
            flush(f)
            o.append("  { %s if (%s) { cyc[%d] += %d; %s } }" % (jump[0], jump[1], idx[f], TAKEN, go(jump[2]) if jump[2] in addr else "abort();"))
        elif base == "j":
            acc[1] += TAKEN
            flush(f)
            o.append("  " + go(tgt(p[0])))
        elif base == "jx": acc[1] += TAKEN; flush(f); o.append("  pc = %s; break;" % r(0))
        elif base in ("call8", "callx8", "call4", "callx4", "call12", "callx12"):
            k = int(re.sub(r"\D", "", base))
            acc[1] += CALL
            flush(f)
            to = r(0) if "x" in base else "0x%xu" % tgt(p[0])
            o.append("  pc = %s; callinc = %d; A(%d) = 0x%xu; break;" % (to, k, k, (a + n) & 0x3fffffff | k // 4 << 30))
        elif base == "retw":
            acc[1] += CALL
            flush(f)
            o.append("  { uint32_t x = A(0); b -= (x >> 30) * 4; pc = (x & 0x3fffffff) | 0x40000000; break; }")
        elif base in ("loop", "loopnez"):
            flush(f)
            o.append("  lbeg = 0x%xu; lend = 0x%xu; lcount = %s - 1; %s" % (a + n, tgt(p[1]), r(0), "if (!~lcount) { lcount = 0; goto L%x; }" % tgt(p[1]) if base == "loopnez" else ""))
        else:
            flush(f)
            o.append("  printf(\"%s at %x in %s\\n\"); exit(1);" % (op.replace("%", ""), a, f))
        if a + n in ends:
            flush(f)
            o.append("  if (lend == 0x%xu && lcount) { lcount--; if (lbeg == 0x%xu) goto L%x; pc = lbeg; break; }" % (a + n, ends[a + n], ends[a + n]))
        if a + n in leaders:
            flush(f)
            if a + n not in addr: o.append("  abort();")
    o.append(" }\n abort();\n}")
    used = sorted({c[4] for c in code}, key=lambda n: idx[n])
    o.append("typedef struct { uint32_t from, to; uint32_t (*fn)(uint32_t); } part_t;\nstatic const part_t PART[] = {%s};" %
             ",".join("{0x%xu, 0x%xu, fn_%d}" % (*span[n], idx[n]) for n in used))
    o.append("""static void run(uint32_t pc)
{
    static uint16_t owner[1 << 17];
    if (!owner[PART[0].from - LO])
        for (unsigned i = 0; i < sizeof PART / sizeof *PART; i++)
            for (uint32_t a = PART[i].from; a < PART[i].to; a++) owner[a - LO] = (uint16_t)(i + 1);
    while (pc != STOP) {
        if (pc - LO >= 1 << 17 || !owner[pc - LO]) { printf("bad pc %x\\n", pc); exit(1); }
        pc = PART[owner[pc - LO] - 1].fn(pc);
    }
}""")
    for a, n in fns:
        o.append("#define SYM_%s 0x%xu" % (re.sub(r"\W", "_", n), a))
    with open(out, "w") as h:
        h.write("\n".join(o) + "\n")


main(*sys.argv[1:4])
