include $(TOPDIR)/rules.mk

#Name and release number of this package
PKG_NAME:=sexpect
PKG_RELEASE:=2.2.2

PKG_SOURCE_PROTO:=git
PKG_SOURCE_URL:=https://github.com/clarkwang/sexpect.git

PKG_REV:=e6e9fedc89b180084791524661b234a464b36e4e
PKG_VERSION:=2.2.2
PKG_RELEASE:=2
PKG_LICENSE:=GPL-3.0

PKG_SOURCE_VERSION:=$(PKG_REV)
PKG_SOURCE_SUBDIR:=$(PKG_NAME)-$(PKG_VERSION)
PKG_SOURCE:=$(PKG_SOURCE_SUBDIR).tar.gz
PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_SOURCE_SUBDIR)

include $(INCLUDE_DIR)/package.mk

MAKE_ARGS := CFLAGS="$(TARGET_CFLAGS)" CC=$(TARGET_CC)

define Package/sexpect
        SECTION:=utils
        CATEGORY:=Utilities
        TITLE:=sexpect
endef

define Package/sexpect/description
        Sexpect is another implementation of Expect.
endef

#Specify what needs to be done to prepare for building the package.
define Build/Configure
	mkdir -p $(PKG_BUILD_DIR)
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR) $(MAKE_ARGS) all
endef

#Specify where and how to install the program.
define Package/sexpect/install
	$(INSTALL_DIR) $(1)/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/sexpect $(1)/bin/
	$(INSTALL_BIN) ./files/sexpect_ssh.sh $(1)/bin/
endef

#This line executes the necessary commands to compile our program.
$(eval $(call BuildPackage,sexpect))
