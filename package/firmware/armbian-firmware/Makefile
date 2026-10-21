# SPDX-License-Identifier: GPL-2.0-or-later

include $(TOPDIR)/rules.mk

PKG_NAME:=armbian-firmware
PKG_VERSION:=2024.11.08
PKG_RELEASE:=1

PKG_SOURCE_PROTO:=git
PKG_SOURCE_URL:=https://github.com/armbian/firmware.git
PKG_SOURCE_VERSION:=8dbb28d2ee8fa3d5f67a9d9dbc64c3d2b3b0adac
PKG_SOURCE:=$(PKG_NAME)-$(PKG_VERSION).tar.xz
PKG_HASH:=ff2b7216243c45c1d5293a9b21e90acbb5efc4530f474fff8c3621df9feed6d3

PKG_MAINTAINER:=Álvaro Fernández Rojas <noltari@gmail.com>
PKG_LICENSE_FILES:=LICENCE

include $(INCLUDE_DIR)/package.mk

define Package/armbian-firmware-default
  SECTION:=firmware
  CATEGORY:=Firmware
  URL:=https://github.com/armbian/firmware.git
endef

define Build/Compile
	true
endef

define Package/firefly-rk3399-firmware
  SECTION:=firmware
  CATEGORY:=Firmware
  TITLE:=Broadcom 4356 FullMac SDIO firmware for firefly rk3399
endef

define Package/firefly-rk3399-firmware/install
	$(INSTALL_DIR) $(1)/lib/firmware/brcm
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/brcm/brcmfmac4356-sdio.bin $(1)/lib/firmware/brcm/brcmfmac4356-sdio.firefly,firefly-rk3399.bin
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/brcm/brcmfmac4356-sdio.clm_blob $(1)/lib/firmware/brcm/brcmfmac4356-sdio.firefly,firefly-rk3399.clm_blob
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/brcm/brcmfmac4356-sdio.txt $(1)/lib/firmware/brcm/brcmfmac4356-sdio.firefly,firefly-rk3399.txt
endef

$(eval $(call BuildPackage,firefly-rk3399-firmware))

define Package/friendlyarm-nanopc-t4-firmware
  SECTION:=firmware
  CATEGORY:=Firmware
  TITLE:=Broadcom 4356 FullMac SDIO firmware for friendlyarm nanopc-t4
endef

define Package/friendlyarm-nanopc-t4-firmware/install
	$(INSTALL_DIR) $(1)/lib/firmware/brcm
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/brcm/brcmfmac4356-sdio.bin $(1)/lib/firmware/brcm/brcmfmac4356-sdio.friendlyarm,nanopc-t4.bin
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/brcm/brcmfmac4356-sdio.clm_blob $(1)/lib/firmware/brcm/brcmfmac4356-sdio.friendlyarm,nanopc-t4.clm_blob
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/brcm/brcmfmac4356-sdio.txt $(1)/lib/firmware/brcm/brcmfmac4356-sdio.friendlyarm,nanopc-t4.txt
endef

$(eval $(call BuildPackage,friendlyarm-nanopc-t4-firmware))
