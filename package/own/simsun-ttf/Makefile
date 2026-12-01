#
# Copyright (C) 2008-2016 OpenWrt.org
#
# This is free software, licensed under the GNU General Public License v2.
# See /LICENSE for more information.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=simsun-ttf
PKG_VERSION:=1.0
PKG_RELEASE:=1

PKG_LICENSE:=Bitstream-Vera-Fonts-Copyright Arev-Fonts-Copyright Public-Domain 
PKG_LICENSE_FILES:=LICENSE
PKG_MAINTAINER:=Mirko Vogt <mirko-dev@nanl.de>

PKG_BUILD_DIR := $(BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define Package/simsun-ttf
  TITLE:=simsun-ttf
  SECTION:=fonts
  CATEGORY:=Fonts
  SUBMENU:=SimSun
endef

define Build/Configure
endef

define Build/Compile
endef

define Package/simsun-ttf/install
	$(INSTALL_DIR) $$(1)/usr/share/fonts/ttf-simsun
	$(INSTALL_DATA) ./files/simsun.ttf $$(1)/usr/share/fonts/ttf-simsun/simsun.ttf
endef

$(eval $(call BuildPackage,simsun-ttf))
