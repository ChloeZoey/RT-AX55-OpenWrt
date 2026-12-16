#!/bin/bash
# Build a throwaway include tree for the vendor's GPL 4.1.52 kernel headers,
# configured exactly like the stock kernel, so old structure layouts can be
# computed with a compiler instead of guessed.  Nothing here is built into
# the shim; the output is only used to generate c41_offsets.h.
#
#   k41/setup.sh WORKDIR [OPENWRT_DIR]
#
# Needs: stock/device-info/stock-kernel-4.1.52.config (extracted from the
# stock kernel image), network access for the sparse clone, and the OpenWrt
# toolchain for an ARM compiler.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
W=${1:?workdir}
OWRT=${2:-$HOME/rt-ax55-openwrt}
TC=$(ls -d "$OWRT"/staging_dir/toolchain-arm_* | head -1)
CC=$TC/bin/arm-openwrt-linux-gcc
mkdir -p "$W"; cd "$W"

REL=release/src-rt-5.02axhnd.675x
if [ ! -d vk ]; then
	# The headers must be the generation the firmware's modules were built
	# from.  The RT-AX55 GPL drop mirrored at AkiSakurai/asuswrt (branch
	# RT-AX55) is older than the shipped binaries: its sk_buff lacks in_dev
	# and its gbpm table is two hooks short.  The same SDK's kernel in
	# asuswrt-merlin.ng matches what wl.ko uses (checked on hardware).
	git clone -q --filter=blob:none --sparse --depth 1 -b "${K41_BRANCH:-main}" \
		"${K41_REPO:-https://github.com/RMerl/asuswrt-merlin.ng.git}" vk
	git -C vk sparse-checkout set --no-cone \
		"/$REL/kernel/linux-4.1/include/" \
		"/$REL/kernel/linux-4.1/arch/arm/include/" \
		"/$REL/bcmdrivers/opensource/include/" \
		"/$REL/shared/opensource/include/"
fi
V=$W/vk/$REL; K=$V/kernel/linux-4.1; G=$W/k41gen
rm -rf "$G"
mkdir -p "$G/include/generated/uapi/linux" "$G/arch/arm/include/generated/asm" \
	"$G/arch/arm/include/generated/uapi/asm"

awk -F= '/^CONFIG_/{k=$1; v=substr($0,length(k)+2);
	if(v=="y")print "#define "k" 1"; else if(v=="m")print "#define "k"_MODULE 1";
	else print "#define "k" "v}' \
	"$ROOT/stock/device-info/stock-kernel-4.1.52.config" > "$G/include/generated/autoconf.h"
printf '#define NR_PAGEFLAGS 21\n#define MAX_NR_ZONES 2\n#define NR_CPUS_BITS 2\n#define SPINLOCK_SIZE 4\n' \
	> "$G/include/generated/bounds.h"
printf '#define LINUX_VERSION_CODE 262452\n#define KERNEL_VERSION(a,b,c) (((a) << 16) + ((b) << 8) + (c))\n' \
	> "$G/include/generated/uapi/linux/version.h"
echo '#define UTS_RELEASE "4.1.52"' > "$G/include/generated/utsrelease.h"
for h in $(grep -h '^generic-y' "$K/arch/arm/include/asm/Kbuild" | sed 's/.*+= *//'); do
	echo "#include <asm-generic/$h>" > "$G/arch/arm/include/generated/asm/$h"; done
for h in $(grep -h '^generic-y' "$K/arch/arm/include/uapi/asm/Kbuild" 2>/dev/null | sed 's/.*+= *//'); do
	echo "#include <asm-generic/$h>" > "$G/arch/arm/include/generated/uapi/asm/$h"; done

cat > "$G/k41cc.sh" <<EOF
#!/bin/sh
export STAGING_DIR=$TC
exec $CC -g ${K41_OPT:--O1} -nostdinc -isystem $($CC -print-file-name=include) \\
 -I$K/arch/arm/include -I$G/arch/arm/include/generated -I$G/arch/arm/include/generated/uapi \\
 -I$K/arch/arm/include/uapi -I$K/include -I$G/include -I$K/include/uapi -I$G/include/generated/uapi \\
 -I$V/bcmdrivers/opensource/include/bcm963xx -I$V/shared/opensource/include/bcm963xx \\
 -include $K/include/linux/kconfig.h -D__KERNEL__ -DMODULE -D__LINUX_ARM_ARCH__=7 \\
 -march=armv7-a -marm -mabi=aapcs-linux -mno-thumb-interwork -msoft-float -Uarm -std=gnu89 \\
 -fno-strict-aliasing -fno-common -fno-pic -w '-DKBUILD_STR(s)=#s' \\
 '-DKBUILD_BASENAME="probe"' '-DKBUILD_MODNAME="probe"' "\$@"
EOF
chmod +x "$G/k41cc.sh"
"$G/k41cc.sh" -c "$HERE/probe.c" -o "$G/probe.o"
# sanity: these two sizes are visible in the shipped wl.ko section table
gdb -batch -ex 'print sizeof(struct module)' -ex 'print sizeof(struct kernel_param)' "$G/probe.o"
echo "expect 336 and 16.  Object with full 4.1 type info: $G/probe.o"
