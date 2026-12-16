# Keeping the image up to date

A plan, written 2026-12-15.

## Where each part gets its fixes

| Part | Source of fixes | How it reaches the router |
|---|---|---|
| Userland (dnsmasq, OpenSSL, dropbear, uhttpd, LuCI, ...) | OpenWrt | move the three commit pins in `build.sh`, rebuild |
| Linux kernel 6.18.x | kernel.org stable, through OpenWrt's own bump | comes with the OpenWrt pin; never bumped on its own |
| Wireless stack (cfg80211 from backports, hostapd) | OpenWrt | comes with the pin; the part most likely to break the Wi-Fi layer |
| Vendor Wi-Fi driver (`wl`, binary) | ASUS firmware releases only | import a newer ASUS file, rebuild |
| Boot loader, stock firmware in slot 1 | ASUS | not touched by this port |
| The port itself (drivers, `port/wlshim`, scripts) | this repository | `git pull`, rebuild |

Every user builds their own image, so every fix reaches a router only when
its owner runs `git pull && ./build.sh` and `sysupgrade`. There is no
automatic update and OpenWrt's online upgrade services cannot build this
image.

## State on the day of writing

- Pinned to OpenWrt `main` (the development branch) at a commit of
  2026-12-09, kernel 6.18.66. One week later `main` was 359 commits ahead,
  with kernel 6.18.67, dnsmasq CVE fixes and an OpenSSL update; kernel.org
  was at 6.18.68.
- The newest OpenWrt stable branch, 25.12, uses kernel 6.12 and has no
  target for this chip family.
- The Wi-Fi driver comes from ASUS build 386_53370, the newest ASUS lists.
- The last two kernel point releases changed none of the files the port's
  six kernel patches touch.

## Track 1: routine refresh

When: once a month, and within days of an OpenWrt security advisory or a
kernel fix that matters for a router (network stack, netfilter, Wi-Fi).

1. Pick a recent `main` commit, preferably one shortly after a kernel bump
   has settled, and the feed commits of the same day. Change the three
   pins in `build.sh`.
2. Build. Stop and fix if any of the six patches in `patches-6.18` no
   longer applies, or if `port/wlshim` shows new warnings or fails its
   symbol check.
3. Run the tests that need no router, all in `tools/test/`:
   `wlshim-qemu.sh` (the Wi-Fi modules load on the new kernel),
   `mk-qemu-kernel.sh` once per kernel change, then `sysupgrade-qemu.sh`
   and `slot-install-qemu.sh` (flash writes on a simulated NAND),
   `install-sim.sh` (the serial installer against a pretend console),
   and, with a full stock root filesystem at hand, `stock-install-fake.sh`
   and `install-ssh-sim.sh`.
4. Hardware check on a router, by `sysupgrade` keeping settings: boots,
   both radios up, a WPA3 and a WPA2 client join, WAN works, LEDs, settings
   kept, `logread` free of new errors.
5. Raise the number in `VERSION`, add the change list to `CHANGELOG.md`,
   commit, and tag that commit `v` + the number (see "Versions" below).

Step 4 cannot be skipped: the emulator cannot run the vendor driver's
radio code.

Known fragile spots to look at on every refresh:

- `port/openwrt/package/bcmbca-wl-support/files/wl-akm.defaults` edits
  hostapd's script with `sed`. If hostapd's script changes, the edit can
  silently stop matching and WPA2/WPA3 mixed mode breaks for some clients.
- `port/wlshim` uses cfg80211 structures from the backports package. A new
  backports version (now 7.2) is the most likely cause of build breaks.

## Track 2: from development branch to a stable release

`main` changes daily and is not a supported release. Going back to 25.12
would mean porting the kernel patches to 6.12 and the Wi-Fi layer to an
older wireless stack: not worth it.

Plan: stay on pinned `main` commits until OpenWrt cuts its next stable
branch from `main`. If that branch uses 6.18 (likely, not announced),
move the pins to it and from then on follow only its point releases. That
cuts the churn per refresh from hundreds of commits to a handful, almost
all of them fixes.

## Track 3: next kernel series

When OpenWrt moves `main` from 6.18 to a later long-term kernel, the port
needs real work: a new `patches-X.Y` and `config-X.Y`, the two drivers and
the kernel-facing half of `port/wlshim` checked against changed interfaces.
Do it on a branch, as a project of its own, while the released line stays
on the 6.18-based stable branch for as long as OpenWrt maintains it.

## Track 4: the vendor Wi-Fi driver

Flaws inside the binary driver can only be fixed by ASUS. On a new ASUS
build:

1. `tools/import-stock.sh` with the new file (it warns that the checksum
   is not the tested one).
2. Build; `port/wlshim/blob/prepare.py` and the symbol check show whether
   the new driver needs kernel functions the layer does not provide yet.
3. `tools/test/wlshim-qemu.sh`, then the full Wi-Fi checks on hardware
   (both bands, WPA2/WPA3/mixed, client mode, a throughput run).
4. Record the new tested version and checksum in `import-stock.sh`, README
   and INSTALL.

If ASUS stops releasing firmware for this model, driver flaws stay. The
README should say so when that happens. The stock firmware in slot 1 also
only gets newer when the owner boots stock and updates it there, which
erases OpenWrt's settings.

## Watching for fixes

- OpenWrt security advisories and release announcements.
- kernel.org for the 6.18 series, including its end-of-life date.
- ASUS's RT-AX55 download page.

## Tools for this

- `build.sh` holds the three pins. When they differ from what an existing
  OpenWrt tree was built with, it moves the tree and its feeds to them and
  rebuilds everything (one to two hours).
- `tools/check-updates.sh` prints how old the pins are, what OpenWrt's
  `main` has done since (kernel bumps, entries mentioning CVEs), the
  newest kernel of the series on kernel.org, and the newest stable branch.
- `tools/check-akm-edit.sh`, run by `build.sh`, stops the build if the
  `wl-akm.defaults` edit no longer fits OpenWrt's Wi-Fi script.

- `tools/version.sh` prints the port's own version (next section).

## Versions

The port has its own version, independent of OpenWrt's, the kernel's and
ASUS's. It has two parts:

- **A number**, kept in the `VERSION` file: `MAJOR.MINOR.PATCH`.
  - PATCH goes up for fixes and for a routine refresh (new pins) that
    changes nothing a user has to know about.
  - MINOR goes up when something is added or changes for the user: a new
    setting, a renamed network device, a different default.
  - MAJOR stays 0 until both installers have been run on real hardware
    by someone other than the author; 1.0.0 is the first version meant
    for other people's routers.
- **The git commit** the image was built from (first 8 characters), with
  `-dirty` added when files differed from that commit, or `unknown` when
  the source was not a git checkout. The number says what was intended;
  the commit says exactly what was built.

`port/openwrt/sync.sh` writes both, plus the build date, into the image
as `/etc/rtax55-release`. They are shown:

| Where | How |
|---|---|
| Web interface | Status -> Overview, "RT-AX55" box under "System"; System -> RT-AX55 |
| SSH or serial login | a line under OpenWrt's banner |
| Command on the router | `rtax55-version` (or `cat /etc/rtax55-release`) |
| Build PC | `tools/version.sh`; `build.sh` prints it at the end |

The router's update reminder (`rtax55-update-check`, off by default)
compares its own number with the `VERSION` file on the repository's
default branch. So `VERSION` on that branch must only go up when the
branch is ready to be built and installed: raise it in the release commit,
not before.

A release is a commit that changes `VERSION` and `CHANGELOG.md`, tagged
`v<number>` (for example `v0.1.0`). Builds between releases carry the
last number and their own commit. No tags exist yet.

## Limits

- Installing extra packages from OpenWrt's online feeds is unreliable on
  this image: the feeds follow `main` day by day, and kernel module
  packages from them do not match this kernel. Packages are better added
  to the build.
- A user who never rebuilds gets no fixes at all.

## Refresh log

**2026-12-15, to OpenWrt `5e5b4b3dbe` (r39419), kernel 6.18.67** - built,
emulated, and since 2026-12-16 running on the router: two `sysupgrade`
runs keeping settings (the second with the generic sequence logic: stock
at 008, own slot 007 while writing, then 009), WPA3 laptop and WPA2-only
client join, LEDs as before. Radar channels and buttons not rechecked.

- Done in a separate tree by changing the pins and running `build.sh`,
  which moved the tree (pins of 2026-12-09, kernel 6.18.66) and rebuilt it.
- All six kernel patches applied unchanged.
- The Wi-Fi layer needed one change: cfg80211's `add_key`/`get_key`/
  `del_key` now receive the key type instead of a "pairwise" flag, although
  the backports package still calls itself 7.2. `shim/Kbuild` detects which
  form the headers have, so both the old and the new tree build.
- `check-akm-edit.sh`: the mixed-mode edit still matches.
- `wlshim-qemu.sh` (modules load on 6.18.67) and `sysupgrade-qemu.sh` pass.
- Image: same file list as before except two LuCI password-policy pages
  that OpenWrt removed. Brings dnsmasq 2.93 with the CVE fixes,
  OpenSSL 3.5.10, dropbear 2026.95.

The emulator tests no longer need private files: `wlshim-qemu.sh` falls
back to the BusyBox OpenWrt built, the flash tests synthesize a slot when
no NAND backup is present (`SYNTH=1` forces that), and
`mk-qemu-kernel.sh` builds their kernel.
