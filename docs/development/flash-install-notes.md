# RT-AX55: installing to flash and getting back to stock

Status: format decoded and reproduced byte for byte from the NAND backup;
an earlier install script was rehearsed in an emulator against the slot-2
backup. Nothing has been written to the router's flash. The read-only
investigation of 2026-12-14 is at the end, with a proposed order of work.

## How the stock bootloader picks what to boot

The flash holds two firmware slots, each a UBI device:

| Slot | Flash range | Stock mtd | Sequence in backup |
|---|---|---|---|
| 1 | 0x0100000–0x3400000 | mtd0 `rootfs` | 008 (newer, the one that boots) |
| 2 | 0x3400000–0x6700000 | mtd1 `rootfs_update` | 007 |

Each slot has four UBI volumes:

| Volume | Id | Type | Content |
|---|---|---|---|
| `rootfs_ubifs` | 0 | dynamic | squashfs root filesystem |
| `METADATA` | 1 | dynamic, 1 LEB | slot state |
| `METADATACOPY` | 2 | dynamic, 1 LEB | identical copy |
| `filestruct_full.bin` | 10 | static | `947622.dtb`, `96755REF1.dtb`, `96755REF2.dtb`, `cferam.000`, `vmlinux.lz` |

`METADATA` and `filestruct_full.bin` share one entry format (see
`tools/bcm_bootfs.py`). The metadata entries are `committed=1`,
`cferam.000=NNN` (sequence number) and `squash=1`.

Seen on this unit's serial console (2026-12-11). The first-stage bootloader
prints, for each slot, its sequence number and committed flag, then the slot
it tries:

    PAR1 U008 COM1 ... BT08      slot 1: sequence 008, committed
    PAR2 U007 COM1 ... BT07      slot 2: sequence 007, committed
    TRY1                         boots slot 1 (the higher sequence)

The second stage has a stored boot parameter "Boot image (0=latest,
1=previous)", currently 0. It is changed with the `c` command, which writes
the bootloader's parameter block, so it is a stored setting and not a one-time
choice. The banner also prints "Skip Rescue Mode", so a rescue mode exists.

## Install procedure (slot 2 only)

Slot 1 keeps the stock firmware and is never written.

1. On the PC: `tools/mk_slot_files.sh KERNEL.lz 9` writes
   `out/install/filestruct.bin` (stock device trees and stock `cferam.000` from
   your backup, plus the new kernel) and `out/install/METADATA.bin`
   (sequence 009).
2. Boot the bring-up image over TFTP. Before writing anything, check that the
   new kernel reads flash correctly: `md5sum /dev/mtdN` for the read-only
   partitions must match the files in `stock/nand-backup/`.
3. Fetch the two files with `tftp`, then run
   `slot-install <mtd number of slot 2> filestruct.bin METADATA.bin`.
   It shrinks `rootfs_ubifs`, grows and rewrites `filestruct_full.bin`,
   verifies the written data, and only then updates `METADATACOPY` and
   `METADATA`. An interrupted run leaves sequence 007 in place, so slot 1
   still wins.

Slot 2 contains a factory bad block at 0x65e0000. The procedure goes through
UBI, which handles it; the emulator rehearsal marks the same block bad.

## Getting back to stock

In order of preference:

1. From the bootloader console (serial): choose the previous image. Slot 1 is
   untouched stock.
2. From a running Linux on the router: write a `METADATA.bin` with a sequence
   number below slot 1's (`bcm_bootfs.py metadata OUT 7`) to both metadata
   volumes of slot 2.
3. ASUS rescue mode (hold reset while powering on) and upload the stock `.w`
   file. Expected to exist on this model, not tested.
4. Last resort: the full NAND backup in `stock/nand-backup/`.

The first megabyte of flash (bootloader, calibration data, MAC addresses) is
never written by any step.

## Checked with the new kernel (read-only, 2026-12-11)

The OpenWrt kernel names the partitions `cfe-nvram` (mtd0), `image1` (mtd1,
slot 1), `image2` (mtd2, slot 2), `misc1`, `misc2`, `misc3`, `data`; all are
read-only in the device tree. Read back through the new kernel's SPI NAND
driver, `cfe-nvram`, `image1`, `image2` and `misc3` are byte-for-byte equal to
`stock/nand-backup/` (stock mtd3, mtd0, mtd1, mtd8). `misc1`, `misc2` and
`data` differ from the old backup in 7, 7 and 19 erase blocks: they hold the
stock firmware's settings and logs, which it rewrote after that backup was
taken. A fresh dump of all seven partitions, hashed on the router and again
on the PC, is in `stock/nand-backup-2026-12-11/`.

## Answers from the read-only investigation (2026-12-14)

Nothing was written to flash for any of this.

**Secure boot is off.** The second-stage loader (`cferam.000`, disassembled
from the backup) has one secure-mode test, which reads three fuse rows. When
it is true the loader demands a 256-byte `vmlinux.sig` and authenticates the
kernel, and it refuses to boot from the network ("Device in Secure Mode.
Booting from host is disabled"). This unit boots from the network every
time, so the test is false and `vmlinux.lz` is not signature-checked.

**Kernel size.** The loader unpacks `vmlinux.lz` to the address in its header
(0x18000) with an output limit of 0xf00000 minus that address, because the
loader itself runs at 0xf00000. So the unpacked payload must stay under
about 15.6 MB. The OpenWrt squashfs build's `kernel.lz` is 3.5 MB and its
payload is the self-extracting zImage with the device tree appended (3.5 MB
unpacked), far inside the limit; the stock kernel is 2.8 MB packed and 8 MB
unpacked. The limit on the packed file was not traced.

**Root filesystem.** Not fully traced. The boot routine reads `vmlinux.lz`
(and `vmlinux.sig` in secure mode) from the boot file volume and picks the
kernel command line from the `squash` metadata entry; no check of the
contents of `rootfs_ubifs` was found, but one error message ("can't find
rootfs partition") was not followed to its condition. The plan
puts a valid squashfs there anyway. The appended device tree means the
kernel uses its own command line, not the loader's.

**Bad block markers (kernel patch 410).** The stock firmware and loader
write a JFFS2 clean marker into the spare area of each block they erase,
from byte 1 (`ff 85 19 03 20 ...`), and mark a bad block with zero in byte
0. Mainline's SPI NAND code tests bytes 0 and 1, so it called 266 or 267 of
the 408 blocks in each slot bad and UBI refused to attach ("too large
reserved_pebs 368, good PEBs 142"). With `brcm,bbm-first-byte-only` on the
flash node only byte 0 is tested. Then each slot has exactly one bad block
(slot 1 block 160, slot 2 block 399 = flash 0x65e0000, both all-zero), both
attach read-only (407 LEBs of 126976 bytes; `rootfs_ubifs` 368 LEBs,
`filestruct_full.bin` 26, the two metadata volumes 1 each, none free), and
the stock squashfs root mounts through `ubiblock`. Blocks that Linux erases
have no clean marker; the loader already reads such blocks (the 142 data
blocks of each slot have none).

## Proposed order (not approved, nothing run)

1. Stage A, slot 2 not made bootable: with `image2` writable, replace the
   contents of slot 2's `rootfs_ubifs` with the OpenWrt squashfs (about 48
   LEBs) and leave its metadata at sequence 007. The loader keeps booting
   stock from slot 1. Then boot a kernel over TFTP whose command line takes
   its root from slot 2. This tests the flash-rooted system without the
   loader being involved. Cost: the older stock firmware in slot 2 is gone
   (slot 1 and the backups remain).
2. Stage B: grow `filestruct_full.bin` (about 33 LEBs for the 3.5 MB
   kernel), write it, verify, then raise the sequence to 009 in both
   metadata volumes. Recovery if the loader does not boot it: stop at the
   loader prompt on serial, boot over TFTP, lower the sequence again.
3. Persistent settings need a writable volume (`rootfs_data`). Whether the
   loader tolerates a fifth volume in the slot is not known; until that is
   tested the overlay is in RAM and settings are lost on reboot.

## Preparation done (2026-12-15, nothing written to flash)

`tools/mkimg.sh` now also produces:

- `out/tftp/inst.elf`: the RAM-booted system with only `image2` writable
  (`bcm6755-asus-rt-ax55-install.dts`). Checked on the router: `image2`
  has the writable flag, the other six partitions do not.
- `out/tftp/flash.elf` and `out/install/vmlinux-flash.lz`: the kernel with
  no built-in root, command line `ubi.mtd=image2 ubi.block=0,rootfs_ubifs
  root=/dev/ubiblock0_0 rootfstype=squashfs`
  (`bcm6755-asus-rt-ax55-flash.dts`); the first for TFTP, the second for
  the slot. Not yet booted: it needs stage A first.
- `out/install/root.squashfs` (5.9 MB, 47 LEBs), and with
  `tools/mk_slot_files.sh out/install/vmlinux-flash.lz 9` the boot file
  volume (4.0 MB, 32 LEBs) and metadata for sequence 009.

`slot-install MTD rootfs FILE` is the stage A form: it replaces the content
of `rootfs_ubifs`, verifies it, and changes nothing else.

`tools/test/slot-install-qemu.sh` rehearses both stages on a simulated NAND
loaded with the slot 2 backup, bad block included (needs a kernel copy
built with the NAND simulator, `~/rt-ax55-qemu-kernel`). Result: stage A
leaves the boot files and both metadata volumes byte-identical and the new
root mounts through `ubiblock`; stage B grows the boot file volume from 26
to 32 LEBs, shrinks `rootfs_ubifs` to 248, writes and verifies the metadata
last; everything still reads back after a detach and a fresh attach.

Not covered by the rehearsal: writing to the real flash chip. The kernel's
entry for this chip (patch 400) has only ever been used for reading, so
stage A is also the first write test, confined to slot 2.

Stage A on the router, once approved:

    r 192.168.1.100:inst.elf                  (at the loader prompt)
    tftp -g -r slot-install 192.168.1.100; tftp -g -r root.squashfs 192.168.1.100
    sh slot-install 2 rootfs root.squashfs
    (reset, stop at the loader)
    r 192.168.1.100:flash.elf

## Stage A done (2026-12-15)

First write to the router's flash. `sh slot-install 2 rootfs root.squashfs`
from the `inst.elf` system: verified, and after a detach and attach every
volume had the same checksum as in the emulator rehearsal (boot files and
both metadata volumes unchanged, no ECC failures). Slot 2 now holds the
OpenWrt root (build of 00:38, md5 53651a8a...) with the stock boot files
and sequence 007; the loader still boots stock from slot 1.

`flash.elf` over TFTP then failed at first: root mounted, but "SQUASHFS
error: xz decompression failed" on every executable, because the root is
built with the ARM BCJ filter and the kernel had no `CONFIG_XZ_DEC_ARM`.
Added to `config-6.18` (with `XZ_DEC_ARMTHUMB`). With the rebuilt kernel the
system comes up from slot 2: `/rom` is the squashfs on `ubiblock0_0`, the
overlay is tmpfs, all 806 files read without error, both radios present.
The emulator rehearsal had not caught this because it only read a text
file from the mounted root.

The root in the slot is one build older than the current kernel (same
sources apart from that config line); stage B should write the current
root together with the boot files.

## Stage B done (2026-12-15): the router boots OpenWrt from flash

`sh slot-install 2 filestruct.bin METADATA.bin root.squashfs` from the
`inst.elf` system. Slot 2 now: `filestruct_full.bin` 32 LEBs (stock dtbs
and `cferam.000`, our `vmlinux.lz` 3,540,211 bytes), `rootfs_ubifs` 49 LEBs
(root md5 204f8753...), both metadata volumes at sequence 009, 301 LEBs
free. Checksums after a fresh attach equal the emulator rehearsal.

Boot ROM: `PAR1 U008 ... PAR2 U009 ... TRY2`, so it takes slot 2. Loader:
"Booting from latest image (address 0x03400000)", "got vmlinux.lz",
"Decompression LZMA Image OK", then the kernel mounts the squashfs from
`ubiblock0_0`. An unattended reboot reaches the login prompt in about 8 s
of kernel time; all 806 files of the root read back, both radios present.
The loader's own command line and device tree are ignored (appended DTB).

Note: `cfe-console.py send` stops the loader's auto-run when it sees a
reset. To watch an unattended boot use `send LOG 1 "reboot -f"` and then
`log`.

Back to stock: boot `inst.elf` over TFTP, then
`sh slot-seq.sh 2 METADATA7.bin` (both in `out/tftp/`) puts slot 2 back to
sequence 007, and the boot ROM takes slot 1 (008) again. Slot 1 has not
been written at any point. Slot 2's stock firmware is gone from flash; it
is in `stock/nand-backup-2026-12-11/mtd2.bin`.

Still open: settings are kept in RAM only (no `rootfs_data` volume yet;
whether the loader tolerates a fifth volume is untested), and there is no
sysupgrade path.

## Persistent settings: plan (2026-12-15, not yet written)

Not a fifth volume in the boot slot: that would make the slot writable at
run time and depends on how the boot ROM and loader treat an unknown
volume. Instead a second UBI device on `misc2` (mtd4, 15 MB), which the
stock firmware uses as `/jffs` (JFFS2, 6 of 120 blocks used in the backup;
the loader only touches it on the `erase_misc_parti` command). fstools
looks for a volume named `rootfs_data` on every UBI device, and the kernel
creates UBIFS on the first mount.

`bcm6755-asus-rt-ax55-flash.dts` now has `ubi.mtd=image2 ubi.mtd=misc2`
and `misc2` writable; `out/tftp/mkdata.sh 4` does the one-time format and
volume creation. `tools/test/overlay-qemu.sh` rehearses it on the misc2
backup: 96 LEBs for the volume (20 held back for bad blocks), about 8.5 MB
usable, data read back after a detach, second run refuses.

Order: boot the new `flash.elf` over TFTP, run `mkdata.sh 4`, reboot into
it again and check `/overlay` and that a setting survives; then write the
new boot files to slot 2 (the root is unchanged, md5 204f8753...).
Cost: the stock `/jffs` content is erased (kept in `mtd4.bin`).

## Persistent settings done (2026-12-15)

`sh mkdata.sh 4` from the TFTP-booted `flash.elf`: `misc2` is now a UBI
device with one volume `rootfs_data` (96 LEBs, 20 held for bad blocks).
First boot after it: "UBIFS: default file-system created", `/overlay` on
`ubi1_0`, 8.5 MB free. A hostname change and a file survived a hard reset
(UBIFS "recovery needed / completed"); both test items removed again.
`tools/mkdata.sh` is the kept copy of the script.

Then the boot files in slot 2 were rewritten with the new kernel
(`slot-install 2 filestruct.bin METADATA.bin`; `vmlinux.lz` 3,540,216
bytes, `rootfs_ubifs` volume now 248 LEBs with the same root, md5
204f8753...). Unattended boot from flash: loader takes slot 2, root from
`ubiblock0_0`, overlay from `misc2`, both radios present, no UBI, UBIFS or
squashfs errors. Only `misc2` is writable at run time.

Stock firmware's `/jffs` content is erased from flash (kept in
`stock/nand-backup-2026-12-11/mtd4.bin`). What stock does with the
partition if slot 1 is booted again has not been tested.

Still open: no sysupgrade path (updates go through `inst.elf` and
`slot-install`), no root password set, Wi-Fi off by default.

## Upgrade path (2026-12-15, built and rehearsed; not yet run on the router)

`sysupgrade FILE` with OpenWrt's usual options (`-n` drops settings).
Back end: `port/openwrt/target/linux/bcmbca/base-files/lib/upgrade/platform.sh`.
The file is built by `tools/mk_sysupgrade.sh` (called from `tools/mkimg.sh`)
as `out/install/rt-ax55-sysupgrade.bin`: a tar with a complete boot file
volume (`kernel`), the squashfs (`root`), and slot metadata for sequence 009
(`metadata`) and 007 (`metadata-low`), plus OpenWrt's image metadata for
board `asus,rt-ax55`. It contains the vendor's `cferam.000` and Wi-Fi
driver: this router only.

Order on the router: check total room and remove the ubiblock (a failure so
far changes nothing); write `metadata-low` to both metadata volumes; resize;
write and read back boot files and root; write `metadata`. A power cut in
the middle leaves slot 2 at 007, so the boot ROM takes the vendor firmware
in slot 1. Then `rootfs_data` on `misc2` is emptied and, unless `-n`, the
saved configuration is copied into it for the next boot.

`bcm6755-asus-rt-ax55-flash.dts` now has `image2` writable as well, so UBI
attaches the boot slot read-write at every boot.

`tools/test/sysupgrade-qemu.sh` runs the check and the upgrade functions on
a simulated NAND with the slot 2 and misc2 backups: a foreign file is
refused, both volumes resized from the stock layout (368/26 to 49/32
LEBs), all six writes verified, the new root mounts, the settings volume
holds only `sysupgrade.tgz` (or nothing with `-n`). Not covered there: the
switch to the ramdisk that `sysupgrade` does first, and a failure after
writing has begun.

The system now in slot 2 predates all this (no `platform.sh`, `image2`
read-only). First use: boot the new `flash.elf` over TFTP, copy
`platform.sh` into `/lib/upgrade/`, run `sysupgrade` on the file.

## Upgrade path run on the router (2026-12-15)

First run from the TFTP-booted `flash.elf` (with `platform.sh` copied into
`/lib/upgrade/`), second run from the flash-booted system itself:
`sysupgrade -v /tmp/rt-ax55-sysupgrade.bin`. Both times: switch to the
ramdisk, six writes verified, "configuration saved for the next boot",
reboot, boot ROM takes slot 2, loader starts the new kernel. Afterwards the
test hostname was still set, the overlay held only the restored settings
(56 KiB), `platform.sh` came from the squashfs, all 807 files of the root
read back, both radios present, no storage errors. Slot 2: boot files 32
LEBs, root 49, 301 free. About 12 s from the ramdisk switch to the reboot.

Not exercised on the router: `-n`, a refused file, an interrupted upgrade
(fallback to the vendor slot) and the way back to stock.

`sysupgrade -T` prints "tar: write error: Broken pipe" once with the build
now installed; harmless, silenced in the source for the next build.

## Back to stock and back again, tested (2026-12-15)

From the flash-booted OpenWrt: `sh slot-seq.sh 2 METADATA7.bin`, reboot.
Boot ROM: `U008 ... U007 ... TRY1`; the vendor firmware (kernel 4.1.52)
boots fully from slot 1.

What the vendor firmware did:
- `misc2`: tried JFFS2, found our UBI, "Cowardly refusing to erase", then
  its `start_jffs2` formatted the partition anyway ("create jffs2
  successfully"). OpenWrt's settings volume is gone after one vendor boot.
- Both firmware slots: untouched. Every volume of slot 1 and slot 2 had the
  same checksum afterwards (slot 2 apart from the metadata we lowered).

Its serial console takes no commands, so leaving it needs a power cycle
with a key pressed for the loader prompt (or its own web interface).

Return: `r 192.168.1.100:flash.elf` (boots with a RAM overlay, since the
`misc2` attach fails harmlessly), `sh mkdata.sh 4`,
`sh slot-seq.sh 2 METADATA.bin`, reboot. Boot ROM takes slot 2 again,
UBIFS is created on first mount, system healthy. OpenWrt settings have to
be entered again after any vendor boot; keep a backup
(`sysupgrade -b`) off the router.

Consequence for an interrupted sysupgrade: the fallback boot into the
vendor firmware also costs the settings volume.

## Factory reset and failsafe, tested (2026-12-15)

Logs: `logs/uart-2026-12-15-fs1..3.log`. Marker script: `out/tftp/fsmark.sh`.

- `firstboot -y` on the running system ("only erasing files"), reboot: hostname
  back to `OpenWrt`, marker file gone, settings volume mounted again. PASS.
- Failsafe from the serial console (`cfe-console.py failsafe LOG`, answers the
  `[f]` prompt): shell with read-only squashfs root. PASS.
- In failsafe: `firstboot -y` (volume not mounted: "will be erased on next
  mount"), `mount_root` creates a fresh UBIFS and mounts the overlay. PASS.
- Failsafe network is `lan1` only, 192.168.1.1/24. The lab cable sits in the
  WAN port (`eth0`), so failsafe over the network is not yet tested.
- Normal reboot afterwards: health check clean (`upchk.sh`).
- Buttons: `reset` = gpio 9, `wps` = gpio 4, both active low, registered.
  Physical press not yet tested.
- Reset button held ~10 s (user, 2026-12-15): console printed `FACTORY RESET`,
  router rebooted by itself into slot 2, markers gone, health check clean.
  PASS. Logs `uart-2026-12-15-btn1.log`, `btn2.log`. Still untested: button
  press during boot to enter failsafe, and failsafe over the network (LAN 1).

## First configuration (2026-12-15)

- PC cable moved to LAN 1. `sudo tools/tftp-lab.sh lan` from the PC: ping,
  web page (HTTP 200) and SSH login to 192.168.50.1 all OK at defaults.
- `out/tftp/cfg1.sh`: hostname `RT-AX55`, root password and Wi-Fi key = the
  throwaway test passphrase, both radios AP on `lan`, one test SSID,
  WPA2/WPA3 mixed, country US, channels 6 and 36. Survived a reboot
  (`cfgchk.sh`). hostapd moved the 5 GHz primary to 40 because of an
  overlapping neighbour; same 80 MHz block.
- Lab note: the home network is also 192.168.1.0/24, so never give the router
  a 192.168.1.x address on `br-lan` once WAN is plugged in (doing so broke
  internet on 2026-12-15: the gateway was looked up on the LAN side). For tftp
  use a host route instead (RAM only): `ip route add 192.168.1.100/32 dev br-lan`;
  the PC side needs the 192.168.50.100 address from `tftp-lab.sh lan`.
- Phone and laptop joined the Wi-Fi, web interface used from a browser (user).
  WAN by DHCP behind the home router: gateway, internet ping and DNS OK from
  the router after the fix above (`uart-2026-12-15-wan1/2.log`).
- Open: internet from a Wi-Fi client, user's own passwords, settings backup.
- Internet through the router from phone and laptop over Wi-Fi: OK (user, 2026-12-15).

## WARNING: unplug WAN before any bootloader session (2026-12-15)

The bootloader (CFE) uses 192.168.1.1 on all ports, WAN included. The home
network's gateway is also 192.168.1.1. With the WAN cable in, stopping at the
CFE prompt took the home network's internet down until the cable was pulled
(`uart-2026-12-15-led9.log`; the TFTP load also failed, status -18). A normal
hands-off boot passes through CFE in about a second and is fine. Before
`rtboot.sh`, `break`, or anything that holds the router at `CFE>`: ask the
user to unplug WAN first. Also check for `CFE>` before sending Linux commands.

## Front-panel LEDs (2026-12-15)

- SoC CLED controller at 0xff803000 (no mainline driver): new driver
  `patches-6.18/420-leds-add-bcmbca-cled.patch` (`brcm,bcm47622-cled`), data
  register 0x10 is read/write on this chip. Channel = GPIO pin number, bit set
  = lit: 5 power, 7 WAN blue, 11 WAN red, 12 LAN. (ASUS nvram numbers are these
  minus 4, except power.) Found by experiment with the user watching.
- Wi-Fi LEDs: plain GPIO 14 (2.4G, confirmed) and 15 (5G), active low,
  `gpio-leds`; `CONFIG_LEDS_GPIO=y`. The wl driver's own LED path
  (`kerSysWifiLed`, stubbed in the shim) is not used.
- Defaults in `base-files/etc/board.d/01_leds`: netdev triggers (WAN eth0,
  LAN br-lan, Wi-Fi phyN-ap0). LAN follows the bridge, so it is also lit by
  Wi-Fi alone; Wi-Fi LEDs follow the AP interface names only.
- Tested from RAM (`flash.elf`, `out/tftp/led6.sh` sets triggers by hand);
  not yet installed to flash. After a sysupgrade that keeps settings, the LED
  sections must be added to `/etc/config/system` once (01_leds only applies
  on a fresh config).
- CFE reaches the PC only through the WAN jack, not the LAN ports.
- WAN LED internet monitor: `base-files/usr/sbin/wanled` + `etc/init.d/wanled`
  (blue = internet reachable, red = no cable / no internet; pings
  1.1.1.1 8.8.8.8 9.9.9.9 every 10 s; `system.wanled.hosts` / `.interval`
  override). Both directions confirmed by the user.
- Installed 2026-12-15 with sysupgrade from the RAM-booted kernel (third run,
  settings kept, six verified writes, `uart-2026-12-15-sysup5/6.log`), WAN
  unplugged for the reboot. LED sections added with `out/tftp/ledcfg.sh`.
  After boot from flash: all LEDs registered, wanled running, health check
  clean, 810 rom files.

## Prepared while the user was away (2026-12-15 evening), NOT installed

Image `out/install/rt-ax55-sysupgrade.bin` (built 20:52) adds, over what is
on the router:

- LAN LED service `usr/sbin/lanled` + `etc/init.d/lanled`: lit while any of
  lan1..4 has link, activity of the first linked port. Tested from RAM on the
  live router (`uart-2026-12-15-lanled1.log`: off with lan1 down, back on with
  it). `01_leds` no longer sets a LAN entry; on the installed config delete
  `system.led_lan` once after upgrading. wanled/lanled now START=97.
- Shim: experimental radar path, module parameter `dfsoffload` (default off;
  with it off the emulator regression test passes and behaviour is as before).
  Design: the stock driver does its own channel availability check and radar
  handling (`wlc_dfs`, never calls cfg80211 radar/CAC functions). The shim
  sets `NL80211_EXT_FEATURE_DFS_OFFLOAD`, leaves radar channels enabled, and
  after start_ap on a radar channel polls the driver's `dfs_status` each
  second: CAC_STARTED at once, CAC_FINISHED on state 2 (in service),
  radar event when it leaves state 2. hostapd 2026.12 supports this flow
  (`hostapd_handle_dfs_offload`). UNTESTED on hardware: the `dfs_status`
  layout (u32 state, u32 ms, u16 chanspec) and the state numbers are from
  memory of the public wlioctl.h and are logged on every change so they can
  be checked. Test procedure: `out/tftp/dfs5.sh on`, reboot,
  `dfs5.sh test 100`; `dfs5.sh off` + reboot to return.

## Prepared for publication (2026-12-15) - built and emulated, NOT run on hardware

- Slot sequence numbers are no longer fixed at 009/007. The upgrade file
  carries `seqtable` (the committed slot state record for each of 0..999);
  `platform.sh` reads the vendor slot's number V (image1 is a read-only MTD
  partition, so UBI attaches it read-only) and writes V-1 before, V+1 after.
  `port/initramfs/first-install` does the same for a first installation.
  `tools/test/sysupgrade-qemu.sh` covers both, with the vendor slot at 008
  and at 041, and checks the vendor slot's bytes are unchanged.
- A router that still runs the first `platform.sh` (it looks for `metadata`
  and `metadata-low` in the file) needs one upgrade file built with
  `LEGACY_SEQ=9 tools/mk_sysupgrade.sh`; after that the new format applies.
- New on the router: `rtax55-boot-stock [--openwrt|--show]`,
  `rtax55-mkdata` (= `tools/mkdata.sh`), and `/etc/init.d/wl-calibration`
  (S09: if the image has no unit calibration, copy it from misc1 before the
  Wi-Fi modules load). The read part was tried by hand on the running
  router: misc1 attaches read-only, `nvram.nvm` is 7775 bytes and converts
  to exactly the file baked into the image.
- `build.sh` from a clean checkout (fresh OpenWrt clone, only the public
  ASUS firmware file and the calibration file as inputs) gives an image with
  the same 1159-entry root file list as the development tree.
- `install.sh` strings together the hand-run installation; never run as a
  whole.

## Installation from the stock firmware over SSH - written, simulated, NOT run on hardware

Facts from the stock root filesystem and the recorded stock session:
- Stock names the running slot `rootfs` (attached as ubi0) and the other
  one `rootfs_update` (not attached); `image`/`image_update` cover the same
  two regions. On the development router stock ran from the first slot.
- Stock has mtd-utils 2.0.2 (`ubiattach`, `ubirsvol`, `ubiupdatevol`,
  `ubidetach`), BusyBox 1.24.1 with `dd`, `md5sum`, `mknod`, `sed`, and a
  current dropbear; no `scp`/sftp, so files go up with `ssh ... 'cat > f'`.
  `bcm_bootstate` prints the booted partition and both sequence numbers.
- `hnd-write`/`bcm_flasher FILE` is the vendor's own way to flash the other
  slot (no signature check is visible in the tool); not used: it is a black
  box, and `slot-install` already does the same with read-back.
- Kernel 4.1 has no UBI `ro_mode` attribute; `slot-install` now treats a
  missing one as writable and makes device nodes itself when needed.

`port/initramfs/stock-install` (on the router) + `install-ssh.sh` (on the
PC): check model, that stock runs from the first slot and the spare slot
holds the four volumes; read the running slot's sequence V; `slot-install`
the spare slot with V+1; reboot; `rtax55-mkdata 4` over SSH on OpenWrt.
`tools/test/stock-install-fake.sh` runs the two router scripts under the
stock BusyBox (qemu-user in bubblewrap) with stub UBI tools: install,
refusals (second slot, empty spare slot, other model) and the 999 -> 000
wrap pass.

Open before anyone relies on it: real `bcm_bootstate` output format,
whether /sys/class/mtd/*/offset exists on 4.1, behaviour of 4.1 UBI on
`ubirsvol` of the stock volumes, whether a web-interface reflash really
moves stock to the first slot, and what the recovery is without serial
(ASUS rescue mode is untried).

## Overnight 2026-12-16 - no hardware involved

- Main tree moved to the refreshed pins by `build.sh` (kernel 6.18.67);
  the previous image is kept in `out/install-before-refresh/`. For the
  development router, whose installed `platform.sh` is the first version:
  `out/install/rt-ax55-sysupgrade-legacy9.bin` (`LEGACY_SEQ=9`).
- `install.sh` run against a pretend console (`tools/test/install-sim.sh`):
  found that sending `reboot -f` with `cfe-console.py send` can catch the
  boot loader banner and hold the router at `CFE>` (it only did not happen
  by hand because the banner comes seconds later). New modes `type`,
  `expect` and `log ... TEXT`; the installer now waits for results instead
  of fixed times. Seven scenarios pass.
- `install-ssh.sh` run through a pretend `ssh` into the fake stock
  environment (`tools/test/install-ssh-sim.sh`): seven scenarios pass.
- Boot loader (the `cferam.000` in each slot's boot-file volume, read with
  `strings` from the unit's own flash): has "Booting from latest image" /
  "previous image" / "Unable to boot image" with a decompression-failure
  path, and a rescue mode ("Enter Rescue Mode ...", a small web server
  with `upload.html`, "Setting pureUBI image sequence number to %d and
  committing image"). OpenWrt's slot carries the same boot loader, so
  rescue mode should remain reachable after an installation. Which slot a
  rescue upload writes is unknown; never tried.

## SSH installation: first run on hardware (2026-12-16)

Start: OpenWrt 0.1.0 running; "Start stock firmware next" in LuCI
(`rtax55-boot-stock`) set OpenWrt's slot from 009 to 007; reboot; stock
386_53370 started and reformatted misc2. Then `install-ssh.sh` from the PC
(inside the lab namespace). Three faults, each fixed and committed:

1. `sh script` ran Broadcom's memory tool. Over SSH (no login shell) the
   stock PATH is `/usr/sbin:/usr/bin:/sbin:/bin`, and `/usr/sbin/sh` is a
   link to `memaccess` ("set halfword"). It rejected the path as an
   address; nothing was written. Fix: `/bin/sh` everywhere on stock. The
   fake stock environment now uses that PATH.
2. `ubirsvol: error 30 (Read-only file system)` at the first write. UBI
   attached through `rootfs_update` (mtd1) is read-only on the stock
   kernel; the vendor flasher uses the twin partition `image_update`
   (mtd5), same flash area. Fix: checks read through mtd1, the install
   detaches it and attaches mtd5. With that: all four volumes written and
   verified, sequence 009, `STOCK-INSTALL OK`, OpenWrt booted.
3. After `rtax55-mkdata 4` and the reboot the installer reported that
   OpenWrt did not come back. It had: with the new overlay it made new SSH
   host keys, and the installer's ssh refused them (dropbear logged "Exit
   before auth" every five seconds). Fix: drop the throwaway known-hosts
   file before the last wait. This last fix has not been rerun on hardware.

Result on the router: OpenWrt at 009, stock at 008, `rootfs_data` 96 LEBs
mounted, web and SSH up. Not covered: a spare slot that still holds an
ASUS image (only simulated), the refusals, rescue mode.

Restoring a settings backup made before the WAN device was renamed brought
`network.wan.device='eth0'` back, because the rename ran only on the first
start after an upgrade. It is now `/etc/init.d/wanname`, run at every start
before the network. Seen on hardware: it runs at start (S18) and changes
nothing when the settings are already right; the correction itself was run
against a copy of old settings, not through a real restore.

Second and third run (same day). Second: the first probe for OpenWrt
reached the stock firmware while it was shutting down; it asked for a
"root" password, its host key was remembered, OpenWrt's key was then
refused and the wait timed out (fault 4; fault 3's fix had covered only
the later wait). Fix: probes with `BatchMode=yes`, no known-hosts file,
and a short pause before the first probe. Added a check of the PC's route
to the router and `./install-ssh.sh finish`; `finish` then completed that
installation on hardware. Third run: start to "Finished" with no stop and
no extra password prompt, PC on a second (USB) Ethernet adapter;
afterwards OpenWrt at 009, stock at 008, `rootfs_data` mounted.
