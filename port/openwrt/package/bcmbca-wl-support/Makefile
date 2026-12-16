# Support glue for running the vendor Broadcom wl driver behind the c41shim
# compatibility layer.  The driver modules themselves are not packaged here
# (they contain the vendor's code and stay on the owner's device); this only
# pulls in what they need and makes hostapd get built with 802.11ac/ax.
include $(TOPDIR)/rules.mk

PKG_NAME:=bcmbca-wl-support
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

include $(INCLUDE_DIR)/package.mk

define Package/bcmbca-wl-support
  SECTION:=kernel
  CATEGORY:=Kernel modules
  SUBMENU:=Wireless Drivers
  TITLE:=Broadcom BCA wl driver shim support
  DEPENDS:=@TARGET_bcmbca +kmod-cfg80211 +@DRIVER_11AC_SUPPORT +@DRIVER_11AX_SUPPORT
  PKGARCH:=all
endef

define Package/bcmbca-wl-support/description
  Loads cfg80211 at boot and enables 802.11ac/ax in hostapd for the
  Broadcom wl driver running behind the c41shim compatibility layer.
endef

define Build/Compile
endef

define Package/bcmbca-wl-support/install
	$(INSTALL_DIR) $(1)/etc/modules.d
	echo cfg80211 > $(1)/etc/modules.d/20-cfg80211-wl
	$(INSTALL_DIR) $(1)/etc/uci-defaults
	$(INSTALL_BIN) ./files/wl-akm.defaults $(1)/etc/uci-defaults/50-bcmbca-wl-akm
endef

$(eval $(call BuildPackage,bcmbca-wl-support))
