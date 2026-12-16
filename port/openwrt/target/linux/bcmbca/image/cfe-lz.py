#!/usr/bin/env python3
"""cfe-lz.py IN OUT: wrap a kernel payload in the Broadcom CFE "vmlinux.lz"
container (layout decoded from the stock RT-AX55 image):
  u32le load, u32le entry, u32le n, "BRCM", u32 0, LZMA-alone (lc1 lp2 pb2, 4 MiB)
The payload is loaded at physical 0x18000 and must end below CFE at 0xf00000.
"""
import lzma
import struct
import sys

LOAD = 0xC0018000
src, dst = sys.argv[1:3]
payload = open(src, 'rb').read()
if 0x18000 + len(payload) >= 0x00F00000:
    sys.exit('cfe-lz: payload (%d bytes) would overlap CFE at 0xf00000' % len(payload))
filt = [{"id": lzma.FILTER_LZMA1, "lc": 1, "lp": 2, "pb": 2, "dict_size": 0x400000}]
s = bytearray(lzma.compress(payload, format=lzma.FORMAT_ALONE, filters=filt))
s[5:13] = struct.pack('<Q', len(payload))
body = b'BRCM' + struct.pack('<I', 0) + bytes(s)
open(dst, 'wb').write(struct.pack('<3I', LOAD, LOAD, len(body)) + body)
