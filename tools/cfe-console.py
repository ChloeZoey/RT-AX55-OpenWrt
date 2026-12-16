#!/usr/bin/env python3
"""Serial helper for the RT-AX55 bootloader console.

  cfe-console.py break LOG [SECONDS]   wait for a power-on, stop the
                                       bootloader's auto-run, then send
                                       "help" and log everything
  cfe-console.py send  LOG SECONDS CMD...  send command lines, log replies
  cfe-console.py log   LOG SECONDS [TEXT]  just record; with TEXT, stop
                                           early (status 0) once TEXT is seen,
                                           status 1 if it never comes
  cfe-console.py type  LOG CMD             send one command line and return
                                           (use before an intended restart:
                                           "send" would stop the boot loader)
  cfe-console.py expect LOG SECONDS TEXT CMD
                                       send one command line and wait until
                                       TEXT appears in the reply (status 0);
                                       1 on timeout, 3 if the machine reset

Everything received is appended to LOG.  Only one instance at a time.
"""
import os, sys, time, termios, select

DEV = os.environ.get("TTY", "/dev/ttyUSB0")

def open_port():
    fd = os.open(DEV, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    a = termios.tcgetattr(fd)
    a[0] = 0; a[1] = 0; a[3] = 0
    a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    a[4] = a[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd

def pump(fd, log, secs, until=None, on_data=None):
    end = time.time() + secs; buf = b""
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.05)
        if r:
            d = os.read(fd, 4096)
            if d:
                log.write(d); log.flush(); buf = (buf + d)[-4096:]
                if on_data: on_data(buf)
                if until and until in buf: return True
    return False

def main():
    mode, logp = sys.argv[1], sys.argv[2]
    fd = open_port(); log = open(logp, "ab")
    if mode == "log":
        if len(sys.argv) > 4:
            return 0 if pump(fd, log, float(sys.argv[3]), until=sys.argv[4].encode()) else 1
        pump(fd, log, float(sys.argv[3]))
    elif mode == "type":
        os.write(fd, sys.argv[3].encode() + b"\r"); pump(fd, log, 0.3)
    elif mode == "expect":
        secs, want = float(sys.argv[3]), sys.argv[4].encode()
        os.write(fd, sys.argv[5].encode() + b"\r")
        end = time.time() + secs; buf = b""
        while time.time() < end:
            r, _, _ = select.select([fd], [], [], 0.05)
            if not r: continue
            d = os.read(fd, 4096)
            if not d: continue
            log.write(d); log.flush(); buf = (buf + d)[-8192:]
            if want in buf:
                pump(fd, log, 1)      # let the rest of the line arrive
                return 0
            if b"Press any key" in buf:
                # the machine reset: hold it at the bootloader prompt
                t = time.time()
                while time.time() - t < 3:
                    os.write(fd, b" ")
                    if pump(fd, log, 0.15, until=b"CFE>"): break
                os.write(fd, b"\r"); pump(fd, log, 2, until=b"CFE>")
                print("RESET: machine restarted; held at the bootloader prompt")
                return 3
        return 1
    elif mode == "send":
        # If the machine resets while we listen (a crash), catch the
        # bootloader's auto-run window so it waits at its prompt, and send
        # nothing further: the remaining commands were meant for Linux.
        secs = float(sys.argv[3])
        for c in sys.argv[4:]:
            os.write(fd, c.encode() + b"\r")
            if pump(fd, log, secs, until=b"Press any key"):
                t = time.time()
                while time.time() - t < 3:
                    os.write(fd, b" ")
                    if pump(fd, log, 0.15, until=b"CFE>"): break
                os.write(fd, b"\r"); pump(fd, log, 2, until=b"CFE>")
                print("RESET: machine restarted; held at the bootloader prompt")
                return 3
    elif mode == "break":
        secs = float(sys.argv[3]) if len(sys.argv) > 3 else 580
        if not pump(fd, log, secs, until=b"Press any key"):
            print("no bootloader banner seen"); return 1
        t = time.time()
        while time.time() - t < 3:          # a few spaces inside the 1 s window
            os.write(fd, b" "); 
            if pump(fd, log, 0.15, until=b"CFE>"): break
        os.write(fd, b"\r"); ok = pump(fd, log, 2, until=b"CFE>")
        print("stopped at bootloader prompt" if ok else "prompt not seen")
        if ok:
            os.write(fd, b"help\r"); pump(fd, log, 4)
        return 0 if ok else 1
    elif mode == "failsafe":
        # Wait for OpenWrt's early-boot failsafe prompt, answer it, keep logging.
        secs = float(sys.argv[3]) if len(sys.argv) > 3 else 90
        if not pump(fd, log, secs, until=b"enter failsafe mode"):
            print("no failsafe prompt seen"); return 1
        os.write(fd, b"f\r"); pump(fd, log, 12)
        print("answered failsafe prompt")
    return 0

sys.exit(main())
