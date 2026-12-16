#!/bin/bash
# rtboot.sh NAME LOG [SECONDS]: reboot the running test kernel (if any),
# stop at the bootloader and network-boot out/tftp/NAME.elf.
cd "$(dirname "$0")/.."
N=$1; L=$2; T=${3:-40}
# AT_CFE=1: the machine is already waiting at the bootloader prompt
if [ -z "$AT_CFE" ]; then
python3 tools/cfe-console.py send "$L" 1 "" "echo b > /proc/sysrq-trigger; reboot -f" >/dev/null
# never type further commands unless the bootloader prompt was reached
python3 tools/cfe-console.py break "$L" ${BREAK_WAIT:-60} || { echo "bootloader prompt not reached"; exit 1; }
fi
python3 tools/cfe-console.py send "$L" "$T" "r 192.168.1.100:$N.elf"
