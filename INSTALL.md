# Installing OpenWrt on the ASUS RT-AX55

Plan for an afternoon. Most of the time is the PC compiling by itself.

**Difficulty:** you need to open the router, solder a pin header onto its
circuit board, connect three wires to it, and type commands in a Linux
terminal. If that is new to you, read the whole page once before starting.

There is also a way without opening the router, over the network. It is
newer and has worked on one router only: see
[Without a serial adapter](#without-a-serial-adapter-experimental). For it
you need neither the serial adapter nor the soldering iron below.

**Safety net:** until step 5 writes to the router, switching it off and on
brings the stock firmware back. After that, the stock firmware is still
there in the other firmware slot (see "Going back to stock").

## What you need

- An ASUS RT-AX55, hardware version 1.0, running stock firmware
  **3.0.0.4.386_53370**. Update or downgrade to exactly that version in the
  ASUS web interface first; it is the only one this port was developed on.
- A PC running Linux with about 20 GB of free disk space.
- A **3.3 V USB serial adapter** (often sold as "USB to TTL", with a
  CP2102, CH340 or FT232 chip) and three jumper wires. **Not** an RS-232
  adapter and not a 5 V one: either can destroy the router's serial port.
- A soldering iron, solder and a 4-pin header strip (2.54 mm pitch): the
  router's serial port has no header fitted, so you solder one on.
- A network port on the PC that you can dedicate to the router for an hour.
  A USB network adapter is ideal, because your normal connection keeps
  working.
- A network cable.

## Step 1: save your router's calibration file

Every router has a small file with its own radio calibration and MAC
addresses. OpenWrt needs it, and it cannot be recreated, so copy it off the
router and keep it somewhere safe.

1. In the ASUS web interface go to **Administration > System**, set
   **Enable SSH** to "LAN only" and apply.
2. On the PC, with `admin` replaced by your router login name:

       ssh admin@192.168.50.1 'cat /mnt/nvram/nvram.nvm' > calibration.nvm

   It asks for your router password. The file should be a few kilobytes.
   If the command fails or the file is empty, you can still continue
   without it (leave it off the `import-stock.sh` command in step 3):
   OpenWrt then reads the calibration from the router's flash each time it
   starts. Having your own copy is still the safer choice.

**Never share this file**; it identifies your router.

## Step 2: get the stock firmware file

Download firmware **3.0.0.4.386_53370** for the RT-AX55 from ASUS's
support site and unzip it. You get a file ending in `.w`. It is only read
on the PC to take the Wi-Fi driver out of it; it is not flashed.

## Step 3: build

Install OpenWrt's build requirements for your distribution (compiler,
`git`, `python3`, `squashfs-tools` and so on), as listed at
<https://openwrt.org/docs/guide-developer/toolchain/install-buildsystem>.
Also install a TFTP server: the package is called `tftp-server` on Fedora
and `tftpd-hpa` on Debian and Ubuntu.

Then, in this project's directory:

    tools/import-stock.sh /path/to/RT-AX55_3.0.0.4_386_53370-xxxx.w /path/to/calibration.nvm
    ./build.sh

The first build downloads OpenWrt and compiles everything, which takes one
to two hours. When it prints "Done", the firmware is in `out/`.

The files in `out/` and `stock/` contain Broadcom's and ASUS's code and
your calibration. They are for your router only. Do not upload them.

## Step 4: connect the serial adapter

Unplug the router's power. Open the case and find the row of four serial
contacts on the circuit board.

**You will need to solder.** The board comes without a pin header: the
serial port is only four empty solder points. Solder a 4-pin header (2.54
mm pitch) onto them, or at least three wires, before you can connect the
adapter.

> The contacts' position and pin order are not documented in this guide
> yet. Until they are, identify the pins with a multimeter or from photos
> of the RT-AX55 board on the OpenWrt forum or wiki before connecting
> anything.

Connect three wires:

| Router | Adapter |
|---|---|
| GND | GND |
| TX | RX |
| RX | TX |

Leave the router's 3.3 V pin **unconnected**. The settings are 115200
baud, 8N1, no flow control; the installer sets them itself.

Plug the adapter into the PC. It should appear as `/dev/ttyUSB0`. If your
user may not open it, run `sudo usermod -aG dialout $USER` and log out and
in again.

## Step 5: install

1. Cable the PC's spare network port to the router's **blue WAN port**.
   Unplug everything else from the router, **especially your home
   network**: while it is being installed the router uses the address
   192.168.1.1 and would knock a home network with the same address range
   offline.
2. Start the small file server the router downloads from:

       sudo tools/tftp-lab.sh up

   It moves the USB network adapter into a sealed-off network of its own,
   so nothing else on your PC is affected. If you use a built-in port
   instead of a USB adapter, give its name: `sudo IF=enp3s0 tools/tftp-lab.sh up`.
3. Run the installer and follow what it says:

       ./install.sh

   It asks you to switch the router off and on, then works by itself for a
   few minutes. It asks before it writes anything, checks every byte it
   wrote, and tells you plainly if a step fails and what state the router
   is in.

When it prints "Finished":

    sudo tools/tftp-lab.sh down

## Step 6: first setup

1. Move the PC's cable to a **yellow LAN port**.
2. Open <http://192.168.50.1> and log in as `root` with an empty password.
3. Set a password at once (**System > Administration**).
4. Wi-Fi is off after installation. Switch it on under **Network >
   Wireless**: edit each of the two radios, give the network a name, choose
   WPA2/WPA3 and a password, then Save & Apply. Set your country code on
   both radios.
5. Now connect the WAN port to your modem or existing network.
6. Save your settings to the PC and keep the file:

       ssh root@192.168.50.1 'sysupgrade -b -' > rt-ax55-settings.tgz

You can unplug the serial adapter and close the case. Consider leaving the
three wires attached and tucked inside: the serial console is the way back
in if a setting ever locks you out.

## Without a serial adapter (experimental)

`install-ssh.sh` installs over the network from the running stock
firmware, replacing steps 4 and 5: no adapter, no opening the case.

**It has worked on one router** (2026-12-16; the last of three runs went
from start to "Finished" without a stop), after four faults that only
showed on real hardware were fixed. That router's spare slot had
held OpenWrt before; a spare slot that still holds an older ASUS firmware
has only been tried in a simulation. If OpenWrt then failed to start, the
ways back would be ASUS's rescue mode (see "If something goes wrong";
untried with this port) or the serial console. So it is still best for
people who have an adapter in the drawer, and reports are welcome.

1. Do steps 1 to 3 (SSH stays enabled in the ASUS web interface; the TFTP
   server of step 3 is not needed).
2. Connect the PC to a yellow LAN port with a cable. Unplug the blue WAN
   port.
   - **PC with one network port:** it is offline while it is plugged into
     the router, so finish step 3 (the build) first.
   - **PC with two ports** (for example a USB network adapter): leave one
     on your home network and plug the other into the router. The port to
     the router gets a 192.168.50.x address by itself. If your home
     network uses 192.168.50.x as well, unplug the PC from it for the
     installation.

   The installer says which port it uses, and stops with an explanation
   if the PC is not on the router's network.
3. Look first; this changes nothing on the router:

       ./install-ssh.sh check

4. Install:

       ./install-ssh.sh

It asks for your router login and password once, checks that the router
is suitable, copies the files, and asks before writing, before restarting
and before formatting the settings partition. It refuses, with the reason,
if the stock firmware runs from the second firmware slot or the spare slot
is empty; in both cases installing the stock firmware once more from the
ASUS web interface should fix that.

If it stops after OpenWrt has started (it says so), the settings
partition is not set up yet and OpenWrt would forget its settings at the
next restart. Finish with:

    ./install-ssh.sh finish

Then continue with step 6.

## The lights

| LED | Meaning |
|---|---|
| Power | on while the router runs |
| WAN blue | cable connected and the internet answers |
| WAN red | no cable, or no internet |
| LAN | a cable is connected to one of the LAN ports |
| 2.4G / 5G | that Wi-Fi network is on; flickers with traffic |

## RT-AX55 extras

A few settings exist only in this port. In the web interface they are on
**System → RT-AX55**, and the **Status → Overview** page has an "RT-AX55"
box that shows the current LED and button state.
Each one also has a command (log in with `ssh root@192.168.50.1`).

**Switch the front LEDs off.** All five LEDs go dark and stay dark after a
restart, until you switch them on again.

- Web: tick *Switch all front LEDs off*, then *Save & Apply*. The change
  shows a few seconds later.
- Command: `rtax55-leds off`, `rtax55-leds on`, `rtax55-leds toggle`,
  `rtax55-leds status`

**Choose what the WPS button does.** This image has no WPS, so out of the
box the button does nothing.

| Choice | A press of the button |
|---|---|
| `wps` (standard) | OpenWrt's WPS handling; nothing in this image |
| `leds` | switches the front LEDs off / on |
| `wifi` | switches both Wi-Fi radios off / on |
| `none` | nothing |

- Web: *A press of the WPS button*, then *Save & Apply*.
- Command: `uci set system.wpsbutton.action=leds; uci commit system`
  (works from the next press)

**WAN LED test addresses.** The WAN LED is blue while one of three public
addresses answers a ping every 10 seconds. Both can be changed.

- Web: *Test addresses* and *Seconds between tests*.
- Command: `uci set system.wanled.hosts='1.1.1.1 9.9.9.9'`,
  `uci set system.wanled.interval=30`, `uci commit system`,
  `/etc/init.d/wanled restart`

**LAN LED ports.** Which ports light the LAN LED (all four by default).

- Web: *Ports*.
- Command: `uci set system.lanled.ports='lan1 lan2'; uci commit system;
  /etc/init.d/lanled restart`

**Firmware slots.** The page shows the sequence numbers of the ASUS slot
and the OpenWrt slot and has two buttons, *Start stock firmware next* and
*Start OpenWrt next*. They do the same as `rtax55-boot-stock` and
`rtax55-boot-stock --openwrt`; `rtax55-boot-stock --show` only prints the
numbers. Read [Going back to stock](#going-back-to-stock) before using
them: the stock firmware erases OpenWrt's settings when it starts.

**Which version is this?** The port has its own version number, next to
the git commit the image was built from.

- Web: the "Version" block at the top of *System → RT-AX55*, and the
  "RT-AX55" box on *Status → Overview*.
- Command: `rtax55-version` (it is also printed when you log in)

**Update reminder.** The router can ask this project's repository once a
day whether a newer version exists and tell you on the *Status → Overview*
page. It reads one small file (`VERSION`); it never downloads or installs
anything. It is switched off until you switch it on, and it only knows
where to ask if the image was built from a GitHub copy of the project
(`git clone` from GitHub); otherwise give it the address yourself.

- Web: *Update reminder* on *System → RT-AX55*: tick *Check once a day*;
  *Check now* asks right away.
- Command: `uci set system.updatecheck.enabled=1; uci commit system;
  reload_config` to switch it on, `rtax55-update-check` to ask now,
  `rtax55-update-check --status` to see the last answer.

A newer version shows as a highlighted "Update available" notice on both
of those pages. When it reports a newer version: on your PC run `git pull` and
`./build.sh` in the project folder, then upgrade as described under
[Upgrading later](#upgrading-later).

The reset button is OpenWrt's standard one: a short press restarts the
router, holding it for five seconds or more erases all settings.

## Upgrading later

Build again (`git pull`, then `./build.sh`; this takes minutes), then with
the PC on a LAN port:

    scp -O out/install/rt-ax55-sysupgrade.bin root@192.168.50.1:/tmp/
    ssh root@192.168.50.1 sysupgrade /tmp/rt-ax55-sysupgrade.bin

Settings are kept. No serial cable is needed. If power fails during the
upgrade, the router starts the stock firmware instead of a half-written
OpenWrt; install again from step 5, or with `./install-ssh.sh`.

## Recovering from a bad setting

- **Factory reset:** hold the reset button for more than five seconds
  while the router is running. It erases OpenWrt's settings and restarts.
  (A short press only restarts the router.)
- **Failsafe mode:** with the serial console attached, press `f` and Enter
  when the boot messages say so. You get a shell where `firstboot` resets
  the settings. The router also answers on LAN port 1 at 192.168.1.1 in
  this mode.

## Going back to stock

The stock firmware is still in firmware slot 1. In the web interface,
press *Start stock firmware next* on **System → RT-AX55** and restart the
router. Or log in to OpenWrt (SSH or the serial console) and run:

    rtax55-boot-stock
    reboot

Either one tells the router to start the stock firmware next time; it
changes one number in OpenWrt's own slot and does not touch the stock
slot. To change your mind before restarting: *Start OpenWrt next*, or
`rtax55-boot-stock --openwrt` (this way back has not been tried on a
router yet).

Know before you do this:

- **The stock firmware erases OpenWrt's settings** the first time it
  starts. Take a settings backup first.
- **Coming back to OpenWrt** means installing again: `./install-ssh.sh`
  over the network (this is how it was tested), or `./install.sh` with the
  serial cable. Then restore your settings backup under **System > Backup /
  Flash Firmware**.
- The stock firmware starts with the settings it had before, and its own
  firmware update would write into the slot OpenWrt was in.

## If something goes wrong

- **`install.sh` says the bootloader prompt was not reached:** the serial
  wiring is the usual cause. Swap the RX and TX wires and try again.
- **"could not reach the PC" / command status -18:** the cable must be in
  the blue WAN port, and `sudo tools/tftp-lab.sh up` must be running.
- **The router seems dead after a failed step:** switch it off and on. The
  boot ROM picks whichever slot is complete, which is the stock firmware
  unless the installation finished.
- **OpenWrt does not start and you have no serial console:** the boot
  loader has ASUS's rescue mode built in, and OpenWrt's slot uses that
  same boot loader. Hold the reset button while switching the router on
  until the power light blinks slowly, then use ASUS's "Firmware
  Restoration" tool, or a browser at 192.168.1.1 with the PC set to a
  fixed 192.168.1.x address, to upload the stock firmware file. **This has
  not been tried with this port**; it is the documented ASUS procedure
  and the code for it is present in the boot loader.
- **Your home network lost its internet during the installation:** the
  router was connected to it. Unplug that cable; see step 5.

`install.sh` keeps a complete log of the serial console under `logs/`.
Look through it before sharing: it contains your router's MAC addresses.
