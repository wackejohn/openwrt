
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=iptables-mod-faketcp
PKG_VERSION:=5.10.0
PKG_RELEASE:=3

include $(INCLUDE_DIR)/package.mk

define Package/iptables-mod-faketcp
	SUBMENU:=Firewall
	SECTION:=net
	CATEGORY:=Network
	TITLE:=FAKETCP iptables extension
	DEPENDS:=+iptables
endef

define Package/iptables-mod-faketcp/install
	$(INSTALL_DIR) $(1)/usr/lib/iptables
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/libipt_FAKETCP.so $(1)/usr/lib/iptables
endef

define Build/Prepare
	$(CP) src/libipt_FAKETCP.c $(PKG_BUILD_DIR)/libipt_FAKETCP.c
	$(CP) src/nf_faketcp.h $(PKG_BUILD_DIR)/nf_faketcp.h
	$(CP) src/Makefile $(PKG_BUILD_DIR)/Makefile
endef

define Build/Compile
	$(MAKE) $(PKG_JOBS) -C "$(LINUX_DIR)" \
		CROSS_COMPILE="$(TARGET_CROSS)" \
		ARCH="$(LINUX_KARCH)" \
		M="$(PKG_BUILD_DIR)" \
		EXTRA_CFLAGS="$(BUILDFLAGS)" \
		modules
	$(call Build/Compile/Default)
endef

$(eval $(call BuildPackage,iptables-mod-faketcp)) 
