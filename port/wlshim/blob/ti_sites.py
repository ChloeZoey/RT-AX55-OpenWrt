#!/usr/bin/env python3
"""Find inline current_thread_info() uses in a 4.1 ARM module disassembly.

  ti_sites.py DISASSEMBLY.s [-v]

4.1 keeps thread_info at the bottom of the kernel stack, so the compiler
emits   mov rA, sp ; bic rB, rA, #0x1fc0 ; bic rB, rB, #0x3f
and then reads fields at fixed offsets from rB.  Newer kernels keep
thread_info inside task_struct, so every such site must be patched.
This lists each site with the function it is in and how the pointer is
used (straight-line scan until the register is overwritten or the
function ends; branches are followed only textually).

4.1 ARM thread_info offsets: 0 flags, 4 preempt_count, 8 addr_limit,
12 task, 16 exec_domain, 20 cpu.
"""
import re
import sys
from collections import Counter

INSN = re.compile(r"^\s*([0-9a-f]+):\s+(\S+)\s*(.*?)\s*(?:@.*)?$")
FUNC = re.compile(r"^[0-9a-f]+ <(.+)>:$")
FIELD = {0: "flags", 4: "preempt_count", 8: "addr_limit", 12: "task",
         16: "exec_domain", 20: "cpu"}


def parse(path):
    funcs = []          # (name, [(addr, mnem, ops)])
    cur = None
    for line in open(path, errors="replace"):
        m = FUNC.match(line.strip())
        if m:
            cur = (m.group(1), [])
            funcs.append(cur)
            continue
        m = INSN.match(line)
        if m and cur is not None:
            cur[1].append((int(m.group(1), 16), m.group(2), m.group(3)))
    return funcs


def writes(mnem, ops, reg):
    """Does this instruction overwrite reg (as its first operand)?"""
    if mnem.startswith(("str", "cmp", "cmn", "tst", "teq", "b", "push")):
        return False
    first = ops.split(",")[0].strip()
    if mnem.startswith("pop") or mnem.startswith("ldm"):
        return re.search(r"\b%s\b" % reg, ops.split("{", 1)[-1]) is not None
    return first == reg


def scan(funcs, verbose):
    total = Counter()
    sites = []
    for name, ins in funcs:
        for i in range(1, len(ins)):
            a, m, o = ins[i]
            if m != "bic" or "#8128" not in o:
                continue
            if i + 1 >= len(ins) or ins[i + 1][1] != "bic" or "#63" not in ins[i + 1][2]:
                continue
            reg = o.split(",")[0].strip()
            uses = []
            regs = {reg}
            for b, mm, oo in ins[i + 2:i + 2 + 400]:
                # register copies
                cm = re.match(r"^(\w+), (\w+)$", oo)
                if mm == "mov" and cm and cm.group(2) in regs:
                    regs.add(cm.group(1))
                    continue
                for r in list(regs):
                    mem = re.search(r"\[%s(?:, #(-?\d+))?\]" % r, oo)
                    if mem and re.match(r"^(ldr|str)", mm):
                        off = int(mem.group(1) or 0)
                        kind = "W" if mm.startswith("str") else "R"
                        uses.append((b, kind, off, mm, oo))
                    elif re.search(r"\b%s\b" % r, oo) and not mem and not writes(mm, oo, r):
                        uses.append((b, "?", -1, mm, oo))
                for r in list(regs):
                    if writes(mm, oo, r):
                        regs.discard(r)
                if not regs:
                    break
            sites.append((name, a, reg, uses))
            if not uses:
                total["(no use found)"] += 1
            for _, kind, off, _, _ in uses:
                total["%s %s" % (kind, FIELD.get(off, "off%d" % off))] += 1
    print("%d sites" % len(sites))
    for k, v in total.most_common():
        print("  %5d  %s" % (v, k))
    if verbose:
        for name, a, reg, uses in sites:
            print("%s+%x (%s)" % (name, a, reg))
            for b, kind, off, mm, oo in uses:
                print("    %x %s %-14s %s %s" % (b, kind, FIELD.get(off, off), mm, oo))
    return sites


if __name__ == "__main__":
    scan(parse(sys.argv[1]), "-v" in sys.argv)
