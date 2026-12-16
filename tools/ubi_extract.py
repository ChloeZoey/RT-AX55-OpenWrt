#!/usr/bin/env python3
"""Extract volumes from a raw UBI image or MTD dump (no kernel needed).

  ubi_extract.py IMAGE OUTDIR [--peb 131072]

Scans every erase block for a UBI EC header, follows it to the VID header,
and reassembles each volume in LEB order.  Volume names come from the
layout volume (id 0x7fffefff).  Blocks without an EC header (bad, empty,
or not part of UBI) are skipped, so a whole-partition dump works.
"""
import struct
import sys
import os

LAYOUT_VOL = 0x7FFFEFFF


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    peb = 131072
    if "--peb" in sys.argv:
        peb = int(sys.argv[sys.argv.index("--peb") + 1], 0)
    if len(args) != 2:
        sys.exit(__doc__)
    img = open(args[0], "rb").read()
    os.makedirs(args[1], exist_ok=True)
    # vendor firmware files put a short header in front of the UBI image
    first = img.find(b"UBI#")
    if first > 0 and first % peb:
        img = img[first:]

    vols = {}       # vol_id -> {lnum: (sqnum, data)}
    meta = {}       # vol_id -> (vol_type, used_ebs, last data_size)
    for off in range(0, len(img) - peb + 1, peb):
        blk = img[off:off + peb]
        if blk[:4] != b"UBI#":
            continue
        vid_off, data_off = struct.unpack(">II", blk[16:24])
        vid = blk[vid_off:vid_off + 64]
        if vid[:4] != b"UBI!":
            continue
        vol_type = vid[5]
        vol_id, lnum = struct.unpack(">II", vid[8:16])
        data_size, used_ebs = struct.unpack(">II", vid[20:28])
        sqnum = struct.unpack(">Q", vid[40:48])[0]
        data = blk[data_off:]
        if vol_type == 2:                       # static: only data_size bytes
            data = data[:data_size]
        cur = vols.setdefault(vol_id, {}).get(lnum)
        if cur is None or sqnum > cur[0]:
            vols[vol_id][lnum] = (sqnum, data)
        meta[vol_id] = vol_type

    names = {}
    if LAYOUT_VOL in vols:
        tbl = vols[LAYOUT_VOL][min(vols[LAYOUT_VOL])][1]
        for i in range(128):
            rec = tbl[i * 172:(i + 1) * 172]
            if len(rec) < 172:
                break
            reserved, = struct.unpack(">I", rec[0:4])
            nlen, = struct.unpack(">H", rec[14:16])
            if reserved and nlen:
                names[i] = rec[16:16 + nlen].decode("ascii", "replace")

    for vol_id, lebs in sorted(vols.items()):
        if vol_id == LAYOUT_VOL:
            continue
        name = names.get(vol_id, "vol%d" % vol_id)
        leb_size = max(len(d) for _, d in lebs.values())
        path = os.path.join(args[1], name.replace("/", "_") + ".bin")
        with open(path, "wb") as f:
            for lnum in range(max(lebs) + 1):
                if lnum in lebs:
                    f.write(lebs[lnum][1])
                else:
                    f.write(b"\xff" * leb_size)
        print("vol %d %-22s %s  %d LEBs  %d bytes" % (
            vol_id, name, "static" if meta[vol_id] == 2 else "dynamic",
            len(lebs), os.path.getsize(path)))


if __name__ == "__main__":
    main()
