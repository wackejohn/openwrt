#
# GPON ONU (FALC ON MAC/GTC/GPE) driver — ported from Lantiq 4.5.0 source.
# Depends on kmod-gpon-optic-drv (mod_onu uses mod_optic) and kmod-ltq-ifxos.
#
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=gpon_onu_drv
PKG_VERSION:=4.5.0
PKG_RELEASE:=108

PKG_SOURCE:=$(PKG_NAME)-$(PKG_VERSION).tar.gz
PKG_SOURCE_URL:=https://raw.githubusercontent.com/kbridgers/VOLTE4GFAX/master/dl
PKG_HASH:=skip
PKG_MAINTAINER:=Pedro Teixeira <pedroteixeira@metric4.io>
PKG_LICENSE:=BSD-2-Clause-Patent GPL-2.0

PKG_FIXUP:=autoreconf
PKG_EXTMOD_SUBDIRS:=src netdev led-trigger
PKG_CHECK_FORMAT_SECURITY:=0

include $(INCLUDE_DIR)/package.mk

define KernelPackage/gpon-onu-drv
  SUBMENU:=Network Devices
  TITLE:=Lantiq FALC ON GPON ONU (MAC/GTC/GPE) driver
  DEPENDS:=@TARGET_lantiq_falcon +kmod-ltq-ifxos +kmod-gpon-optic-drv
  FILES:= \
	$(PKG_BUILD_DIR)/src/mod_onu.ko \
	$(PKG_BUILD_DIR)/netdev/mod_onu_netdev.ko \
	$(PKG_BUILD_DIR)/led-trigger/mod_onu_led_trigger.ko
  # AUTOLOAD re-enabled for the Huawei-clone hands-off boot (stock-like: ifxos(10)->optic(30)->onu(35))
  AUTOLOAD:=$(call AutoLoad,35,mod_onu mod_onu_netdev mod_onu_led_trigger)
endef

define KernelPackage/gpon-onu-drv/description
  FALC ON GPON ONU core driver (GTC/GPE/PLOAM datapath + UNI netdevs) for the
  Lantiq Falcon (PEB/PEF 98035) SFP ONT, ported from public 4.5.0 source to 6.12.
endef

MAKE_FLAGS += \
	$(KERNEL_MAKE_FLAGS) \
# ⭐ NO KCFLAGS AT ALL, AND NOTHING SUPPRESSED (2026-09-04). CONFIG_KERNEL_WERROR=y, so every
# warning in this package is a hard error and the build is clean under GCC 15.
#
# It started at 290 warnings in 13 classes with a blanket KCFLAGS="-Wno-error", which turned -Werror
# OFF for everything at once and is how they accumulated unseen. Closing them found four real
# defects, a malformed #include that had been in the tree since patch 310/440, and two MISSING CALL
# SITES that only became visible once symbol bindings were corrected.
#
# The last class to go was -Wframe-larger-than, and it was briefly suppressed by name on the
# argument that "the oracle has the same three frames at the same sizes". That argument was UNSOUND:
# it compared a multiset of frame SIZES and never checked the oracle's three belonged to the same
# functions (all three sit in unnamed .text). All three were then FIXED instead, and each had a
# concrete cause -- an ABI-sized object on the stack:
#     gpe_scheduler_queues_weight_refresh  1040 B  uint32_t queues[256]; removed, provably redundant
#     cli_gpe_omci_send                    1992 B  gpe_omci_msg (message[1980]) -> p_dev->io_buf
#     cli_gpe_tr181_counter_get            2104 B  two counter structs        -> p_dev->io_buf
# io_buf is what the ioctl path already passes these same handlers, and it is per-file-descriptor,
# so the fix costs no allocation and adds no failure path.
#
# ⛔ IF A WARNING REAPPEARS, FIND ITS CAUSE AND FIX IT. Do not re-add a blanket -Wno-error, and do
# not reach for a threshold: KCFLAGS lands BEFORE the kernel's own -Werror and
# -Wframe-larger-than=$(CONFIG_FRAME_WARN), so both are silently overridden there (measured -- the
# error text kept saying "larger than 1024" while our flag was present and losing). The per-package
# lever that does work is EXTRA_CFLAGS in src/Makefile.am, which is appended after KBUILD_CFLAGS.

CONFIGURE_ARGS += \
	ARCH=$(LINUX_KARCH) \
	--enable-linux-26 \
	--enable-kernelbuild="$(LINUX_DIR)" \
	--enable-kernelincl="$(LINUX_DIR)/include" \
	--enable-ifxos-include="-I$(STAGING_DIR)/usr/include/ifxos" \
	--enable-ifxos-library="$(STAGING_DIR)/usr/lib" \
	--with-procfs

$(eval $(call KernelPackage,gpon-onu-drv))
