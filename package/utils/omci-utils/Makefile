include $(TOPDIR)/rules.mk

PKG_NAME:=omci-utils
PKG_VERSION:=1.0
PKG_RELEASE:=1

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)-$(PKG_VERSION)

include $(INCLUDE_DIR)/package.mk

define Package/omci-utils
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=OMCI and OCAL C-based utilities
  DEPENDS:=+libc +libuci +libpthread
endef

define Package/omci-utils/description
  Replaces legacy shell scripts (omci_pipe, ocal_pipe, omci_simulate, omci_hook)
  with high-performance C implementations to prevent system lockups.
  Includes timeout protection and atomic locking.
endef

# 准备编译目录，将 src 下的文件复制到编译目录
define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

# 编译步骤
define Build/Compile
	$(TARGET_CC) $(filter-out -mips16 -minterlink-mips16,$(TARGET_CFLAGS)) $(TARGET_LDFLAGS) \
		-mno-mips16 -std=gnu99 -Wall -O2 -fPIC -shared \
		-o $(PKG_BUILD_DIR)/lib_hook.so $(PKG_BUILD_DIR)/lib_hook.c -ldl -lpthread $(PKG_BUILD_DIR)/libcli.so.1

	$(TARGET_CC) $(TARGET_CFLAGS) -std=gnu99 -Wall -O2 \
		-o $(PKG_BUILD_DIR)/omci_pipe $(PKG_BUILD_DIR)/omci_pipe.c

	$(TARGET_CC) $(TARGET_CFLAGS) -std=gnu99 -Wall -O2 \
		-o $(PKG_BUILD_DIR)/ocal_pipe $(PKG_BUILD_DIR)/ocal_pipe.c

	$(TARGET_CC) $(TARGET_CFLAGS) -std=gnu99 -Wall -O2 \
		-o $(PKG_BUILD_DIR)/omci_simulate_sh $(PKG_BUILD_DIR)/omci_simulate_sh.c

	$(TARGET_CC) $(TARGET_CFLAGS) -std=gnu99 -Wall -O2 \
		-o $(PKG_BUILD_DIR)/omci_hook $(PKG_BUILD_DIR)/omci_hook.c

	$(TARGET_CC) $(TARGET_CFLAGS) -std=gnu99 -Wall -O2 \
		-o $(PKG_BUILD_DIR)/vlan_injector $(PKG_BUILD_DIR)/vlan_injector.c $(PKG_BUILD_DIR)/shell_str.c

	$(TARGET_CC) $(TARGET_CFLAGS) -std=gnu99 -Wall -O2 \
		-o $(PKG_BUILD_DIR)/config_onu $(PKG_BUILD_DIR)/config_onu.c $(PKG_BUILD_DIR)/shell_str.c

	$(TARGET_CC) $(TARGET_CFLAGS) -std=gnu99 -Wall -O2 \
		-o $(PKG_BUILD_DIR)/monitor $(PKG_BUILD_DIR)/monitor.c $(PKG_BUILD_DIR)/shell_str.c
endef

# 安装步骤 (路径设为 /opt/lantiq/bin 以匹配之前的代码逻辑)
define Package/omci-utils/install
	$(INSTALL_DIR) $(1)/opt/lantiq/bin
	$(INSTALL_DIR) $(1)/usr/lib
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/omci_pipe $(1)/opt/lantiq/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/ocal_pipe $(1)/opt/lantiq/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/omci_simulate_sh $(1)/opt/lantiq/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/omci_hook $(1)/opt/lantiq/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/vlan_injector $(1)/opt/lantiq/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/config_onu $(1)/opt/lantiq/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/monitor $(1)/opt/lantiq/bin/
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/lib_hook.so $(1)/usr/lib/
endef

$(eval $(call BuildPackage,omci-utils))
