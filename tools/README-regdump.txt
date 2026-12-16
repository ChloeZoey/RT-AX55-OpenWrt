Run from the PC (router on stock firmware, SSH enabled). Read-only.

The helper must be named "busybox" (it picks its function from its own file
name), and the script is run by that busybox's shell, not the router's own
sh, which crashed on it.

  ssh USER@192.168.50.1 'cat > /tmp/busybox && chmod +x /tmp/busybox' < busybox-armv7l
  ssh USER@192.168.50.1 '/tmp/busybox devmem 0xff800000 32'          # quick test, prints one hex word
  ssh USER@192.168.50.1 '/tmp/busybox ash -s' < tools/regdump.sh > stock/device-info/regdump-wan-unplugged.txt

Then plug a live cable into the WAN port, wait for link, and repeat the last
line into regdump-wan-linked.txt. /tmp is RAM, so nothing persists on the router.

USER is the login name set in the ASUS web interface. busybox-armv7l is a
static ARM busybox binary (for example from busybox.net's binaries directory).
