# Changes

Versions of this port (see `docs/updating.md`, "Versions"). They are
separate from OpenWrt's and ASUS's version numbers.

## 0.1.0 (not yet tagged)

First numbered version. State on 2026-12-22, on OpenWrt `main` r39419,
kernel 6.18.67:

- Boots from flash next to the stock firmware; `sysupgrade` keeps settings
  and works out the boot sequence numbers from the stock slot.
- Ethernet (WAN device is named `wan`), Wi-Fi access point and client on
  both bands with WPA2, WPA3 and mixed mode; stations that send a WPS
  element with their request (Nintendo 3DS) can join.
- Front LEDs like stock, a switch to turn them off, a choice of what the
  WPS button does, and an RT-AX55 page in the web interface.
- Own version number shown in the web interface, at login and by
  `rtax55-version`.
- Optional update reminder: the router can check this repository's
  `VERSION` once a day and say so in the web interface (off by default).
- Experimental and off: 5 GHz radar channels (`dfsoffload`).
- `install-ssh.sh` (installation from the stock firmware over SSH, no
  serial adapter) has worked on one router, start to finish, as has
  switching to the stock firmware with `rtax55-boot-stock` and its button
  in the web interface.
- Settings from before the WAN device was renamed (an old backup) are
  corrected at every start, not only after an upgrade.
- The transmit power shown is the radio's real target on the current
  channel, no longer the 31 dBm ceiling.
- Speed work in the Ethernet driver and the Wi-Fi layer (checksums folded
  into the receive copies, GRO for Wi-Fi, Wi-Fi transmit from its own
  thread, deferred Ethernet receive interrupts). Routed WAN-to-LAN speed
  with one TCP stream went from about 780 to about 900 Mbit/s on the test
  router. Each change has a switch; see
  `docs/development/serial-sessions.md`.
- Downlink OFDMA is switched off (`dlofdma` of `c41shim` turns it back
  on): with two Wi-Fi 6 devices downloading at once it cut their combined
  speed from about 600 to about 250 Mbit/s.
- Not yet run on hardware: `install.sh` end to end, `rtax55-boot-stock
  --openwrt`, ASUS's rescue mode as a way back.
