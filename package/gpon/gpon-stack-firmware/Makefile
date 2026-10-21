#
# gpon-stack-firmware — the PE / VPE1 / GPHY firmware blobs the drivers request at runtime (#325).
#
# ⚠ THE PREFIXES ARE MEASURED, NOT CONVENTIONAL, AND THEY DIFFER PER MODULE:
#     lib/firmware/sfu/*.bin        mod_onu's GPE + TSE images.  `sfu/` is the ORACLE's prefix; the
#                                   4.5.0 `a2x/` duplicate tree was dropped (DEVIATIONS §G).
#     lib/firmware/sfp_i2c_vpe.bin  mod_sfp_i2c's VPE1 image, requested by the BARE name -- that is
#                                   measured (`strings -a mod_sfp_i2c.ko` yields exactly one .bin
#                                   string and no "a2x"), and filing it under a prefix would make
#                                   VPE1 run nothing, SILENTLY.  See gpon-sfp-i2c-drv/Makefile.
#     lib/firmware/phy11g.bin       the GPHY ROM image.
#   ⛔ Do not "tidy" these into one prefix.
#
# ⚠ NO RSTRIP OVERRIDE IS NEEDED HERE and that is deliberate rather than an omission:
#   scripts/rstrip.sh's find already excludes  -not -path \*/lib/firmware/\*  , so these nine blobs
#   are out of scope for stripping.  gpon-stack-bin needs the override because /opt/lantiq is not.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=gpon-stack-firmware
PKG_VERSION:=7.5.1
PKG_RELEASE:=1
PKG_MAINTAINER:=Pedro Teixeira <pedroteixeira@metric4.io>
PKG_LICENSE:=proprietary

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define Package/gpon-stack-firmware
  SECTION:=net
  CATEGORY:=Network
  SUBMENU:=GPON
  TITLE:=Lantiq FALC ON GPON firmware blobs (GPE/TSE, VPE1 SFP-I2C, GPHY)
  DEPENDS:=@TARGET_lantiq_falcon +kmod-gpon-onu-drv +kmod-gpon-sfp-i2c-drv
  DEFAULT:=y if PACKAGE_kmod-gpon-onu-drv
endef

define Package/gpon-stack-firmware/description
  falcon_gpe_fw.bin + tse0..tse5.bin (mod_onu, requested under the sfu/ prefix),
  sfp_i2c_vpe.bin (4060 B, executed on VPE1 by mod_sfp_i2c at module init) and phy11g.bin.
  Byte-identical to device_backup/gpon_stack.tar.gz.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
endef

define Build/Configure
endef

define Build/Compile
endef

define Package/gpon-stack-firmware/install
	$(INSTALL_DIR) $(1)/lib
	$(CP) ./files/lib/firmware $(1)/lib/
endef

$(eval $(call BuildPackage,gpon-stack-firmware))
