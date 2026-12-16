# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/image.mk

# Broadcom CFE kernel container; see cfe-lz.py
define Build/cfe-lz
	python3 ./cfe-lz.py $@ $@.new
	mv $@.new $@
endef

define Device/Default
  PROFILES = Generic $$(DEVICE_NAME)
  KERNEL_NAME := zImage
  DEVICE_DTS_DIR := $(DTS_DIR)/broadcom
  KERNEL := kernel-bin | append-dtb | cfe-lz
  KERNEL_INITRAMFS := kernel-bin | append-dtb | cfe-lz
  KERNEL_INITRAMFS_SUFFIX := .lz
  BLOCKSIZE := 128k
  PAGESIZE := 2048
endef

# The flashable form is not built here: a firmware slot needs the vendor's
# second-stage bootloader (cferam.000) next to the kernel, which has to come
# from the owner's own flash backup. tools/mk_slot_files.sh in the port tree
# combines that with the kernel.lz artifact below.
define Device/asus_rt-ax55
  DEVICE_VENDOR := ASUS
  DEVICE_MODEL := RT-AX55
  DEVICE_DTS := bcm6755-asus-rt-ax55-dsa
  DEVICE_PACKAGES := kmod-dsa-rtl8365mb
  IMAGES := kernel.lz rootfs.squashfs
  IMAGE/kernel.lz := append-kernel
  IMAGE/rootfs.squashfs := append-rootfs | pad-to $$(BLOCKSIZE)
endef
TARGET_DEVICES += asus_rt-ax55

$(eval $(call BuildImage))
