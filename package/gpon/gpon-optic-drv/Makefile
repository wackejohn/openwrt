#
# GPON Optic (FALC ON laser/optics) driver — ported from Lantiq 4.5.0 source.
# Modeled on package/kernel/lantiq/ltq-tapi.
#
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=gpon_optic_drv
PKG_VERSION:=4.5.0
PKG_RELEASE:=9

PKG_SOURCE:=$(PKG_NAME)-$(PKG_VERSION).tar.gz
PKG_SOURCE_URL:=https://raw.githubusercontent.com/kbridgers/VOLTE4GFAX/master/dl
PKG_HASH:=skip
PKG_MAINTAINER:=Pedro Teixeira <pedroteixeira@metric4.io>
PKG_LICENSE:=BSD-2-Clause-Patent GPL-2.0

PKG_FIXUP:=autoreconf
PKG_EXTMOD_SUBDIRS:=src
PKG_CHECK_FORMAT_SECURITY:=0

include $(INCLUDE_DIR)/package.mk

define KernelPackage/gpon-optic-drv
  SUBMENU:=Network Devices
  TITLE:=Lantiq FALC ON GPON optic (laser) driver
  DEPENDS:=@TARGET_lantiq_falcon +kmod-ltq-ifxos
  FILES:=$(PKG_BUILD_DIR)/src/mod_optic.ko
  # AUTOLOAD re-enabled for the Huawei-clone hands-off boot
  AUTOLOAD:=$(call AutoLoad,30,mod_optic)
endef

define KernelPackage/gpon-optic-drv/description
  FALC ON GPON optical interface (laser/optics) driver for the Lantiq Falcon
  (PEB/PEF 98035) SFP ONT, ported from the public 4.5.0 source to kernel 6.12.
endef

MAKE_FLAGS += \
	$(KERNEL_MAKE_FLAGS) \
# ⭐ THE BLANKET -Wno-error IS GONE (2026-09-04), AND UNLIKE gpon-onu-drv THIS PACKAGE NEEDS NO
# REPLACEMENT AT ALL: mod_optic compiles with ZERO warnings under GCC 15, so -Werror
# (CONFIG_KERNEL_WERROR=y) is simply satisfied. There is nothing to suppress and no threshold to set.
#
# How it got there, from a census of 22 warnings all in one class (-Wmissing-prototypes):
#   999zzzzzzzzzzb3  STATIC expanded to NOTHING inside #ifdef INCLUDE_DEBUG_SUPPORT, making all 71
#                    STATIC-marked definitions GLOBAL.  22 -> 11, and the binding moved toward the
#                    oracle (FUNC GLOBAL/LOCAL: oracle 0/549, ours 607/180 -> 575/203).
#   999zzzzzzzzzzb4  the last 11 -- all single-TU once comment-only references were discounted --
#                    became static, except optic_probe which keeps a PROTOTYPE and stays GLOBAL
#                    because reg_effect.py's register-base discovery keys on that literal symbol.
#                    11 -> 0.
# ⚠ Two MISSING CALL SITES surfaced on the way, both invisible until the binding was fixed (a GLOBAL
#   symbol is always "used" as far as the compiler knows): optic_strtoul here, and
#   sce_dbg_session_stop in mod_onu. Both are marked __maybe_unused, NOT deleted.
# ⛔ If a warning ever reappears here, FIX IT. Do not re-add a blanket -Wno-error: that is what let
#   290 warnings accumulate across the two packages unseen, including a malformed #include that had
#   been in the tree since patch 310/440.

CONFIGURE_ARGS += \
	ARCH=$(LINUX_KARCH) \
	--enable-linux-26 \
	--enable-kernelbuild="$(LINUX_DIR)" \
	--enable-kernelincl="$(LINUX_DIR)/include" \
	--enable-ifxos-include="-I$(STAGING_DIR)/usr/include/ifxos" \
	--enable-ifxos-library="$(STAGING_DIR)/usr/lib" \
	--enable-procfs

$(eval $(call KernelPackage,gpon-optic-drv))
