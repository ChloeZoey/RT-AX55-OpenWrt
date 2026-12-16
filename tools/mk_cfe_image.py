#!/usr/bin/env python3
"""Package zImage + DTB for the RT-AX55's stock CFE bootloader.

Two containers are written because it is not yet known which one CFE's
"run from host" command accepts:

  <name>.lz   Broadcom "vmlinux.lz" container, byte-for-byte the layout of the
              stock kernel image (decoded from the stock boot volume):
                u32le load_addr, u32le entry, u32le n,   n = len of what follows
                "BRCM", u32 0,
                LZMA-alone stream (props 0x6d = lc1 lp2 pb2, 4 MiB dictionary)
  <name>.elf  minimal ARM ELF32 with one PT_LOAD segment, in two address
              flavours (-virt uses 0xc0018000 like the stock header,
              -phys uses 0x00018000).

The payload is zImage with the DTB appended (CONFIG_ARM_APPENDED_DTB), so it
does not depend on what the bootloader passes in r2. It is loaded where the
stock kernel goes (phys 0x18000); CFE itself runs at 0x00f00000, so the payload
must end below that.
"""
import lzma, struct, sys, os

LOAD_VIRT = 0xC0018000
LOAD_PHYS = 0x00018000
CFE_BASE = 0x00F00000

def lz_container(payload):
    filt = [{"id": lzma.FILTER_LZMA1, "lc": 1, "lp": 2, "pb": 2, "dict_size": 0x400000}]
    stream = bytearray(lzma.compress(payload, format=lzma.FORMAT_ALONE, filters=filt))
    # Python writes "size unknown"; stock images carry the real size.
    stream[5:13] = struct.pack("<Q", len(payload))
    body = b"BRCM" + struct.pack("<I", 0) + bytes(stream)
    return struct.pack("<3I", LOAD_VIRT, LOAD_VIRT, len(body) - 8) + body

def elf(payload, addr):
    ehsize, phsize = 52, 32
    off = 0x1000
    eh = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01" + bytes(9), 2, 40, 1,
                     addr, ehsize, 0, 0x05000200, ehsize, phsize, 1, 0, 0, 0)
    ph = struct.pack("<8I", 1, off, addr, addr, len(payload), len(payload), 7, 0x1000)
    return eh + ph + bytes(off - ehsize - phsize) + payload

def main():
    zimage, dtb, outbase = sys.argv[1:4]
    payload = open(zimage, "rb").read() + open(dtb, "rb").read()
    end = LOAD_PHYS + len(payload)
    if end >= CFE_BASE:
        sys.exit(f"payload ends at {end:#x}, would overwrite CFE at {CFE_BASE:#x}")
    for suffix, data in ((".lz", lz_container(payload)),
                         ("-virt.elf", elf(payload, LOAD_VIRT)),
                         ("-phys.elf", elf(payload, LOAD_PHYS))):
        open(outbase + suffix, "wb").write(data)
        print(f"{os.path.basename(outbase + suffix):40s} {len(data):9d} bytes")
    print(f"payload {len(payload)} bytes, ends at {end:#x} ({(CFE_BASE - end) >> 10} KiB below CFE)")

main()
