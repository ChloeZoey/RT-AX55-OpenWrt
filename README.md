# OpenWrt on the ASUS RT-AX55

An unofficial port of [OpenWrt](https://openwrt.org) to the ASUS RT-AX55
(AX1800, Broadcom BCM6755). It boots from the router's own flash, keeps the
stock firmware intact as a fallback, and has working Ethernet and Wi-Fi.

Versions of this port are numbered on their own (currently 0.1.0, see
[CHANGELOG.md](CHANGELOG.md)); the router shows the number and the commit
it was built from.

This is a hobby project, developed and tested on **one** router. It is not
part of OpenWrt and is not supported by OpenWrt, ASUS or Broadcom.
**Please do not contact those companies or the OpenWrt community (forum,
bug tracker, mailing lists, chat) for help with it.** They did not make
it and cannot support it. Use this repository's issue tracker instead.

> **Read this first**
>
> - **This port was mostly vibecoded with an AI model (Claude Fable 5.2).**
>   Most of the code, scripts and documentation were written by the model
>   and have had little human review. Expect mistakes, and read what a
>   script does before you let it write to your router.
> - The well-tried way to install needs a **serial adapter wired to the
>   router's circuit board**, and you have to **solder a pin header** onto
>   the board for it. A network-only installer (`install-ssh.sh`) has
>   worked **on one router only**; if it goes wrong, the serial adapter is
>   the only proven way back.
> - You have to **build the firmware yourself** on a Linux PC. No ready-made
>   image can be offered, because the Wi-Fi driver belongs to Broadcom and
>   may not be redistributed. The build takes it from ASUS's own firmware
>   download.
> - You can lose access to the router if something goes wrong. The stock
>   firmware stays in the other firmware slot and has always come back in
>   testing, but nobody can promise that for your unit.

## What works

| Area | State |
|---|---|
| Boot from flash, stock firmware kept in slot 1 | works |
| Ethernet: WAN port and four LAN ports | works |
| Wi-Fi 2.4 GHz and 5 GHz, access point | works (WPA2, WPA3, mixed) |
| Wi-Fi client mode | works |
| Web interface (LuCI), SSH | works |
| Settings that survive reboots and upgrades | works |
| `sysupgrade` (upgrading OpenWrt from OpenWrt) | works |
| Factory reset (button and `firstboot`), failsafe | works |
| Front LEDs, including red WAN for "no internet" | works |
| LEDs off switch, WPS button as LED or Wi-Fi switch, own web page | works, see [INSTALL.md](INSTALL.md#rt-ax55-extras) |
| Going back to the stock firmware and returning | works, see [INSTALL.md](INSTALL.md) |

For how this compares with the stock firmware in features, security and
privacy, see [docs/comparison.md](docs/comparison.md).

## What does not work, or is untested

- **5 GHz radar (DFS) channels 52-144** are switched off. Only 36-48 and
  149-165 can be used. An experimental implementation exists
  (`dfsoffload` module parameter): on one test the access point came up
  on channel 100 after the 60 s radar check, but its reaction to a real
  radar signal has never been tested, so it stays off.
- **Speed**: the vendor's packet accelerators do not exist here, so all
  traffic goes through the normal Linux network stack and uses more of
  the processor than stock does. Measured on one router with one TCP
  stream: about 900 Mbit/s routed between WAN and a wired client, and
  roughly 350-750 Mbit/s to a 5 GHz laptop a few metres away, varying
  from run to run; two such devices downloading at once shared about
  600 Mbit/s. The stock firmware was not measured for comparison.
- **Any boot of the stock firmware erases OpenWrt's settings** (stock
  reformats the partition they live in). Keep a settings backup.
- Only firmware version **3.0.0.4.386_53370** has been used as the source
  of the Wi-Fi driver. Other versions may or may not work.
- Only hardware version **1.0 (HwId B)** has been tested.
- WPS does not work: the WPS button is seen by OpenWrt, but the image's
  access point program (wpad-basic) is built without WPS. AiMesh and other
  ASUS features do not exist in OpenWrt.
- The guided installer `install.sh` was assembled from commands that were
  each run by hand during development; the script as a whole has not yet
  been run on a router.

## How it works

The stock firmware's Wi-Fi driver (`wl`) only exists as a binary built for
Linux 4.1. This port loads that same binary on a current kernel behind a
GPL compatibility layer (`port/wlshim`) that translates between the old
kernel interfaces the driver expects and the new ones. Everything else
(Ethernet, flash, LEDs, buttons) uses open drivers, some written for this
port from Broadcom's GPL sources.

The router has two firmware slots. OpenWrt is installed into slot 2 with a
higher sequence number than the stock firmware in slot 1, so the boot ROM
picks it; lowering that number gives the router back to stock.

## Getting started

Everything is in **[INSTALL.md](INSTALL.md)**. In short:

    tools/import-stock.sh RT-AX55_firmware.w calibration.nvm
    ./build.sh
    sudo tools/tftp-lab.sh up
    ./install.sh

or, without a serial adapter (experimental), `./install-ssh.sh` in place of
the last two lines.

## Repository layout

| Path | Content |
|---|---|
| `build.sh`, `install.sh` | one-command build and guided installation |
| `install-ssh.sh` | installation over the stock firmware's SSH (worked on one router) |
| `port/openwrt/` | the OpenWrt target (`bcmbca`), kernel patches, board files |
| `port/dts/` | device trees |
| `port/drivers/` | Ethernet and Wi-Fi host drivers written for this port |
| `port/wlshim/` | the compatibility layer around the vendor Wi-Fi driver |
| `port/initramfs/` | scripts that run on the router during installation |
| `tools/` | image tools, serial console helper, emulator tests |
| `docs/development/` | the working notes kept during the port, unedited |

## What is not in this repository, and why

Nothing from ASUS's or Broadcom's firmware is included: no Wi-Fi driver, no
boot loader, no firmware image, no calibration data. The build takes these
from files you supply and keeps them, and everything built from them,
under `stock/` and `out/`, which git ignores. **Do not publish those
directories or the images you build.**

## License

The port's own code is licensed under the GNU General Public License,
version 2 (see [LICENSE](LICENSE)). Files derived from Broadcom's GPL
sources say so in their headers.

ASUS and Broadcom are trademarks of their owners. This project is not
affiliated with either company or with the OpenWrt project.

**Do not ask ASUS, Broadcom or the OpenWrt project and its community for
help with this port.** None of them had any part in it, and a router
running it is outside what they support. Questions and bug reports belong
in this repository's issue tracker.
