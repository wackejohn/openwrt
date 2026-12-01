
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=kmod-ipt-faketcp
PKG_VERSION:=5.10.0
PKG_RELEASE:=3

include $(INCLUDE_DIR)/package.mk

PKG_AUTOLOAD:=ipt-faketcp
RSTRIP:=:

define KernelPackage/ipt-faketcp
	SUBMENU:=Custom Modules
	TITLE:=Faketcp
	FILES:=$(PKG_BUILD_DIR)/xt_FAKETCP.ko
	DEPENDS:=+kmod-nf-ipt +libxtables
	KCONFIG:=
	AUTOLOAD:=$(call AutoLoad,0,$(PKG_AUTOLOAD))
endef

define KernelPackage/faketcp/description
  faketcp kernel module
endef


MAKE_OPTS:= \
	$(KERNEL_MAKE_FLAGS) \
	M="$(PKG_BUILD_DIR)" \
	EXTRA_CFLAGS="$(EXTRA_CFLAGS)" \
	$(EXTRA_KCONFIG)

define Build/Compile
	$(MAKE) -C "$(LINUX_DIR)" \
		$(MAKE_OPTS) \
		modules
endef

$(eval $(call KernelPackage,ipt-faketcp))
