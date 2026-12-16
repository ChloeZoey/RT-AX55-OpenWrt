#!/usr/bin/env python3
"""Broadcom "pure UBI" boot volumes as used by the ASUS RT-AX55 CFE.

Each firmware slot is a UBI device with four volumes:
  rootfs_ubifs         dynamic  squashfs root (despite the name)
  METADATA             dynamic  1 LEB, slot state
  METADATACOPY         dynamic  1 LEB, identical copy
  filestruct_full.bin  static   boot files: *.dtb, cferam.000, vmlinux.lz

METADATA and filestruct_full.bin are both a plain sequence of entries:
  u32be total   16 + len(name)+1 + len(data)
  u32be nlen    len(name)+1 + 8
  u32be dlen    len(data)
  u32be hcrc    crc of the 12 bytes above
  name NUL, data
  u32be crc     crc of name NUL + data
crc = CRC-32 with initial value 0xffffffff and no final inversion.
METADATA entries on this unit: committed="1", cferam.000="NNN" (3-digit
sequence number; the slot with the higher one is the newer image), squash="1".

  bcm_bootfs.py list FILE
  bcm_bootfs.py extract FILE DIR
  bcm_bootfs.py verify FILE            parse, rebuild, compare byte for byte
  bcm_bootfs.py build OUT name=path [name=path ...]
  bcm_bootfs.py metadata OUT SEQ [--uncommitted]
  bcm_bootfs.py seqtable OUT           the 1000 committed metadata records
                                       (97 bytes each), record N = sequence N
"""
import os, struct, sys, zlib


def crc(b):
    return (~zlib.crc32(b)) & 0xffffffff


def parse(d):
    off, out = 0, []
    while off + 16 <= len(d):
        tot, nl, dl, hc = struct.unpack('>4I', d[off:off + 16])
        if tot in (0, 0xffffffff):
            break
        if off + tot + 4 > len(d) or nl < 9 or 16 + nl - 8 + dl != tot:
            raise ValueError('bad entry header at 0x%x' % off)
        body = d[off + 16:off + tot]
        if hc != crc(d[off:off + 12]) or struct.unpack('>I', d[off + tot:off + tot + 4])[0] != crc(body):
            raise ValueError('bad crc at 0x%x' % off)
        name = body[:nl - 8]
        if name[-1:] != b'\0':
            raise ValueError('name not terminated at 0x%x' % off)
        out.append((name[:-1].decode(), body[nl - 8:]))
        off += tot + 4
    return out, off


def build(entries):
    out = b''
    for name, data in entries:
        n = name.encode() + b'\0'
        h = struct.pack('>3I', 16 + len(n) + len(data), len(n) + 8, len(data))
        out += h + struct.pack('>I', crc(h)) + n + data + struct.pack('>I', crc(n + data))
    return out + b'\0' * 4


def metadata(seq, committed=True):
    return build([('committed', b'1' if committed else b'0'),
                  ('cferam.000', b'%03d' % seq), ('squash', b'1')])


def main(a):
    if len(a) < 2:
        sys.exit(__doc__)
    cmd = a[0]
    if cmd in ('list', 'extract', 'verify'):
        d = open(a[1], 'rb').read()
        ents, end = parse(d)
        for name, data in ents:
            print('%-16s %9d  %s' % (name, len(data), data.decode() if len(data) < 8 else ''))
            if cmd == 'extract':
                os.makedirs(a[2], exist_ok=True)
                open(os.path.join(a[2], os.path.basename(name)), 'wb').write(data)
        if cmd == 'verify':
            r = build(ents)
            # a dynamic volume read back is padded to a whole LEB
            ok = d[:len(r)] == r and not d[len(r):].strip(b'\xff\0')
            print('rebuild matches' if ok else 'REBUILD DIFFERS')
            sys.exit(0 if ok else 1)
    elif cmd == 'build':
        ents = [(s.split('=', 1)[0], open(s.split('=', 1)[1], 'rb').read()) for s in a[2:]]
        open(a[1], 'wb').write(build(ents))
    elif cmd == 'metadata':
        open(a[1], 'wb').write(metadata(int(a[2]), '--uncommitted' not in a))
    elif cmd == 'seqtable':
        open(a[1], 'wb').write(b''.join(metadata(n) for n in range(1000)))
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main(sys.argv[1:])
