#
# GPON SFP EEPROM emulation (mod_sfp_i2c) — the FIFTH stock module, and the only one with no
# upstream source at all. Written from the 7.5.1 binary oracle; see
#   port_scoping/SFP_I2C_PORT_BRIEFING_2026-08-19.md      (adjudications, traps, deviations)
#   port_scoping/SFP_I2C_DISPATCH_ORACLE_SPEC_2026-08-17.md
#   port_scoping/a4_specs/W1{0,1,2,3}_SFP_I2C_*.md
#
# ⚠ UNLIKE ITS SIBLINGS, THIS PACKAGE CARRIES ITS OWN SOURCE. gpon-onu-drv and gpon-optic-drv fetch
#   the public 4.5.0 tarball and patch it; there is no 4.5.0 sfp_i2c, so `src/` here IS the source and
#   Build/Prepare copies it into the build dir. Consequences worth knowing: there is no `patches/`
#   directory, `PKG_FIXUP:=autoreconf` and the `CONFIGURE_ARGS` block do not apply, and editing the
#   code means editing this package rather than adding a 9xx patch.
#
# ✅ THE FIRMWARE BLOB IS ALREADY SHIPPED — corrected 2026-08-19, this comment used to say it was not.
#   It is at build_dir/target-mips_24kc_musl/root-lantiq/lib/firmware/sfp_i2c_vpe.bin and md5sums
#   e2bc335d5d7d44c604b14e42235fb186, byte-identical to lib/firmware/sfp_i2c_vpe.bin inside
#   device_backup/gpon_stack.tar.gz. Some earlier step already installs the whole stock firmware tree,
#   so this package does not need to (and must not duplicate it).
#   ⚠ THE PATH IS THE BARE NAME, and that is measured, not assumed: `strings -a mod_sfp_i2c.ko` yields
#   exactly one .bin string, "sfp_i2c_vpe.bin", and the module contains no "a2x" string at all. The
#   a2x/ prefix is mod_onu's behaviour and does NOT generalise to the set — CLAUDE.md asserted it
#   module-wide and was wrong. Filing the blob under a2x/ would make the VPE run nothing, SILENTLY,
#   because nothing in this module reads back what the coprocessor is executing.
#
include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=gpon_sfp_i2c_drv
PKG_VERSION:=2.2.1
PKG_RELEASE:=1

PKG_MAINTAINER:=Pedro Teixeira <pedroteixeira@metric4.io>
PKG_LICENSE:=GPL-2.0

PKG_CHECK_FORMAT_SECURITY:=0

include $(INCLUDE_DIR)/package.mk

define KernelPackage/gpon-sfp-i2c-drv
  SUBMENU:=Network Devices
  TITLE:=Lantiq FALC ON SFP EEPROM emulation (I2C slave)
  DEPENDS:=@TARGET_lantiq_falcon
  FILES:=$(PKG_BUILD_DIR)/mod_sfp_i2c.ko
  # ✅ AUTOLOAD ENABLED 2026-08-20, AFTER the in-band first load was validated on the bench (r192).
  # Slot 20 = after ifxos(10), BEFORE optic(30) and onu(35), matching all three vendor rootfs images
  # (see the measured ordering below). `debug=3` is the parameter stock's own reload_i2c.sh passes.
  AUTOLOAD:=$(call AutoLoad,20,mod_sfp_i2c)
  # ⚠ AutoLoad emits a bare `mod_sfp_i2c` with NO parameter, where the vendor images write
  # `mod_sfp_i2c debug=3`. That difference is UNOBSERVABLE and needs no fix: our default is 4
  # (matching the oracle's one-byte `.data.sfp_i2c_debug` = 0x04), and `sfp_i2c_debug` is READ
  # NOWHERE in the module — 0 relocation hits in both the section form and the bare-symbol form. It
  # is a settable parameter that nothing consults, which is why stock can pass 3 with no effect.
  # ⇒ Do not add a custom modules.d file just to pass it.
  # ⚠ ONE LOAD PER BOOT IS ALL THIS MODULE SUPPORTS, and that is FAITHFUL, not a packaging choice.
  # Measured on the bench 2026-08-20: after `rmmod`, /sys/kernel/debug/gpio still shows
  # `gpio-34 ( |gpio34 request faile) out hi` — the vendor never frees it and never stores its number
  # where cleanup could find it — so a second `insmod` fails with rc 255 and
  # `[sfp_i2c] I2C pin setup failed!`. ⇒ **stock's own /opt/lantiq/bin/reload_i2c.sh cannot work**,
  # on stock or on us. Do not add a rmmod/insmod recovery path; it cannot succeed.
  #
  # The original NO-AUTOLOAD reasoning, kept because it is why the staging worked:
  # old reason was partly wrong. It said VPE1 is "the same coprocessor mod_onu loads the packet-engine
  # firmware onto". Measured: mod_onu imports ZERO vpe1_* symbols on BOTH sides (oracle and ours),
  # while mod_sfp_i2c imports exactly four, so on stock it is THIS module that owns VPE1 and mod_onu
  # reaches the GPE by some other path. There is no contention to be afraid of.
  #
  # The real reason to hold off is EXPERIMENT HYGIENE for the first boot that carries it. Enabling
  # CONFIG_MIPS_VPE_LOADER changes the kernel (it selects MIPS_MT and the R2 vectored/EI interrupt
  # paths), and insmod'ing this module will start VPE1 executing sfp_i2c_vpe.bin for the first time in
  # this project's history. Bundling both into one autoloaded boot means a failure cannot be
  # attributed to either. So: ship the .ko, leave it unloaded, let the boot validate the kernel
  # change on its own, then `insmod mod_sfp_i2c` over SSH where the result is observable in-band and a
  # wedge costs a `reboot -f` back to flash-stock rather than a serial recovery.
  #
  # 🔴 THE ORDERING IN THIS COMMENT WAS WRONG UNTIL 2026-08-20. It said "our clone autoloads optic at
  # 30 and onu at 35, so this module belongs at 40", deriving MODULE-LOAD order from stock's init.d
  # START values (optic.sh 60 / onu.sh 61 / sfp_eeprom.sh 62 / pin_cfg.sh 63). init.d order is NOT
  # module-load order, and for this module the two point OPPOSITE ways.
  # MEASURED from three independent FULL vendor rootfs images whose etc/modules.d/ all agree
  # (unpacked/chinese_build_19.07/ma5671a_rootfs and both unpacked/zyxel/rootfs_{A,B}):
  #     10-ifxos -> 60-gpon-sfp-i2c-gpio-drv -> 70-gpon-optic-drv -> 80-gpon-onu-drv
  #                                             81-onu-drv-netdev     82-onu-drv-led-trigger
  # i.e. mod_sfp_i2c loads FIRST of the GPON set, BEFORE optic and onu, not between them. All three
  # load it as `mod_sfp_i2c debug=3`. Our numbering is ifxos 10 / optic 30 / onu 35, so the faithful
  # slot is AUTOLOAD 20, NOT 40.
  # ⚠ EVIDENCE GRADE: this is PACKAGING evidence, not oracle evidence. A .ko cannot know when it is
  # loaded, so binding rule 2 does not reach this question, and three shipping builds agreeing is the
  # strongest evidence obtainable. There is also NO symbol dependency either way: mod_sfp_i2c imports
  # zero optic_*/onu_* symbols and mod_onu imports zero vpe1_*, so the order is not link-critical.
  # ⛔ Do NOT try to settle it from port_scoping/stock_bench_baseline/stock_dmesg_baseline.txt: that
  # file is ALPHABETICALLY SORTED and answers any ordering question confidently and wrongly (its
  # optic banner sits ABOVE the kernel command line). See port_scoping/TOOL_BLINDSPOTS.md.
  # Stock's sfp_eeprom.sh does NOT insmod anything; the only insmod in the stock tree is
  # /opt/lantiq/bin/reload_i2c.sh, which passes `debug=${LEVEL}` -- which is why the module declares
  # that parameter (see the long note in drv_sfp_i2c.c). Its init.d slot is S62sfp_eeprom.sh, which
  # fits our overlay's existing S60optic.sh / S61onu.sh / S64lan.sh gap exactly.
endef

define KernelPackage/gpon-sfp-i2c-drv/description
  Emulates the SFF-8472 A0/A2 EEPROM pages that the host router reads over I2C to identify the
  module. The SoC emulates the EEPROM: there is no physical chip. The byte-level I2C state machine
  runs on VPE1 from sfp_i2c_vpe.bin; this driver owns the shared-memory region, the character
  devices (sfp_eeprom0/1) and the 14-verb ioctl surface that userland uses to program the pages.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	+$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" modules
endef

MAKE_FLAGS += \
	$(KERNEL_MAKE_FLAGS) \
	# 🔴 `-Werror`, NOT `-Wno-error`. THIS package is ~1000 lines we wrote ourselves from the binary
	# oracle, and it compiles with ZERO warnings (measured 2026-08-20, whole build, `V=s`), so
	# `-Wno-error` bought nothing here and would only have silenced the next one.
	# ✅ CORRECTED 2026-09-04 — THE ASYMMETRY THIS COMMENT DESCRIBED IS GONE, AND THE RULE BELOW WON.
	# It used to read: "the asymmetry with the two sibling packages is DELIBERATE. gpon-onu-drv and
	# gpon-optic-drv keep `-Wno-error` because they are patched 4.5.0 VENDOR trees that warn
	# copiously and are not ours to clean." That was true when written and is now false in both
	# halves. Both siblings dropped their blanket `-Wno-error` entirely: 290 warnings in 13 classes
	# went to **0 warnings, 0 errors** with `-Werror` live and ZERO KCFLAGS, and the last named-class
	# suppression (`-Wno-error=frame-larger-than=`, onu only) was deleted at r400 once every frame
	# was measured under 1024 B. ⇒ All three gpon packages now build warning-free with -Werror.
	# ⭐ The lesson is this file's own last line, which was right all along and simply had not been
	# applied to its siblings: fix the code, and fall back to a suppression only with a note saying
	# WHICH warning and WHY.
	# ⚠ THE TRADE-OFF, stated: a future kernel bump that introduces a new warning will now FAIL this
	# package's build rather than pass quietly. That is the intent — for a module this size, written
	# this recently, a new warning is worth a look. If a bump ever blocks on something genuinely
	# trivial, fix the code, and only fall back to -Wno-error with a note saying which warning and why.
	KCFLAGS="-Werror"

$(eval $(call KernelPackage,gpon-sfp-i2c-drv))
