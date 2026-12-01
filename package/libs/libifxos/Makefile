include $(TOPDIR)/rules.mk

PKG_NAME:=libifxos
PKG_VERSION:=SDK-4.5.0
PKG_RELEASE:=1

PKG_SOURCE_PROTO:=local
PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define Package/libifxos
  SECTION:=libs
  CATEGORY:=Libraries
  TITLE:=Lantiq OS abstraction library
  DEPENDS:=+libpthread +librt
endef

PKG_FIXUP:=autoreconf

CONFIGURE_ARGS += \
	--without-kernel-module \
	--enable-linux-26

define Build/InstallDev
	$(INSTALL_DIR) $(1)/usr/include/ifxos
	$(CP) $(PKG_BUILD_DIR)/src/include/* $(1)/usr/include/ifxos/
	$(INSTALL_DIR) $(1)/usr/lib
	$(CP) $(PKG_BUILD_DIR)/src/.libs/libifxos.{a,so*} $(1)/usr/lib/
endef

define Package/libifxos/install
	$(INSTALL_DIR) $(1)/usr/lib
	$(CP) $(PKG_BUILD_DIR)/src/.libs/libifxos.so* $(1)/usr/lib/
endef

$(eval $(call BuildPackage,libifxos))
