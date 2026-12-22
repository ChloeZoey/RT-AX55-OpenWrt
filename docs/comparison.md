# Stock firmware or this port?

A comparison of the ASUS stock firmware and this OpenWrt port on the
RT-AX55: features, security and privacy. Written 2026-12-16 for port
version 0.1.0.

Where the facts come from:

- Version numbers of the stock firmware were read from the files of
  ASUS firmware 3.0.0.4.386_53370. Other stock versions differ.
- Version numbers of the port are those of the 0.1.0 image (OpenWrt
  `main` r39419).
- What the ASUS services send over the network was **not measured** for
  this comparison. The table names the programs the firmware contains;
  what they do when switched on is described from ASUS's and Trend
  Micro's public descriptions.

In short: stock is faster and has more ready-made features. The port
runs much newer software and contacts nobody by default, but it gets
fixes only when you rebuild it, and it is a hobby project that nobody
has audited.

In the tables, 🟢 marks the better side of a row, 🔴 the worse one, and
⚪ a row with no clear winner. The marks are this project's own judgement.

## Features

| | Stock ASUS | This port |
|---|---|---|
| Wi-Fi speed | 🟢 full AX1800 rates, using the vendor's packet accelerators | 🔴 no accelerators: roughly 350-750 Mbit/s to one 5 GHz laptop, varying from run to run; stock not measured for comparison |
| Wired routing speed | 🟢 accelerated | ⚪ about 900 Mbit/s through NAT with one TCP stream, at high processor load; stock not measured for comparison |
| 5 GHz channels | 🟢 all, including radar (DFS) channels | 🔴 36-48 and 149-165; radar channels experimental and off |
| Wi-Fi security modes | ⚪ WPA2, WPA3, mixed, WPS | ⚪ WPA2, WPA3, mixed; no WPS |
| Mesh | 🟢 AiMesh | 🔴 none (OpenWrt's own mesh options are untested here) |
| Phone app, remote access | 🟢 ASUS Router app, DDNS | 🔴 none; web interface and SSH from the LAN |
| Parental controls, AiProtection, QoS | 🟢 built in | 🔴 not included; OpenWrt alternatives must be installed or built |
| VPN | 🟢 OpenVPN, PPTP and IPsec built in | 🔴 not in the image; anything that needs a kernel module (WireGuard, for one) has to be built into the image |
| Firewall, VLANs, routing, DNS | 🔴 a fixed set of options | 🟢 fully configurable |
| Extra software | 🔴 none | 🟢 OpenWrt's package repository, for programs that need no kernel module |
| LEDs and button | ⚪ LEDs off, WPS button | ⚪ LEDs off; the WPS button can switch the LEDs or Wi-Fi |

## Security

| | Stock ASUS | This port |
|---|---|---|
| Linux kernel | 🔴 4.1.52; that series left upstream support in 2018 and is patched by ASUS alone | 🟢 6.18.67, a current long-term series |
| Encryption library | 🔴 OpenSSL 1.1.1t (February 2023; the 1.1.1 series ended support in September 2023) | 🟢 OpenSSL 3.5.10 |
| Base tools | 🔴 BusyBox 1.24.1 (2016) | 🟢 BusyBox 1.38.0 |
| Who ships fixes | 🟢 ASUS; the router checks for updates itself | 🔴 nobody automatically: rebuild and upgrade yourself ([updating.md](updating.md)) |
| Who has looked at it | 🟢 a vendor security team; ASUS routers are also a regular target of router malware | 🔴 one hobby port, mostly written by an AI model, tested on one router, on an OpenWrt development snapshot and not a stable release |
| Wi-Fi driver | 🟢 Broadcom's closed driver | 🔴 the same closed driver, behind this port's compatibility layer, which runs in the kernel and has had no outside review |
| Services reachable | 🔴 web interface, plus UPnP, LAN discovery, cloud and VPN services depending on settings | 🟢 web interface, SSH, DNS and DHCP on the LAN; nothing open to the internet |

Neither side wins outright. The port's software is years newer and far
less of it listens on the network. Against that, its own kernel code is
unaudited, and it is only as up to date as your last rebuild.

## Privacy

| | Stock ASUS | This port |
|---|---|---|
| Vendor cloud | 🔴 contains ASUS remote-access, notification and AWS IoT clients (`aaews`, `mastiff`, `nt_center`, `awsiot`) | 🟢 none |
| Traffic inspection | 🔴 contains the Trend Micro engine (`wred`, `bwdpi`); with its features switched on, data about your traffic goes to Trend Micro under their terms | 🟢 none |
| Contact with the maker | 🔴 firmware update checks, signature updates | 🟢 none |
| Accounts | 🔴 an ASUS account for the app and remote features | 🟢 none |

What the port does send by itself:

- **WAN LED test.** To choose between blue and red, the router pings
  1.1.1.1, 8.8.8.8 and 9.9.9.9 every ten seconds. Cloudflare, Google and
  Quad9 can see from that that your address is online. Change the
  addresses or the interval on *System → RT-AX55* (see
  [INSTALL.md](../INSTALL.md#rt-ax55-extras)).
- **Time.** OpenWrt asks its public NTP pool for the time.
- **Packages.** Only when you install or update packages yourself.
- **Update reminder.** Only if you switch it on: once a day the router
  fetches the `VERSION` file of this project from GitHub, which shows
  GitHub your address. It is off by default.
