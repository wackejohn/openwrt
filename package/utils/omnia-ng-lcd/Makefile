# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk

PKG_NAME:=omnia-ng-lcd
PKG_VERSION:=1.0.0
PKG_RELEASE:=1

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

include $(INCLUDE_DIR)/package.mk

define Package/omnia-ng-lcd
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Turris Omnia NG 240x240 Chinese LCD dashboard & RGB rate LED daemon
  DEPENDS:=@TARGET_qualcommbe_ipq95xx +libfreetype
endef

define Package/omnia-ng-lcd/description
  Lightweight C + FreeType2 framebuffer (/dev/fb0) Chinese status dashboard
  for Turris Omnia NG with 5-way D-pad control, A/B slot switching, PPE
  hardware offload stats, multi-WAN/VPN monitoring, and RGB LED throughput
  color indication.
endef

define Package/omnia-ng-lcd/conffiles
/etc/config/omnia_ng_lcd
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) -O2 -Wall -Wextra \
		-I$(STAGING_DIR)/usr/include/freetype2 \
		$(PKG_BUILD_DIR)/omnia_ng_lcd.c \
		-o $(PKG_BUILD_DIR)/omnia-ng-lcd \
		$(TARGET_LDFLAGS) -lfreetype -lm
endef

define Package/omnia-ng-lcd/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/omnia-ng-lcd $(1)/usr/sbin/omnia-ng-lcd

	$(INSTALL_DIR) $(1)/usr/share/omnia-ng-lcd
	$(INSTALL_DATA) ./files/ui_font.otf $(1)/usr/share/omnia-ng-lcd/ui_font.otf

	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/omnia-ng-lcd.init $(1)/etc/init.d/omnia-ng-lcd

	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/omnia-ng-lcd.config $(1)/etc/config/omnia_ng_lcd
endef

$(eval $(call BuildPackage,omnia-ng-lcd))
