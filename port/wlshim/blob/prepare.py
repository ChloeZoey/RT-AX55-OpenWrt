#!/usr/bin/env python3
"""Turn a stock 4.1.52 kernel module into an object that can be linked
into a module for a current kernel.

  prepare.py --cross PREFIX --out DIR MODULE.ko [MODULE.ko ...]

For every module this
  1. patches the inline current_thread_info() sites (see ti_sites.py),
  2. drops the sections that only make sense to the 4.1 module loader,
  3. hides every global the module did not export,
  4. renames init_module/cleanup_module to blob_<mod>_init/_exit,
  5. prefixes each kernel import that needs translating with "c41_";
     those are implemented by the GPL shim.  Imports named in DIRECT keep
     their name and bind straight to the running kernel.

The input modules are the user's own copies from the router's firmware;
nothing is redistributed by this script.
"""
import argparse
import os
import re
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ti_sites  # noqa: E402

# Kernel imports whose calling convention and data layout are unchanged
# between 4.1 and 6.x on 32-bit ARM, so no wrapper is needed.
DIRECT = set("""
__aeabi_idiv __aeabi_idivmod __aeabi_llsl __aeabi_llsr __aeabi_uidiv
__aeabi_uidivmod __aeabi_unwind_cpp_pr0 __aeabi_unwind_cpp_pr1
memchr memcmp memcpy memmove memset strchr strcmp strcpy strlen strncasecmp
strncmp strncpy strnlen strrchr strstr sprintf snprintf sscanf vsnprintf
simple_strtoul __sw_hweight32 _set_bit _clear_bit _change_bit
_test_and_set_bit jiffies jiffies_to_msecs dump_stack rb_erase rb_first
rb_insert_color rb_next msleep schedule yield schedule_timeout
schedule_timeout_interruptible capable rtnl_lock rtnl_unlock rtnl_is_locked
net_ratelimit kfree vfree ksize get_random_bytes add_device_randomness
down down_interruptible up complete wait_for_completion_timeout
__mutex_init mutex_lock mutex_unlock __init_waitqueue_head __wake_up
finish_wait __local_bh_enable_ip
_raw_spin_lock _raw_spin_lock_bh _raw_spin_lock_irqsave _raw_spin_unlock_bh
_raw_spin_unlock_irqrestore kthread_should_stop kthread_stop wake_up_process
free_irq arm_delay_ops system_wq init_net
param_ops_int param_ops_string param_ops_uint
""".split())

# Sections the 4.1 loader consumed; meaningless or harmful to a new one.
DROP = [".modinfo", "__param", ".rel__param", "__ksymtab", ".rel__ksymtab",
        "__ksymtab_gpl", ".rel__ksymtab_gpl", "__kcrctab", "__kcrctab_gpl",
        "__ksymtab_strings", "__bug_table", ".rel__bug_table",
        ".alt.smp.init", ".rel.alt.smp.init", ".note.gnu.build-id",
        ".comment", "__versions",
        # build attributes: the old objects are tagged 4-byte wchar_t (the
        # kernel now uses -fshort-wchar); none of them uses wchar_t
        ".ARM.attributes"]

# Sections that would need converting, not dropping.  Refuse if present.
REFUSE = ["__ex_table", "__jump_table", ".fixup"]

# Loads of 4.1 task_struct members through "current".  The value is
# replaced by a constant because the member lives elsewhere now.
#   (module, section, address, expected word) -> replacement word
TASK_FIXUPS = {
    # wl_worker_thread_func: if current->policy is FIFO/RR then yield()
    ("wl", ".text", 0x3fb4): (0xe5933158, 0xe3a03000),     # mov r3, #0
    # _wl_macdbg_dump_name: filp_close(file, current->files)
    ("wl", ".text", 0x14b194): (0xe5931330, 0xe3a01000),   # mov r1, #0
    # call_usermodehelper_taskset(pid, cpu): runs /usr/bin/taskset on the
    # worker thread, with a pid read from a 4.1 task_struct offset; attach
    # fails if the helper does.  Return success without pinning.
    ("wl", ".text", 0x3fe8): (0xe92d40f0, 0xe3a00000),     # mov r0, #0
    ("wl", ".text", 0x3fec): (0xe24dd03c, 0xe12fff1e),     # bx lr
}

REG = {"r%d" % i: i for i in range(13)}
REG.update(sl=10, fp=11, ip=12, sp=13, lr=14, pc=15)


def run(*a):
    return subprocess.run(a, check=True, capture_output=True, text=True).stdout


def sections(path):
    """name -> (file offset, size) from the ELF32 LE section headers."""
    d = open(path, "rb").read()
    shoff, = struct.unpack_from("<I", d, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2e)
    hdrs = [struct.unpack_from("<IIIIIIIIII", d, shoff + i * shentsize) for i in range(shnum)]
    stro = hdrs[shstrndx][4]
    out = {}
    for h in hdrs:
        name = d[stro + h[0]:d.index(b"\0", stro + h[0])].decode()
        out[name] = (h[4], h[5])
    return out


def parse_by_section(objdump, path):
    """[(section, [(func, [(addr, mnem, ops)])])]"""
    txt = run(objdump, "-d", "--no-show-raw-insn", path)
    out, cur_sec, cur = [], None, None
    for line in txt.splitlines():
        m = re.match(r"^Disassembly of section (\S+):", line)
        if m:
            cur_sec = (m.group(1), [])
            out.append(cur_sec)
            continue
        m = ti_sites.FUNC.match(line.strip())
        if m and cur_sec is not None:
            cur = (m.group(1), [])
            cur_sec[1].append(cur)
            continue
        m = ti_sites.INSN.match(line)
        if m and cur is not None:
            cur[1].append((int(m.group(1), 16), m.group(2), m.group(3)))
    return out


def from_sp(ins, i, reg):
    """Was reg loaded with "mov reg, sp" shortly before ins[i], untouched since?"""
    for j in range(i - 1, max(i - 16, -1), -1):
        m, o = ins[j][1], ins[j][2]
        if m == "mov" and o.replace(" ", "") == "%s,sp" % reg:
            return True
        if ti_sites.writes(m, o, reg) or m.startswith("b"):
            return False
    return False


def ti_patches(mod, objdump, path):
    """Return {(section, addr): (description, new word or callable)}."""
    patches = {}
    notes = []
    for sec, funcs in parse_by_section(objdump, path):
        for name, ins in funcs:
            for i in range(1, len(ins) - 1):
                a, m, o = ins[i]
                ops = [x.strip() for x in o.split(",")]
                pm, po = ins[i - 1][1], ins[i - 1][2].replace(" ", "")
                # idiom A (gcc 5):  mov rA, sp ; bic rB, rA, #0x1fc0 ; bic rB, rB, #0x3f
                # idiom B (newer):  mov rA, sp ; bfc rA, #0, #13
                if (m == "bic" and "#8128" in o and pm == "mov" and po == "%s,sp" % ops[1]
                        and ins[i + 1][1] == "bic" and "#63" in ins[i + 1][2]):
                    reg, first_use = ops[0], i + 2
                    site = [(a, 0xee1d0f70 | REG[ops[0]] << 12), (ins[i + 1][0], 0xe1a00000)]
                elif m == "bfc" and ops[1:] == ["#0", "#13"] and from_sp(ins, i, ops[0]):
                    reg, first_use = ops[0], i + 1
                    site = [(a, 0xee1d0f70 | REG[ops[0]] << 12)]
                else:
                    continue
                uses = []
                regs = {reg}
                for b, mm, oo in ins[first_use:first_use + 400]:
                    cm = re.match(r"^(\w+), (\w+)$", oo)
                    if mm == "mov" and cm and cm.group(2) in regs:
                        regs.add(cm.group(1))
                        continue
                    for r in list(regs):
                        mem = re.search(r"\[%s(?:, #(-?\d+))?\]" % r, oo)
                        if mem and re.match(r"^(ldr|str)$", mm):
                            dst = oo.split(",")[0].strip()
                            uses.append((b, mm, int(mem.group(1) or 0), dst, r))
                        elif re.search(r"\b%s\b" % r, oo) and not ti_sites.writes(mm, oo, r):
                            raise SystemExit("%s %s+%x: unhandled use of thread_info "
                                             "pointer: %s %s" % (mod, name, b, mm, oo))
                    for r in list(regs):
                        if ti_sites.writes(mm, oo, r):
                            regs.discard(r)
                    if not regs:
                        break
                offs = {u[2] for u in uses}
                only_limit = offs <= {8}
                if not only_limit:
                    # thread_info pointer := current (thread_info is the first
                    # member of task_struct; flags and preempt_count are at
                    # the same offsets as in 4.1)
                    for addr, word in site:
                        patches[(sec, addr)] = ("ti=current", word)
                for b, mm, off, dst, base in uses:
                    rd, rn = REG[dst], REG[base]
                    if off in (0, 4):
                        continue
                    if off == 8 and mm == "ldr":      # get_fs(): always "user"
                        patches[(sec, b)] = ("addr_limit=~0", 0xe3e00000 | rd << 12)
                    elif off == 8 and mm == "str":    # set_fs(): no-op
                        patches[(sec, b)] = ("set_fs nop", 0xe1a00000)
                    elif off == 12 and mm == "ldr":   # ->task
                        patches[(sec, b)] = ("task=current", 0xe1a00000 | rd << 12 | rn)
                    elif off == 16 and mm == "ldr":   # ->cpu moved to offset 8
                        patches[(sec, b)] = ("cpu", 0xe5900008 | rn << 16 | rd << 12)
                    else:
                        raise SystemExit("%s %s+%x: unhandled thread_info access "
                                         "%s off %d" % (mod, name, b, mm, off))
                notes.append("%s:%s+0x%x %s" % (sec, name, a, sorted(offs)))
    return patches, notes


# local functions of the stock driver made reachable as blob_<name>
HOOKS = {"wl_update_wiphybands", "wldev_iovar_setint", "wldev_iovar_setbuf", "wldev_iovar_getbuf", "wldev_ioctl_set", "wldev_ioctl_get"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cross", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("modules", nargs="+")
    a = ap.parse_args()
    objdump, objcopy, nm, readelf = (a.cross + t for t in ("objdump", "objcopy", "nm", "readelf"))
    os.makedirs(a.out, exist_ok=True)

    mods = {os.path.basename(p)[:-3]: p for p in a.modules}
    exports, undefined, hooks = {}, {}, {}
    for mod, path in mods.items():
        syms = run(nm, path).splitlines()
        exports[mod] = {s.split()[-1][len("__ksymtab_"):] for s in syms
                        if s.split()[-1].startswith("__ksymtab_")}
        undefined[mod] = {s.split()[-1] for s in syms if s.split()[0] == "U"}
        # driver-internal routines the glue calls directly (see wlblob_glue.c)
        hooks[mod] = {s.split()[-1] for s in syms
                      if len(s.split()) == 3 and s.split()[1] in "tT" and s.split()[-1] in HOOKS}
    all_exports = set().union(*exports.values())

    for mod, path in mods.items():
        secs = sections(path)
        bad = [s for s in REFUSE if s in secs or ".rel" + s in secs]
        if bad:
            raise SystemExit("%s: has %s, which needs conversion" % (mod, bad))

        data = bytearray(open(path, "rb").read())
        patches, notes = ti_patches(mod, objdump, path)
        for (m, sec, addr), (old, new) in TASK_FIXUPS.items():
            if m == mod:
                cur, = struct.unpack_from("<I", data, secs[sec][0] + addr)
                if cur != old:
                    raise SystemExit("%s %s+%x: expected %08x, found %08x (different "
                                     "firmware build?)" % (mod, sec, addr, old, cur))
                patches[(sec, addr)] = ("task field", new)
        for (sec, addr), (what, word) in sorted(patches.items()):
            struct.pack_into("<I", data, secs[sec][0] + addr, word)
        # .pv_table lists "add rd, rn, #0x81000000" sites for virt_to_phys.
        # 4.1 stores absolute addresses, current kernels place-relative
        # offsets; the instruction form is still accepted by the loader.
        npv = 0
        if ".rel.pv_table" in secs:
            off, size = secs[".rel.pv_table"]
            tsec = secs[".text"][0]
            for i in range(off, off + size, 8):
                r_off, info = struct.unpack_from("<II", data, i)
                site, = struct.unpack_from("<I", data, secs[".pv_table"][0] + r_off)
                insn, = struct.unpack_from("<I", data, tsec + site)
                if info & 0xff != 2 or insn & 0x0ff00fff != 0x02800481:
                    raise SystemExit("%s: unexpected .pv_table entry %x (insn %08x)"
                                     % (mod, r_off, insn))
                struct.pack_into("<I", data, i + 4, (info & ~0xff) | 3)   # R_ARM_REL32
                npv += 1
        tmp = os.path.join(a.out, mod + ".patched.o")
        open(tmp, "wb").write(data)

        imports = sorted(undefined[mod] - all_exports)
        wrapped = [s for s in imports if s not in DIRECT]
        keep = os.path.join(a.out, mod + ".keep")
        redef = os.path.join(a.out, mod + ".redef")
        with open(keep, "w") as f:
            f.write("\n".join(sorted(exports[mod] | hooks[mod] | {"init_module", "cleanup_module"})) + "\n")
        with open(redef, "w") as f:
            for s in wrapped:
                f.write("%s c41_%s\n" % (s, s))
            for s in sorted(hooks[mod]):
                f.write("%s blob_%s\n" % (s, s))
            f.write("init_module blob_%s_init\ncleanup_module blob_%s_exit\n" % (mod, mod))
        out = os.path.join(a.out, mod + "_blob.o_shipped")
        # debug sections of a locally built test object reference the
        # sections dropped below; the stock modules carry none
        cmd = [objcopy, "--strip-debug"]
        for s in DROP:
            cmd += ["-R", s]
        cmd += ["--rename-section", ".gnu.linkonce.this_module=.data.c41_this_module",
                "--keep-global-symbols=" + keep,
                tmp, tmp + ".1"]
        run(*cmd)
        # second pass: the renames must see the already-localised table
        run(objcopy, "--redefine-syms=" + redef, tmp + ".1", out)
        os.remove(tmp)
        os.remove(tmp + ".1")
        with open(os.path.join(a.out, mod + ".report"), "w") as f:
            f.write("thread_info sites: %d, patched words: %d, pv_table entries converted: %d\n" % (len(notes), len(patches), npv))
            f.write("\n".join(notes) + "\n\nwrapped imports (c41_*):\n")
            f.write("\n".join(wrapped) + "\n\ndirect imports:\n")
            f.write("\n".join(s for s in imports if s in DIRECT) + "\n")
        print("%-8s ti-sites %2d  patched %2d  wrapped %3d  direct %3d  -> %s" % (
            mod, len(notes), len(patches), len(wrapped),
            len(imports) - len(wrapped), os.path.basename(out)))

    need = sorted(set().union(*[undefined[m] - all_exports for m in mods]) - DIRECT)
    with open(os.path.join(a.out, "c41_needed.txt"), "w") as f:
        f.write("\n".join(need) + "\n")
    print("%d shim symbols needed, listed in c41_needed.txt" % len(need))


if __name__ == "__main__":
    main()
