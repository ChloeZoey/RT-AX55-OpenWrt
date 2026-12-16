#!/usr/bin/env python3
"""A pretend RT-AX55 on a pseudo-terminal, for tools/test/install-sim.sh.

  install-sim.py SCENARIO LINKPATH

Creates a pty, links its device name at LINKPATH and then behaves like the
router's serial console as install.sh sees it: boot loader banner and
prompt, RAM boot of the installer, the installer run, restart into
OpenWrt, settings setup.  Nothing here touches hardware.

Scenarios: ok, fast-reboot (boot loader banner right after the restart
command), silent (no output: wrong wiring), tftp (boot loader cannot
reach the PC), install-fail (the write fails), no-boot (OpenWrt never
reaches its prompt), mkdata-fail.
"""
import os, pty, sys, time, select, tty

scen, link = sys.argv[1], sys.argv[2]
m, s = pty.openpty(); tty.setraw(s)
if os.path.lexists(link): os.unlink(link)
os.symlink(os.ttyname(s), link)

def out(t): os.write(m, t.replace("\n", "\r\n").encode())
def rd(timeout):
    r, _, _ = select.select([m], [], [], timeout)
    return os.read(m, 4096) if r else b""

def lines():
    """yield complete command lines; echoes them like a terminal"""
    buf = b""
    while True:
        d = rd(0.2)
        if not d:
            yield None; continue
        buf += d
        while b"\r" in buf:
            l, buf = buf.split(b"\r", 1)
            l = l.decode(errors="replace").strip()
            out(l + "\n")
            yield l

def cfe_banner():
    """returns True if a key stopped the auto-run"""
    out("\nBase: 4.16_05.02\nCFE version 1.0.38-163.141 for BCM947622 (32bit,SP,LE)\n")
    out("*** Press any key to stop auto run (1 seconds) ***\nAuto run second count down: 1")
    end = time.time() + 1.2; hit = False
    while time.time() < end:
        if rd(0.05): hit = True
    return hit

def linux(kind):
    out("[    9.1] br-lan: port 1(lan1) entered blocking state\n")
    out("Please press Enter to activate this console.\n")
    for l in lines():
        if l is None: continue
        if l == "": out("\nBusyBox v1.37.0 built-in shell (ash)\n\nroot@OpenWrt:/# "); continue
        if "reboot -f" in l:
            time.sleep(0.2 if scen == "fast-reboot" else 3)   # real boot ROM: a few seconds
            return "reboot"
        if kind == "ram" and "sh go.sh" in l:
            time.sleep(1)
            if scen == "install-fail":
                out("vendor firmware is at sequence 008; installing OpenWrt as 009\nubi0: LEB 126976; filestruct=ubi0_3 metadata=ubi0_2/ubi0_1 rootfs=ubi0_0\nVERIFY FAILED on ubi0_3; slot metadata NOT updated\nINSTALL-RUN FAILED\n")
            else:
                out("vendor firmware is at sequence 008; installing OpenWrt as 009\nverified ubi0_3\nverified ubi0_0\nverified ubi0_1\nverified ubi0_2\ndone: mtd2 updated\nFIRST-INSTALL OK\n")
            out("RUN-END\n")
        elif kind == "flash" and "rtax55-mkdata" in l:
            time.sleep(1)
            out("ubiformat failed\n" if scen == "mkdata-fail" else "ubi1: rootfs_data lebs=96 bad=0 reserved_bad=20\n")
        out("root@OpenWrt:/# ")

if scen == "silent":
    time.sleep(3600)
time.sleep(2)                      # "the user switches the router on"
state = "boot"; installed = False
while True:
    if state == "boot":
        if cfe_banner():
            out("\nCFE> "); state = "cfe"
        elif installed and scen != "no-boot":
            out("Booting from latest image (0xffc00000) ...\nStarting kernel ...\n"); time.sleep(2)
            state = "reboot" if linux("flash") == "reboot" else "boot"
            if state == "reboot": state = "boot"
        else:
            out("Booting ...\n"); time.sleep(3600)
    elif state == "cfe":
        for l in lines():
            if l is None: continue
            if l == "help": out("Available commands:\nr  Run a program from flash or from the network\nCFE> ")
            elif l.startswith("r "):
                if scen == "tftp":
                    out("Loader:elf Filesys:tftp Dev:eth0 File:192.168.1.100:inst.elf Options:(null)\nLoading: Failed.\nCould not load 192.168.1.100:inst.elf: Timeout occured\n*** command status = -18\nCFE> ")
                    continue
                out("Loading: ........ 9500000 bytes read\nStarting program at 0x00008000\n"); time.sleep(2)
                r = linux("ram"); installed = scen not in ("install-fail",)
                state = "boot"; break
            else: out("Invalid command: \"%s\"\n*** command status = -1\nCFE> " % l)
