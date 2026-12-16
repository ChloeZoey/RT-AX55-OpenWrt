# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk

ARCH:=arm
BOARD:=bcmbca
BOARDNAME:=Broadcom BCA ARMv7 (BCM47622/BCM6755)
FEATURES:=squashfs nand ramdisk gpio
CPU_TYPE:=cortex-a7
CPU_SUBTYPE:=neon-vfpv4
SUBTARGETS:=generic

KERNEL_PATCHVER:=6.18

define Target/Description
	Build firmware images for Broadcom BCA Wi-Fi SoCs with ARMv7 CPUs
	(BCM47622 family, e.g. BCM6755) that boot through CFE.
endef

include $(INCLUDE_DIR)/target.mk

KERNELNAME:=zImage dtbs

DEFAULT_PACKAGES += kmod-gpio-button-hotplug

$(eval $(call BuildTarget))
