include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=omcid
PKG_VERSION:=4.5.0
PKG_RELEASE:=1

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

include $(INCLUDE_DIR)/package.mk

define Package/omcid
  SECTION:=net
  CATEGORY:=Network
  TITLE:=Lantiq GPON OMCI Daemon
  DEPENDS:=+libuci +libubox +libpthread +librt
endef

define Package/omcid/description
  Lantiq GPON OMCI Daemon (omcid) implemented from GPON SDK v4.5.0.
endef

CONFIGURE_IFXOS:= \
	--without-kernel-module \
	--enable-linux-26

CONFIGURE_OMCI_API:= \
	--enable-ifxos-include="-I$(PKG_BUILD_DIR)/lib_ifxos/src/include" \
	--enable-driver-include="-I$(PKG_BUILD_DIR)/gpon_onu_drv-4.5.0/src/include -I$(PKG_BUILD_DIR)/gpon_optic_drv/src/include" \
	--enable-device=PSB98030 \
	--enable-falcon-sw-image-support \
	--enable-mcc \
	--disable-voip \
	--disable-remote-onu \
	--enable-debug-prints


CONFIGURE_OMCID:= \
	--enable-ifxos-include="-I$(PKG_BUILD_DIR)/lib_ifxos/src/include -I$(PKG_BUILD_DIR)/lib_ifxos/src/include/ifxos" \
	--enable-ifxos-library="-L$(PKG_BUILD_DIR)/lib_ifxos/src" \
	--enable-omci-api-include="-I$(PKG_BUILD_DIR)/gpon_omci_api-4.5.0/include -I$(PKG_BUILD_DIR)/gpon_omci_api-4.5.0/include/me -I$(PKG_BUILD_DIR)/gpon_omci_api-4.5.0/include/mcc" \
	--enable-omci-api-library="-L$(PKG_BUILD_DIR)/gpon_omci_api-4.5.0/src" \
	--enable-cli \
	--enable-cli-pipe \
	--enable-cli-include="-I$(PKG_BUILD_DIR)/libcli/include/cli" \
	--enable-cli-library="-L$(PKG_BUILD_DIR)/libcli/lib" \
	--disable-voip \
	--enable-pm \
	--disable-remote-onu \
	--enable-omci-uci \
	--enable-libucimap \
	--enable-formatted-omci-dump \
	--enable-debug-prints

PKG_FIXUP:=autoreconf

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/

	touch $(PKG_BUILD_DIR)/libcli/lib/empty.c
	$(TARGET_CROSS)gcc -c $(PKG_BUILD_DIR)/libcli/lib/empty.c -o $(PKG_BUILD_DIR)/libcli/lib/empty.o
	$(TARGET_CROSS)ar rcs $(PKG_BUILD_DIR)/libcli/lib/libcli.a $(PKG_BUILD_DIR)/libcli/lib/empty.o
endef

define Build/Configure
	(cd $(PKG_BUILD_DIR)/lib_ifxos; \
		autoreconf -ivf; \
		$(TARGET_CONFIGURE_OPTS) \
		./configure $(CONFIGURE_IFXOS) --host=$(GNU_TARGET_NAME) --build=$(GNU_HOST_NAME) \
	);
	(cd $(PKG_BUILD_DIR)/gpon_omci_api-4.5.0; \
		autoreconf -ivf; \
		$(TARGET_CONFIGURE_OPTS) \
		./configure $(CONFIGURE_OMCI_API) --host=$(GNU_TARGET_NAME) --build=$(GNU_HOST_NAME) \
	);
	(cd $(PKG_BUILD_DIR)/gpon_omci_onu-4.5.0; \
		autoreconf -ivf; \
		$(TARGET_CONFIGURE_OPTS) \
		CPPFLAGS="-I$(PKG_BUILD_DIR)/gpon_onu_drv-4.5.0/src/include" \
		CFLAGS="$(TARGET_CFLAGS) -DINCLUDE_OMCI_SELF_DESCRIPTION=1" \
		./configure $(CONFIGURE_OMCID) --host=$(GNU_TARGET_NAME) --build=$(GNU_HOST_NAME) \
	);
	(cd $(PKG_BUILD_DIR)/gpon_onu_drv-4.5.0; \
		autoreconf -ivf; \
		$(TARGET_CONFIGURE_OPTS) \
		./configure \
			--host=$(GNU_TARGET_NAME) \
			--build=$(GNU_HOST_NAME) \
			--enable-linux \
			--disable-voip \
			--disable-remote-onu \
			--enable-ifxos-include="-I$(PKG_BUILD_DIR)/lib_ifxos/src/include -I$(PKG_BUILD_DIR)/lib_ifxos/src/include/ifxos" \
			KERNEL_INCL_PATH="$(LINUX_DIR)/include" \
			KERNEL_BUILD_PATH="$(LINUX_DIR)" \
			KERNEL_ARCH="$(LINUX_KARCH)" \
	);
	find $(PKG_BUILD_DIR)/gpon_omci_onu-4.5.0 -name Makefile -exec sed -i 's|-lcli|$(PKG_BUILD_DIR)/libcli/lib/libcli.so.1.0.0|g' {} +
	find $(PKG_BUILD_DIR)/gpon_omci_onu-4.5.0 -name Makefile -exec sed -i 's|-lifxos|-Wl,--whole-archive -lifxos -Wl,--no-whole-archive -rdynamic|g' {} +
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR)/lib_ifxos
	$(MAKE) -C $(PKG_BUILD_DIR)/gpon_omci_api-4.5.0
	$(MAKE) -C $(PKG_BUILD_DIR)/gpon_omci_onu-4.5.0
	$(MAKE) -C $(PKG_BUILD_DIR)/gpon_onu_drv-4.5.0 CROSS_COMPILE="$(TARGET_CROSS)" KCFLAGS="-Wframe-larger-than=4096 -Wno-error"
endef

define Package/omcid/install
	$(STRIP) $(PKG_BUILD_DIR)/gpon_omci_onu-4.5.0/src/omcid
	$(INSTALL_DIR) $(1)/opt/lantiq/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/gpon_omci_onu-4.5.0/src/omcid $(1)/opt/lantiq/bin/

	$(INSTALL_DIR) $(1)/usr/lib
	$(CP) $(PKG_BUILD_DIR)/libcli/lib/libcli.so* $(1)/usr/lib/
endef

$(eval $(call BuildPackage,omcid))
