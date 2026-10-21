#
# gpon-stack-bin — the LIVE unit's GPON userland BINARIES, packaged (task #325).
#
# ⛔ EVERY BYTE IN files/ HERE IS VENDOR CONTENT AND MUST STAY BYTE-IDENTICAL.
#    The 5 engine binaries (omcid/onu/optic/ocal/sfp_i2c, as <name>.real) were md5-verified against
#    the LIVE unit on 2026-09-09 — port_scoping/a4_specs/W286_USERLAND_PACKAGES.md §2.3 — and the
#    whole payload is pinned row-by-row by PAYLOAD_MANIFEST.md5 in that spec's draft directory.
#    opt/lantiq/bin/<name> is an 83-byte LD_LIBRARY_PATH shim; the binary is <name>.real.
#
# 🔴🔴 RSTRIP:=: IS LOAD-BEARING, NOT TIDINESS. This is the single reason a naive move of files/
#    into a package would silently destroy byte-identity, and files/ could never have shown it:
#      include/package-pack.mk:480  runs $(RSTRIP) over EVERY package's install dir
#      scripts/rstrip.sh            excludes only  */lib/firmware/*  -- so /opt/lantiq/** and
#                                   /lib/ld-uClibc* are IN SCOPE
#      .config:359                  CONFIG_USE_SSTRIP=y  =>  STRIP = sstrip, which truncates the
#                                   section headers outright; rstrip.sh ALSO runs patchelf
#                                   --set-rpath on anything with a non-/lib rpath
#    45 ELFs are affected. Upstream precedent for the override: package/firmware/linux-firmware
#    Makefile:24, package/firmware/ath11k-firmware/Makefile:25.
#    ⛔ DO NOT REMOVE IT to "match the other packages". Verify it on the ARTEFACT, not here:
#       readelf -SW <rootfs>/opt/lantiq/bin/omcid.real | grep -c '\.symtab'   must be 1.
#
# ⚠ WHY $(CP) AND NOT $(INSTALL_BIN)/$(INSTALL_DATA):  rules.mk:314 CP = `cp -fpR`, which preserves
#   mode, timestamps AND the 13 relative symlinks in opt/lantiq/lib. install(1) cannot copy a
#   symlink at all, and INSTALL_BIN/DATA would renormalise the 12 files that are mode 0775 and the
#   one that is 0640. Byte-identity is the requirement; mode-identity is free with CP, so take it.
#
include $(TOPDIR)/rules.mk

PKG_NAME:=gpon-stack-bin
PKG_VERSION:=7.5.1
PKG_RELEASE:=1
PKG_MAINTAINER:=Pedro Teixeira <pedroteixeira@metric4.io>
PKG_LICENSE:=proprietary

# Files-only package: no PKG_SOURCE, so the default Build/Prepare (which unpacks a tarball) must be
# replaced or the build dies at the unpack step.  Same shape as gpon-pon-watch.
PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)

RSTRIP:=:

include $(INCLUDE_DIR)/package.mk

define Package/gpon-stack-bin
  SECTION:=net
  CATEGORY:=Network
  SUBMENU:=GPON
  TITLE:=Lantiq GPON userland binaries (omcid/onu/optic/ocal/sfp_i2c + uClibc 0.9.33)
  # +libc supplies the soname `libc.so` that opt/lantiq/bin/{onu4,omcid4} need -- those two are
  # musl-linked, unlike everything else here (staging_dir/.../pkginfo/libc.provides).
  DEPENDS:=@TARGET_lantiq_falcon +libc \
	+kmod-gpon-onu-drv +kmod-gpon-optic-drv +kmod-gpon-sfp-i2c-drv
  DEFAULT:=y if PACKAGE_kmod-gpon-onu-drv
endef

define Package/gpon-stack-bin/description
  The GPON management userland as it runs on the LIVE MA5671A: omcid (OMCI engine), the onu/optic/
  ocal/sfp_i2c CLIs, their /opt/lantiq/lib uClibc-0.9.33.2 world, the vendor helper scripts, and the
  /lib/ld-uClibc.so.0 interpreter those ELFs are linked against.  Byte-identical to the live unit;
  see port_scoping/USERLAND_PROVENANCE_2026-09-03.md for why this donor and not the newer build.
endef

# gen-dependencies.sh (scripts/) resolves every DT_NEEDED soname against this package's .provides,
# and FAILS THE BUILD on a miss (include/package-pack.mk:280-289).  Four sonames cannot be resolved
# by anything in the tree, and each is a PRE-EXISTING dead edge that packaging merely made visible:
#   libdti_agent.so.0                       needed by opt/lantiq/bin/gpon_dti_agent -- that .so is
#                                           not in the vendor tarball, so the agent is already
#                                           non-loadable in our image (S87load_dti_agent.sh fails)
#   libmbedtls.so.12 libmbedcrypto.so.3     needed by opt/lantiq/lib/libustream-ssl.so; our
#   libmbedx509.so.0                        libmbedtls provides .so.21/.so.16/.so.7, so that vendor
#                                           .so is likewise already dead weight
# Declaring them here asserts nothing about them working; it says "this package does not need the
# build system to find them".  ⚠ If either artefact is ever dropped, DELETE the matching line --
# a stale extra_provides silences a real missing dependency.
define Package/gpon-stack-bin/extra_provides
	echo libdti_agent.so.0; \
	echo libmbedtls.so.12; \
	echo libmbedcrypto.so.3; \
	echo libmbedx509.so.0
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
endef

define Build/Configure
endef

define Build/Compile
endef

define Package/gpon-stack-bin/install
	$(INSTALL_DIR) $(1)/opt
	$(CP) ./files/opt/lantiq $(1)/opt/
	$(INSTALL_DIR) $(1)/lib
	$(CP) ./files/lib/ld-uClibc-0.9.33.2.so $(1)/lib/
	$(CP) ./files/lib/ld-uClibc.so.0 $(1)/lib/
endef

$(eval $(call BuildPackage,gpon-stack-bin))
