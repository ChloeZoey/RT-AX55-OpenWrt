# First serial session: network-booting a test kernel

Everything here runs from RAM. Nothing is written to the router's flash
unless a step says so, and no step in this file does. Power-cycling the
router returns it to stock.

## 1. Serial console

- 3.3 V adapter, 115200 8N1, no flow control. Connect GND, router TX to
  adapter RX, router RX to adapter TX. Leave the adapter's 3.3 V/VCC pin
  unconnected.
- Start logging before powering the router so the whole boot is captured:

      minicom -D /dev/ttyUSB0 -b 115200 -C ~/rt-ax55-serial-1.log

  In minicom turn hardware flow control off (Ctrl-A O, Serial port setup, F),
  otherwise typed keys never reach the router.

## 2. TFTP server

The bootloader defaults to router 192.168.1.1 and server 192.168.1.100, the
same subnet as the home LAN. `tools/tftp-lab.sh` avoids the clash by moving
the USB adapter into its own network namespace, so nothing on the router
needs changing.

    sudo tools/tftp-lab.sh up      # serve the images on 192.168.1.100
    sudo tools/tftp-lab.sh ping    # reach the router from inside the namespace
    sudo tools/tftp-lab.sh log     # see what the router asked for
    sudo tools/tftp-lab.sh down    # give the adapter back to NetworkManager

Cable: USB adapter to a LAN port first. If the bootloader cannot reach the
server, move the cable to the WAN port and retry: which ports the
bootloader drives is not known yet.

Files served (short names, because they are typed by hand):

| Name         | What it is                                             |
|--------------|--------------------------------------------------------|
| `a.lz`       | bring-up kernel, no network, one CPU. **Try first.**   |
| `a-phys.elf` | same kernel as ELF, physical load addresses            |
| `a-virt.elf` | same kernel as ELF, virtual load addresses             |
| `eth.lz`     | adds Ethernet (WAN port only)                          |
| `dsa.lz`     | adds the LAN switch                                    |
| `irq.lz`     | as `dsa.lz` with interrupt-driven Ethernet             |
| `owrt.lz`    | OpenWrt, runs entirely from RAM                        |
| `wifi.lz`    | as `owrt.lz` with the radio host enabled (section 6)   |
| `wifi-np.lz` | as `wifi.lz` without the radio power-up step           |

## 3. Stop the bootloader

Power the router on and press a key repeatedly until a `CFE>` prompt
appears. Then, before anything else:

    help
    p

`p` prints the boot parameters without changing them. The banner above the
prompt (it includes the secure-boot state) and these two outputs are the
most valuable things in the first log.

Do **not** use `c` (it rewrites the boot parameters in flash), `e`, `w`,
`f`/`flashimage`, or anything mentioning erase, OTP or keys.

## 4. Load a kernel over the network

    r 192.168.1.100:a.lz

What to expect:

- The server log shows a read request for `a.lz`. If it shows nothing, the
  bootloader has no link: try the other port, then run `tools/tftp-lab.sh
  ping`.
- If the file transfers but is rejected (bad header, wrong format), try the
  other containers in this order: `a-phys.elf`, then `a-virt.elf`.
- If the file is accepted, kernel messages start within a second or two and
  end at a `/ #` shell prompt on the serial console.
- A hang with no output after "Starting program" or similar means the
  kernel started but the console or memory layout is wrong; save the log
  and power-cycle.

If `r` does not accept a `host:file` argument, stop there and send the
`help` output; the alternative is changing the boot parameters, which is a
flash write and should be a deliberate decision.

## 5. Once a shell is up

Run these and keep the log:

    cat /proc/cpuinfo; cat /proc/meminfo | head -3
    cat /proc/mtd
    dmesg | grep -i -e nand -e spi -e ubi -e bad
    md5sum /dev/mtd2ro

`mtd2` in the test kernel is the inactive firmware slot (`image2`), which
is `stock/nand-backup/mtd1.bin` in the backup. On the PC:

    md5sum stock/nand-backup/mtd1.bin

A match shows the open flash driver reads this chip correctly, which the
flash install depends on. A mismatch is not yet proof of a fault (the
factory bad block in that slot may be read differently), so save the
`dmesg` lines either way.

The test kernel prints a watchdog reminder at boot. If the router resets by
itself after 30 to 80 seconds, run `watchdog -t 5 /dev/watchdog` right after
the next boot.

Then, each from a fresh power-cycle: `eth.lz` (check `ip link`, plug the
WAN port into the USB adapter, `udhcpc` is not expected to get an address
in the namespace, so check link and packet counters only), `dsa.lz`
(four `lanN` ports appear, link lights follow the cable), `irq.lz`, and
finally `owrt.lz` (OpenWrt at 192.168.50.1 on the LAN ports; run
`tools/tftp-lab.sh down` first so the adapter gets an ordinary address).

## 6. Wi-Fi test (what actually works on the bench)

Notes that correct the sections above, from the first hardware sessions:

- At the bootloader prompt only the **WAN port** has Ethernet link; the LAN
  ports stay dark until an operating system configures the switch. Cable
  the PC's adapter to WAN for anything loaded by the bootloader.
- The bootloader claims 192.168.1.1. Never have the router's WAN cabled to a
  home network that uses 192.168.1.x while it sits at the prompt.
- The bootloader loads `.lz` images from the network but does not start
  them. Use the ELF images (`a.elf`, `owrt.elf`, `wifi.elf`, …) that
  `tools/mk_tftp_dir.sh` writes to `out/tftp/`:  `r 192.168.1.100:wifi.elf`
- A crash very early in boot halts instead of resetting; power-cycle.

The whole Wi-Fi run is scripted (serial on `/dev/ttyUSB0`, file server from
`sudo tools/tftp-lab.sh up`):

    port/wlshim/build.sh && cp out/wlshim/{c41shim,wlblob}.ko out/tftp/ && chmod a+r out/tftp/*
    tools/wifirun.sh logs/uart-wifi.log wifi debug=1

`wifirun.sh` reboots into `wifi.elf`, fetches the two modules, the per-unit
calibration file (`nvram.txt`) and the stock `wl` tool with its libraries
over TFTP, and loads the modules (cfg80211 first). Expected: both radios
register with cfg80211 as `phy0` (2.4 GHz) and `phy1` (5 GHz), each with one
interface named `phy0-ap0` / `phy1-ap0` (the names OpenWrt expects; the
driver itself calls them `eth2` / `eth3`, `owrtnames=0` keeps those).

Wi-Fi is then configured the normal OpenWrt way:

    wifi config                                  # writes /etc/config/wireless
    uci set wireless.default_radio0.ssid=...     # encryption=psk2, key=..., delete disabled
    uci commit wireless; wifi up
    iw dev; iw dev phy0-ap0 station dump; iwinfo

`out/tftp/uci.sh` does exactly that for both radios with a throwaway
passphrase. Diagnostics on the router console (fetch with `tftp -g -r`):

    sh dbg.sh CMD...         # run CMD; if it hangs, print the blocked tasks
    /tmp/wl -i phy0-ap0 status | chanspec | counters   # the driver's own view
    sh scan.sh phy0-ap0      # stock-tool scan: count + strongest signals
    wifi down                # take the networks off the air again

State as of 2026-12-10: under the standard OpenWrt configuration both radios
run WPA2-PSK access points (2.4 GHz HT20, 5 GHz VHT80), bridged into br-lan;
a phone associates, gets a lease and answers ping on both, and survives
`wifi down` / `wifi up` / `wifi reload`, with all four CPU cores running.
The country set in the wireless config is passed to the driver (its database
only has AU CA CN DE JP KR SG TW US; EU/EFTA/UK map to DE, anything else
keeps the driver default). Clients do use 802.11ax: the driver builds the
beacon and handles association itself (`wl sta_info` shows HE_CAP), although
`iw`/hostapd only know about HT/VHT. `iw station dump` reports signal,
rates and packet/byte counts for an access point's clients. Client mode
works too (`option mode 'sta'`, WPA2, checked against a phone hotspot on
2.4 GHz), and a radio can be switched between the two modes from the
config. A custom `macaddr` on an access point works but needs
`wifi down; wifi up` (the driver refuses an address change while up, so
`wifi reload` does not apply it). `option txpower` works (the request is
held until the radio runs; the 2.4 GHz radio does not go below 10 dBm).
An access point also starts when it is attached to no bridge.

WPA3 access point (2026-12-11): a phone joins `encryption sae` networks on
both bands (hostapd logs `auth_alg=sae`, lease, pings pass, Wi-Fi 6 rates
on 5 GHz), and `iwinfo assoclist` shows its signal. This needed the bridge
to answer the station's association request: for WPA3 the driver passes
that request up and waits for an association response frame before it
admits the station, and hostapd does not send one in this mode (switch:
`splitassoc`).

Client mode on 5 GHz (2026-12-11, phone hotspot on channels 161 and 157,
80 MHz): connects with WPA2 and with WPA3-Personal, gets a lease, 10/10
pings and 20/20 at 1400 bytes. WPA3 needed a translation in the bridge:
wpa_supplicant asks for "WPA version 3", which the driver does not know
and treats as no security; the bridge passes it as version 2 and the
driver then selects WPA3 from the SAE key type.

Radar (DFS) channels (2026-12-11): not supported. Radar detection is not
bridged, so the 16 radar channels (52-144) are disabled; "auto" then picks
among 36-48 and 149-165, and choosing a radar channel by hand fails with
"Frequency ... is not allowed". Before this, "auto" picked channel 52 and
the access point failed to start. Client mode cannot join networks on
those channels either. Also fixed: after a failed start the driver kept
beaconing its previous network on the old channel; the interface counters
were 32 bits wide and wrapped every 4 GB. The primary channel moving from
36 to 40 is hostapd's own choice (it swaps primary and secondary when
neighbours use the secondary); `option noscan 1` stops it.

Mode switching and mixed mode (2026-12-12, all confirmed with a phone):
WPA3 client on 5 GHz, then WPA3 access point on the same radio: station
joins. WPA2/WPA3 mixed (`sae-mixed`): station joins once the key management
list is SAE + WPA-PSK only; the driver's interface carries two suites, and
with OpenWrt's default three the beacon and the handshake disagree
(`/etc/uci-defaults/50-bcmbca-wl-akm` edits the Wi-Fi script). WPA2-only station on the mixed network (2026-12-16, Nintendo 3DS, 802.11g,
WPA2-PSK AES): first refused. The 3DS puts a WPS element next to the RSN
element in its association request; hostapd's handler for driver association
events takes the WPS element first and, built without WPS (wpad-basic),
validates it as RSN and drops the station without a log line (it only logs
"associated"). The shim now removes the WPS element when RSN/WPA is present
(`stripwps`, on by default); with that the 3DS joins (`auth_alg=open`, 4-way
handshake completes) next to a WPA3 laptop. The raw request was captured
with a ucode `nl80211.listener()` on NEW_STATION, since wpad-basic has its
debug messages compiled out. Not tested: reconnect with a cached key (the
phone always did a full login). Automatic channel (2026-12-14): `option channel auto` left the 2.4 GHz
access point down. Two causes. The driver shortens its channel table to what
its country allows (1 to 11 for US) and the shim only copied flags for the
entries left, so 12 to 14 stayed enabled. And the shim had no survey call, so
hostapd's selection ("ACS: Unable to collect survey data") fell back to the
last channel, 14, and gave up; on 5 GHz the same fallback happened to land on
a legal channel. Now a channel the driver no longer lists is disabled, and
`dump_survey` is answered from the driver's `chanim_stats` (noise, and the
busy shares in percent scaled to a nominal 1000 ms; the channel the radio
sat on during the scan is taken from the running statistics). `iw dev
phy0-ap0 survey dump` lists 11 channels on 2.4 GHz and 9 on 5 GHz, and both
radios start on `auto` (2.4 GHz chose 6, 6, 6, 1 over four runs from
different starting channels; 5 GHz chose 149/80).

Country retry (2026-12-14): the driver takes a new country only with no
access point up, and cfg80211 announces a change once. A change that arrived
while an access point was running was dropped for good, leaving that radio
on the driver default (`wl country` = `#a`) while `iw reg get` said US. The
shim now remembers the request and applies it before the next access point
start or connection. Seen with a laptop on 5 GHz: on `#a` the router sent
with one spatial stream (HE MCS 11, about 600 Mbit/s link rate, 250 to 300
Mbit/s iperf3 download); on US two streams (1201 Mbit/s link rate, 656
Mbit/s download). The laptop's signal was also more even between antennas
in the second run (-41/-42 against -44/-53 dBm), so part of the gain may be
placement. Upload was 410 to 450 Mbit/s, counters stay correct past 16 GB,
and a scan from the access point pauses a busy station's traffic for about
2 s without disconnecting it.

Client mode after access point use (2026-12-14): a radio that ran an
access point could keep the driver's access point role (`wl ap` = 1) after
the switch to client mode. Scans work in that state, and every connection
attempt fails in the driver with "wpaie set error (-7)" (not a station).
This was the failure first blamed on the other radio's access point. The
shim now clears the role at the type change and checks again before each
connect (`starole` switch; it logs "access point role cleared"). Test: both
radios as access points, then 2.4 GHz as WPA3 client with the 5 GHz access
point up, five Wi-Fi restarts: connected in 2 to 6 s each time, 20/20 pings.
The mode-switch stress test only checks scan results in client mode, which
is why it missed this.

Stress and soak (2026-12-12, isolated bridge, no stations): 45 mode-switch
cycles (WPA3 AP / mixed AP, then client / WPA2 AP, then WPA2 AP / off) all
came up with the right RSNXE in the beacon and no kernel complaints.
A 150-cycle run on the build with access-point scanning: 150/150, no
complaints. Unreclaimable slab at the same phase went 27140 kB (cycle 0),
27556 (cycle 75), 27628 (cycle 135): under 4 kB a cycle and flattening, with
no trend in available memory (129 to 135 MB), so not a leak worth chasing.
Six-hour soak with both networks up and 20 s of Ethernet traffic each way
every ten minutes: 36/36 samples healthy, about 5812 beacons per 595 s on
each radio throughout, 811 to 818 Mbit/s out and 882 to 941 in, available
memory 124 to 131 MB with no trend, no complaints.

Client mode status (2026-12-11, 2.4 GHz WPA2 hotspot): `iw link`,
`iw station dump` and `iwinfo` show the channel, signal and bit rate of
the connection. `iwinfo` still prints "Encryption: none" there.

LAN ports (2026-12-11): a laptop on the socket marked LAN1 gets a DHCP
lease and answers 20/20 pings at 1472 and 4000 bytes, with no receive
errors. This needed `tx-internal-delay-ps = <2000>` on the switch's
processor port; without it the processor's Ethernet port counted every
incoming frame as a checksum error. LAN1 is switch port 3, so the labels
in the device tree are in reverse order (all four sockets were checked
in turn). Throughput has not been measured.

Ethernet interrupts (2026-12-11): both ports now use their receive and
transmit interrupts instead of the 1 ms polling timer; the interrupt
counters rise with traffic and a ping from the PC on the WAN port takes
about 0.2 ms.

Throughput (2026-12-11, iperf3, gigabit adapters on both sides):

| Path | Result |
|---|---|
| Router to LAN client / back, one TCP stream | 845 / 893 Mbit/s |
| Router to WAN host / back, one TCP stream | 825 / 942 Mbit/s |
| LAN client through NAT to WAN host: up / down / 4 streams up | 771 / 748 / 728 Mbit/s |
| Router to 5 GHz client / back (80 MHz, -41 dBm) | 568 / 570 Mbit/s |
| 5 GHz both directions at once, 4 streams each, 3 minutes | 153 + 266 Mbit/s |
| Router to 2.4 GHz client / back (20 MHz, busy band) | 115 / 78 Mbit/s |
| 5 GHz client through NAT to WAN host, both directions at once, 10 minutes | 195 up + 152 down Mbit/s (24 GB moved), memory flat |

No receive errors and no kernel complaints in any run. Sending was at
first capped at 173 Mbit/s: the TX-done interrupt threshold copied from
stock (128 frames) never triggers with this driver's 8-frame window, so
every batch waited for the timeout; the threshold is now 2 frames. All
Ethernet interrupts are handled on CPU 0.

To have Wi-Fi come up at boot with no manual steps, put the modules and
the calibration file into the image (this router only, never publish it):

    port/wlshim/build.sh && port/openwrt/local-wl-overlay.sh
    make -C ~/rt-ax55-openwrt -j$(nproc) && tools/mk_tftp_dir.sh

`wifi.elf` then loads cfg80211, c41shim and wlblob by itself (boot it with
`tools/rtboot.sh wifi LOG 70`, not `wifirun.sh`), and the first boot writes
a normal `/etc/config/wireless` with both radios present but disabled.

Shim switches for bisecting (`insmod c41shim.ko name=0`): `fixht` (HT
capability fix-up), `setcs` (set the driver's chanspec at AP start),
`earlyband` (per-radio band detection before registration), `owrtnames`,
`setcountry`, `stainfo`, `downtype` (close the driver around a type change
away from access point), `splitassoc` (answer a WPA3 station's association
request on hostapd's behalf). `quietopen` (take the driver's resumed network down
when the interface opens, until hostapd starts one), `aprole` (reset the
driver's access point role when coming back from client mode; without it
no access point starts on that radio until reboot), `rsnxe` (make the
driver rebuild its beacon copy of the RSNXE at access point start; without
it WPA3 stations cannot join a radio that was a WPA3 client before),
`starole` (clear the driver's access point role when an interface
becomes a client), `apscan` (scan from a running access point through the driver's ioctl
scan), `claimdfs` (off by
default: radar channels are disabled, see below).

Scanning from a running access point (2026-12-12): the driver's cfg80211
scan entry answers "not supported" there, but its ioctl scan (WLC_SCAN, a
72-byte request without a version header on this driver, then
WLC_SCAN_RESULTS until it stops answering "not ready") works with the
network up. The shim uses that for a beaconing interface: `iw dev phy1-ap0
scan` and `iwinfo phy1-ap0 scan` list the neighbours (25 on 2.4 GHz in 1 s,
45 on 5 GHz in 2 s, same as `wl scanresults`), both networks stay up and
beacon at the normal rate afterwards. The scan always covers all channels.
`iw` returns on any radio's scan-finished event, so two `iw scan` commands
started together on both radios both return when the first radio finishes
and a new request on the second radio is then refused as busy; that is the
tool, not the driver.

`wlblob.ko`, `wl` and the libraries in `out/tftp/` contain Broadcom's code
from this router's own firmware. Use them on this router; do not upload or
share them.

Radar channels, experimental path (2026-12-16, `dfsoffload=1`): first try,
hostapd refused channel 100 ("not allowed for AP mode, flags NO-IR RADAR"):
the driver marks radar channels no-IR as well, and hostapd treats that as a
hard no. The shim now clears no-IR on radar channels when the path is on.
With that, channel 100 at 80 MHz: `DFS-CAC-START ... cac_time=60s`, the
shim sees `dfs_status` go from 1 to 2 after about 60 s,
`DFS-CAC-COMPLETED success=1`, `AP-ENABLED`, channel state "available",
and a WPA3 laptop joined (720 Mbit/s link rate shown by the laptop). Not
tested: a radar hit and the move away from the channel, so the path stays
off by default. `iw ... info` shows `txpower 31.00 dBm` on both radios on
any channel: that is the driver's user ceiling (`wl txpwr1`: 127 qdBm,
override off), not the output; `wl txpwr_target_max` gives the real target
(22 dBm on channel 100, 24.5 dBm on 2.4 GHz channel 6, country US).
Since then the shim reads `txpwr_target_max` itself and reports the smaller
of the two (switch: `realtxpwr`). On hardware (build 02b0cb79): `iw` shows
24 dBm on channel 6 and 22 dBm on channel 36 where `wl txpwr_target_max`
prints 24.50 and 22.50 per chain; the figure is rounded down to whole dBm.

Buttons (2026-12-16): a short press of reset reboots the router (OpenWrt's
`/etc/rc.button/reset`). The WPS button (GPIO 4) reaches procd: with a
logging script bound over `/etc/rc.button/wps`, two presses gave two
pressed/released pairs. Its stock action does nothing here because
wpad-basic has no WPS.

Network device names (2026-12-16): the WAN jack's device is now `wan`
(was `eth0`); the switch conduit keeps `eth1`. `bcmbca_sysport.c` takes
the name from a `label` property in the device tree. Settings kept across
an upgrade are moved over (first by a uci-defaults script, since replaced by
`/etc/init.d/wanname`, which also covers restored backups).
Confirmed on the router the same day: after `sysupgrade` the devices are
`wan` and `eth1`, `network.wan`/`wan6` point at `wan`, internet works, and
LuCI's port status and the RT-AX55 page and overview box display correctly.

Speed work (2026-12-22, iperf3, one TCP stream, 10 s runs; the WAN host
and the LAN host are two network ports of one PC, the Wi-Fi client is a
2x2 laptop on 5 GHz, 80 MHz, about -42 dBm). "Before" is the image of
2026-12-17, measured the same day.

| Path | Before | First pass | Second pass |
|---|---|---|---|
| WAN host through NAT to LAN host | 784 | 929 | 876-904 (live setting, before the build) |
| LAN host through NAT to WAN host | 776 | 844 | 848-927 (live setting, before the build) |
| LAN host to router | 865 | 842 | 937 |
| Router to LAN host | 676 | 755 | 759 |
| WAN host through NAT to 5 GHz client | - | 472-501 | 297-776, average of 23 runs about 505 |
| 5 GHz client through NAT to WAN host | - | 394-633 | 236-593 |

All in Mbit/s. What the passes are:

- First pass: the checksum is computed while a received frame is copied
  (Ethernet: `rxcsum` of `bcmbca_sysport`; Wi-Fi: `rxcsum` of `c41shim`),
  Wi-Fi receive goes through GRO on a NAPI thread (`rxgro`), Wi-Fi
  transmit takes scattered packets and fills in checksums during its one
  copy (`txsg`), and the Ethernet driver touches its ring registers once
  per batch and reclaims sent frames before it reports a full ring.
- Second pass: Wi-Fi frames to send are queued and handed to the driver
  from a second NAPI thread (`txthread`); the Ethernet ports poll again
  from a timer before turning the receive interrupt back on
  (`gro_flush_timeout` 50000, `napi_defer_hard_irqs` 2 in
  `/sys/class/net/<port>/`).

What the measurements say:

- Before, one core sat at 90-96 % in every wired test, almost all of it
  interrupt and softirq time, with up to 51000 receive interrupts a
  second. With the deferral the same paths leave that core at 55-87 %,
  and the wired figures are close to what the gigabit links carry.
- Wi-Fi download on the first pass was processor-bound: the core that
  routed the packets also carried them into the driver and sat at
  97-100 %. With `txthread` no core is above about 50 %. The speed did
  not rise by a clear amount: switching `txthread` on and off in
  alternation gave averages of 462 and 425 Mbit/s over six runs each,
  with single runs between 339 and 582 either way, so the difference is
  inside the spread.
- That spread is the radio side. During a 535 Mbit/s run the driver
  reported 1197 Mbit/s link rate, 36 % air time, about 1.4 % retries and
  no dropped frames; the netdev, softnet and IP drop counters of the
  router did not move. Keeping the Wi-Fi threads off the core that
  serves Ethernet changed nothing measurable.
- Tried and left off: software flow offloading (no difference), moving
  the Ethernet interrupts to other cores by hand (one direction up to
  802, the other down to 626).

Two clients (same day, a second 2x2 802.11ax station, a phone, next to
the laptop; each alone then gave 480-700 Mbit/s down and 350-590 up):

| Both at once, combined | Downlink OFDMA on (driver default) | Off |
|---|---|---|
| Download | 224-344, mostly about 240; the phone at times under 30 | 553, 681, 647, 608 live; 617, 678, 361, 665 after a restart with the new default |
| Upload | - | 473-519 |

The driver starts downlink OFDMA by itself once two 802.11ax stations are
associated (`wl msched`: "DL policy: AUTO", `dlofdma_users min 2`).
Setting the scheduler's policy to 0 stops that. The shim now does it at
every start of an access point interface; `dlofdma=1` of `c41shim` leaves
the driver's own choice (read when the interface is opened). The iovar's
parameter block was taken from a kprobe on the shim's ioctl entry while
the vendor's tool ran `msched policy 0` and `2`. The collapse was the
same with `txthread` on and off, and the single-client spread seen
earlier in the day was gone in these later runs.

Not measured: the stock firmware on the same bench, 2.4 GHz, more than
two clients, and long runs with the second pass.
