#
# gpon-stack-config — the vendor init scripts, MIB tables and GPON UCI defaults (#325).
#
# ⭐ THE INIT SCRIPTS' START/STOP SEMANTICS DO NOT CHANGE BY BEING PACKAGED, and the mechanism is
#    worth knowing because the obvious worry is the wrong one.  Enabling is NOT done by the package
#    postinst: include/rootfs.mk:104-110 (prepare_rootfs) walks ./etc/init.d/* in the ASSEMBLED
#    rootfs and runs `rc.common <script> enable` for every file whose first line is
#    `#!/bin/sh /etc/rc.common`, unless its basename is in DISABLED_SERVICES.  That pass is
#    indifferent to whether the script arrived via files/ or via a package, and it runs after both.
#    The 24 scripts here already produce S11mtsched.sh … S99show_version.sh today; not one START=
#    line is touched by this package.  (23 are vendor; etc/init.d/lan_link_mode is OURS — #369/W284,
#    START=67, USE_PROCD=1 — and it rides in this package because it is boot-time config, not a
#    binary.  It carries its own #CLONE-DELTA marker.)
#    ⚠ default_postinst (package/base-files/files/lib/functions.sh:401-410) ALSO runs
#      `"$i" enable` and `"$i" start` -- but only when IPKG_INSTROOT is empty, i.e. when someone
#      `apk add`s this on a RUNNING unit.  On the image build $root is set and only `enable` runs,
#      idempotently.  Installing it live starts omcid/onu/optic in list order, not START order.
#
# ⭐ CONFFILES ARE A REAL GAIN, NOT PARITY.  /etc/config/* is NOT preserved across sysupgrade today:
#    list_static_conffiles (package/base-files/files/sbin/sysupgrade:164-169) reads only
#    /etc/sysupgrade.conf and /lib/upgrade/keep.d/*, and the sole keep.d file (base-files-essential)
#    lists ten paths, none of them under /etc/config.  Declaring them here is what makes the
#    per-unit values survive: under CONFIG_USE_APK the list becomes
#    lib/apk/packages/<pkg>.conffiles_static with a sha256 per file
#    (include/package-pack.mk:579-586), and sysupgrade backs up the ones whose checksum CHANGED.
#    ⇒ an untouched stub goi_config is correctly not backed up; a recovered real one is.
#
# ⛔ etc/config/goi_config IS A STUB AND MUST STAY ONE.  It is per-unit laser calibration recovered
#    from that unit's own U-Boot env by /etc/init.d/recover_goi.sh.  NEVER put a real one in this
#    package and never copy one between units -- losing it means the laser never fires.
#
# ⛔ etc/init.d/esi and etc/init.d/ssb_check.sh ARE DELIBERATELY ABSENT.  The firmware author
#    disabled both; shipping them would auto-enable them via the rootfs.mk pass above.
#
# ⚠ etc/mib.ini and etc/mibs/*.ini are NOT conffiles.  They are data tables SELECTED by a uci
#   option rather than edited, and pinning 37 of them across upgrades would defeat any future fix.
#
# ⚠ lib/falcon.sh lives here and is load-bearing OUTSIDE this package: the target's
#   etc/board.d/02_network and etc/uci-defaults/90-gpon-network both source it for falcon_mac_get.
#   Both guard with `[ -r /lib/falcon.sh ]`, so deselecting this package degrades rather than
#   breaks -- but the lct0 MAC then falls back and inbound RX on lct0 depends on it (r350).
#
include $(TOPDIR)/rules.mk

PKG_NAME:=gpon-stack-config
PKG_VERSION:=7.5.1
PKG_RELEASE:=1
PKG_MAINTAINER:=Pedro Teixeira <pedroteixeira@metric4.io>
PKG_LICENSE:=proprietary

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define Package/gpon-stack-config
  SECTION:=net
  CATEGORY:=Network
  SUBMENU:=GPON
  TITLE:=Lantiq GPON init scripts, OMCI MIB tables and UCI defaults
  DEPENDS:=@TARGET_lantiq_falcon +gpon-stack-bin +gpon-stack-firmware \
	+kmod-gpon-onu-drv +kmod-gpon-optic-drv +kmod-gpon-sfp-i2c-drv
  DEFAULT:=y if PACKAGE_kmod-gpon-onu-drv
endef

define Package/gpon-stack-config/description
  The boot-time half of the Huawei clone: 24 init scripts, 23 of them vendor (optic 60 / onu 61 / sfp_eeprom 62
  / pin_cfg 63 / lan 64 / lct 65 / omcid 85 …), /etc/mib.ini plus the 36 OMCI MIB tables omcid
  selects between, /etc/uni2lan.cfg, /lib/falcon.sh (falcon_mac_get, used by the target's
  board.d/02_network), and the nine GPON UCI files.  The UCI files and uni2lan.cfg are conffiles,
  so a provisioned nSerial / PLOAM password / recovered goi_config survives sysupgrade.
endef

define Package/gpon-stack-config/conffiles
/etc/config/gpon
/etc/config/goi_config
/etc/config/goi_defaults
/etc/config/omci
/etc/config/nmea
/etc/config/sfp_eeprom
/etc/config/sfp_pins
/etc/config/synce
/etc/config/synce_pins
/etc/uni2lan.cfg
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
endef

define Build/Configure
endef

define Build/Compile
endef

# $(CP) throughout, for the same reason as gpon-stack-bin: it preserves mode and timestamp, and two
# of these scripts (recover_goi.sh, usock.sh) are 0775 rather than 0755.  INSTALL_CONF would also
# force /etc/config/* to 0600, which is a change from today's 0644 -- see W286 §4 R5.
define Package/gpon-stack-config/install
	$(INSTALL_DIR) $(1)/etc
	$(CP) ./files/etc/init.d $(1)/etc/
	$(CP) ./files/etc/mibs $(1)/etc/
	$(CP) ./files/etc/mib.ini $(1)/etc/
	$(CP) ./files/etc/uni2lan.cfg $(1)/etc/
	$(CP) ./files/etc/config $(1)/etc/
	$(INSTALL_DIR) $(1)/lib
	$(CP) ./files/lib/falcon.sh $(1)/lib/
endef

$(eval $(call BuildPackage,gpon-stack-config))
