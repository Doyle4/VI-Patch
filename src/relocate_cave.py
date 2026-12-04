#!/usr/bin/env python3
"""Move a patches.h group's caves to new addresses without rebuilding them (needs capstone: pip install capstone).

  python3 relocate_cave.py <group array | -> [NAME@0xADDR=HEX ...] OLD_START:OLD_END=NEW_START [...]

NAME@0xADDR=HEX adds a code blob that is not a patches.h line (a cave the payload writes itself, e.g. CAP_HEX);
it is moved / re-aimed like the group's code and printed as "NAME 0xNEW HEX". All groups and blobs of one call
share the ranges, so caves that jump into each other stay consistent.

Every cave line of the group (text zone = code, bss zone = data) inside a moved range is moved, and every
rip-relative operand and rel8/rel32 branch in the group's code (caves and hook sites) is re-aimed: targets inside
a moved range follow it, everything else (game code / data) keeps its absolute address. Ranges with no line of
their own (state the code only points at) are re-aimed too. Prints the new pline entries.

Safety checks (any failure = exit 1, nothing printed):
  - every code line disassembles linearly to its exact end, no invalid bytes (zero padding after a final ret / jmp
    is allowed)
  - every branch into moved code lands on an instruction start of the old code
  - the new displacement fits its field (rel8 / disp32)
  - moved data lines contain no 8-byte value that looks like an eboot address (that would need a fix by hand)
Aligned 8-byte pointers (RVA or VA) in data lines that point into moved code are re-aimed too, and must land on an
instruction start.
"""
import re
import sys

from capstone import CS_ARCH_X86, CS_MODE_64, CS_OP_IMM, CS_OP_MEM, Cs
from capstone.x86 import X86_REG_RIP

TEXT = (0x8F692DC, 0x8F6C000)
BSS = (0xE7C54E8, 0xE7C8000)
OWN = 0xE800000            # the payload's own memory block (vipatch.c OWN_RVA): code
BRANCH = {"call", "jmp", "jrcxz", "jecxz", "loop", "loope", "loopne"}


def die(msg):
    print("relocate_cave:", msg, file=sys.stderr)
    sys.exit(1)


def parse_group(path, name):
    src = open(path, encoding="utf-8").read()
    m = re.search(r"static const struct pline %s\[\] = \{(.*?)\n\};" % re.escape(name), src, re.S)
    if not m:
        die(f"group {name} not found in {path}")
    rx = r'\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\d+)\s*,\s*"([0-9a-fA-F]*)"\s*,\s*"([0-9a-fA-F]*)"\s*\}'
    return [(int(a, 16), int(n), o, bytes.fromhex(nw)) for a, n, o, nw in re.findall(rx, m.group(1))]


def main():
    if len(sys.argv) < 3:
        die(__doc__)
    lines = [] if sys.argv[1] == "-" else parse_group("patches.h", sys.argv[1])
    ranges, blobs = [], []
    for arg in sys.argv[2:]:
        m = re.fullmatch(r"(\w+)@(0x[0-9a-fA-F]+)=([0-9a-fA-F]+)", arg)
        if m:
            blobs.append((m.group(1), int(m.group(2), 16), bytes.fromhex(m.group(3))))
            continue
        m = re.fullmatch(r"(0x[0-9a-fA-F]+):(0x[0-9a-fA-F]+)=(0x[0-9a-fA-F]+)", arg)
        if not m:
            die(f"bad range {arg!r}")
        ranges.append(tuple(int(x, 16) for x in m.groups()))

    def remap(a):
        for s, e, n in ranges:
            if s <= a < e:
                return n + (a - s)
        return a

    def moved(a):
        return any(s <= a < e for s, e, _ in ranges)

    # contiguous lines form one segment (an instruction may straddle two lines)
    segs = []
    for a, n, o, nw in sorted(lines):
        if segs and segs[-1]["end"] == a:
            segs[-1]["bytes"] += nw
            segs[-1]["end"] += n
            segs[-1]["parts"].append(n)
            segs[-1]["origs"].append(o)
        else:
            segs.append(dict(start=a, end=a + n, bytes=bytearray(nw), parts=[n], origs=[o]))
    for name, a, b in blobs:
        if any(sg["start"] < a + len(b) and a < sg["end"] for sg in segs):
            die(f"blob {name} at {a:#x} overlaps another segment")
        segs.append(dict(start=a, end=a + len(b), bytes=bytearray(b), parts=[len(b)], origs=["00" * len(b)], name=name))
    for s in segs:
        code = not (TEXT[1] <= s["start"] < OWN)   # eboot data / bss segments (game tables, our state) are data
        s["code"] = code
        if moved(s["start"]) != moved(s["end"] - 1):
            die(f"segment {s['start']:#x}..{s['end']:#x} is only partly inside a moved range")

    md = Cs(CS_ARCH_X86, CS_MODE_64)
    md.detail = True
    starts, fixes = set(), []
    for s in segs:
        if not s["code"]:
            continue
        pos, last = 0, None
        for ins in md.disasm(bytes(s["bytes"]), s["start"]):
            starts.add(ins.address)
            pos, last = ins.address + ins.size - s["start"], ins.mnemonic
            for op in ins.operands:
                if op.type == CS_OP_MEM and op.mem.base == X86_REG_RIP:
                    fixes.append((s, ins, ins.address + ins.size + op.mem.disp, ins.disp_offset, ins.disp_size))
                elif op.type == CS_OP_IMM and (ins.mnemonic in BRANCH or ins.mnemonic.startswith("j")):
                    fixes.append((s, ins, op.imm, ins.imm_offset, ins.imm_size))
        tail = bytes(s["bytes"][pos:])
        if pos != len(s["bytes"]) and not (last in ("ret", "jmp") and not tail.strip(b"\0")):
            die(f"code {s['start']:#x}: linear disassembly stops at +{pos:#x} of {len(s['bytes']):#x}")

    seg_moved = {id(s): moved(s["start"]) for s in segs}
    out = {id(s): bytearray(s["bytes"]) for s in segs}
    n_fix = 0
    for s, ins, target, off, size in fixes:
        if moved(target) and any(sg["code"] and sg["start"] <= target < sg["end"] for sg in segs) and target not in starts:
            die(f"{ins.address:#x} {ins.mnemonic} {ins.op_str}: target {target:#x} is not an instruction start")
        new_ip = remap(ins.address) + ins.size
        new_disp = remap(target) - new_ip
        old_disp = target - (ins.address + ins.size)
        if new_disp == old_disp:
            continue
        lim = 1 << (size * 8 - 1)
        if not -lim <= new_disp < lim:
            die(f"{ins.address:#x} {ins.mnemonic} {ins.op_str}: new displacement {new_disp:#x} does not fit {size} byte(s)")
        o = ins.address - s["start"] + off
        out[id(s)][o:o + size] = new_disp.to_bytes(size, "little", signed=True)
        n_fix += 1

    n_ptr = 0
    for s in segs:
        if s["code"]:
            continue
        b = bytes(s["bytes"])
        for i in range(0, len(b) - 7, 4):
            v = int.from_bytes(b[i:i + 8], "little")
            if seg_moved[id(s)] and 0x1000000 < v < 0x10400000:
                die(f"data {s['start'] + i:#x}: {v:#x} looks like an eboot address, fix it by hand")
            if not (moved(v) or moved(v - 0x400000)):
                continue
            if i % 8:
                die(f"data {s['start'] + i:#x}: {v:#x} points into a moved range (unaligned), fix it by hand")
            # an absolute pointer (RVA or VA = RVA + 0x400000) in game data / state into moved code: it follows the move
            va = 0x400000 if not moved(v) else 0
            if v - va not in starts:
                die(f"data {s['start'] + i:#x}: {v:#x} points into moved code but not at an instruction start")
            out[id(s)][i:i + 8] = (remap(v - va) + va).to_bytes(8, "little")
            n_ptr += 1

    shown = [a if "@" not in a else a.split("=")[0] + "=..." for a in sys.argv[1:]]
    print(f"/* relocate_cave.py {' '.join(shown)}: {n_fix} displacement(s), {n_ptr} data pointer(s) re-aimed */")
    for s in segs:
        a, b = s["start"], bytes(out[id(s)])
        if "name" in s:
            print(f"{s['name']} {remap(a):#x} {b.hex()}")
            continue
        na = remap(a)
        for n, o in zip(s["parts"], s["origs"]):
            chunk, b = b[:n], b[n:]
            orig = "00" * n if seg_moved[id(s)] else o
            print(f'  {{{na:#x}, {n}, "{orig}", "{chunk.hex()}"}},')
            a += n
            na += n


if __name__ == "__main__":
    main()
