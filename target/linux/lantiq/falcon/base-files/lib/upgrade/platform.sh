#
# lantiq/falcon sysupgrade support.
#
# #FLASHABLE-D2 (2026-09-03). WHAT WAS WRONG BEFORE, in two lines of upstream
# boilerplate:
#
#   PART_NAME=firmware            <- no partition of that name exists on this
#                                    board, in either slot, under any parser
#   platform_check_image() { return 0; }
#
# CONSEQUENCE OF THE FIRST: default_do_upgrade() (package/base-files/files/lib/
# upgrade/common.sh) does
#       get_image "$1" "$2" | mtd $MTD_ARGS write - "${PART_NAME:-image}"
# and mtd_open() (package/system/mtd/src/mtd.c) looks the name up in /proc/mtd,
# then FALLS BACK to open(mtd, flags) -- i.e. open("firmware") in the CWD. That
# fails, mtd_check_open() prints "Could not open mtd device: firmware", mtd
# exit(1)s, and default_do_upgrade's `[ $? -ne 0 ] && exit 1` aborts the upgrade
# AFTER sysupgrade has already torn userspace down. Nothing is written -- the
# unit just needs a reboot -- but no flash was ever possible.
#
# CONSEQUENCE OF THE SECOND: this board's mtd1 holds the ONLY copy of the unit's
# goi_config laser calibration, and `return 0` accepted ANY file as firmware.
#
# ⛔ PART_NAME MUST EQUAL THE NAME THE RUNNING KERNEL GIVES THE SLOT WE BOOTED.
# It is "linux", and since 2026-09-15 (W320) that is right on BOTH slots rather
# than only on one.
#
# U-Boot names the slots per boot from ${committed_image} and passes the table on
# the kernel command line:
#   committed_image=0  ...,7424k(linux),8192k(image1)     <- booting 0xC0000
#   committed_image=1  ...,7424k(image0),8192k(linux)     <- booting 0x800000
# i.e. the partition called "linux" is ALWAYS the one being booted. That cmdline
# used to be discarded by our kernel (cmdlinepart matches <mtd_id> against
# master->name, which spi-nor set to "spi0.0"), so the names came from the DTS
# instead and "linux" was permanently pinned to 0xC0000 -- correct only when
# committed_image=0. patches-6.12/902-mtd-spi-nor-name-from-device-tree.patch plus
# `linux,mtd-name = "sflash"` in falcon_sflash-16m.dtsi restore stock's behaviour:
# cmdlinepart wins, and CONFIG_MTD_SPLIT_FIRMWARE_NAME="linux"
# (falcon/config-6.12) then splits whichever slot is actually running.
#
# ⚠ CONSEQUENCE, AND IT IS A REAL CHANGE: sysupgrade now writes THE SLOT YOU
# BOOTED FROM. Before W320, a unit booted from image1 would have had sysupgrade
# write image0 -- the slot it was not running. The new behaviour is the ordinary
# OpenWrt one and the safer of the two, but do not carry the old mental model.
# For writing the OTHER slot (the "flash from stock, activate later" flow), use
# `mtd` directly -- port_scoping/FLASHING_PROCEDURE.md Path B.
#
# ⚠ The DTS fixed-partitions table is still the whole map when the boot loader
# passes no mtdparts= (every RAM boot), and there "linux" is 0xC0000. Change the
# DTS labels and this value together, or neither.
#
# ⚠ WHAT THIS FILE DELIBERATELY DOES NOT DO: it does not touch the U-Boot
# environment. Two env facts govern a flashed boot on this board and both are
# operator decisions, not sysupgrade's:
#   * ACTIVATION/REVERT. U-Boot's select_image picks the slot from
#     ${committed_image} and only fails over when ${imageN_is_valid} is 0. On the
#     SPARE (decoded from device_backup/spare/spare_mtd1_uboot_env.bin) that is
#     committed_image=1, image0_is_valid=1, image1_is_valid=1 -- so writing the
#     0xC0000 slot changes NOTHING until an explicit `setenv committed_image 0`,
#     and the revert is `setenv committed_image 1`. Flash and activate are two
#     separate, individually reversible steps in this layout.
#   * ${max_kernel_size}. U-Boot reads only that many bytes of the slot into RAM
#     (kernel0_from_sf = "sf probe 0;sf read ${ram_addr} ${kernel0_offs}
#     ${max_kernel_size}") before bootm. It is 0x180000 = 1572864 on the spare,
#     and our uImage is larger, so bootm fails the data CRC. platform_check_image
#     below REFUSES such an image rather than letting it be written -- see
#     check 6.
# ⚠ And it could not write the env even if it wanted to: this project ships
#   files/usr/sbin/fw_setenv as a shim that logs and exits 0 (mtd1 is read-only
#   by policy). fw_printenv is the real binary and READS fine, which is what
#   check 6 uses.
#

PART_NAME=linux
REQUIRE_IMAGE_METADATA=1

# Read one U-Boot env var, or print nothing. Never fails the caller.
falcon_uboot_env_get() {
	[ -x /usr/sbin/fw_printenv ] || return 0
	[ -r /etc/fw_env.config ] || return 0
	/usr/sbin/fw_printenv -n "$1" 2>/dev/null
}

# Big-endian 32-bit word at byte offset $2 of image $1, as lowercase hex.
#
# 🔴 head -c | tail -c, NOT dd. `dd bs=$off skip=1 count=1` over a PIPE skips
# only as much as one read() returned -- dd counts a partial read as a whole
# block -- so it silently reads the WRONG OFFSET. Measured while writing this
# file: the squashfs probe at offset 2617724 came back 334fec9c instead of
# 68737173 and the check refused a known-good image. head -c/tail -c are
# byte-exact over a stream; both applets are present in this build
# (BUSYBOX_CONFIG_FEATURE_FANCY_HEAD=y, ..._FANCY_TAIL=y), and tail buffers only
# 4 bytes. Reading through get_image (not the file) keeps this correct if the
# image ever arrives inside a gzip/xz wrapper.
falcon_image_be32() {
	local img="$1" off="$2"

	(get_image "$img" | head -c $((off + 4)) | tail -c 4) 2>/dev/null | \
		hexdump -v -n 4 -e '1/1 "%02x"'
}

platform_check_image() {
	local part_size file_size magic ih_size rootfs_off rootfs_magic
	local kernel_span max_kernel_size

	[ "$#" -gt 1 ] && return 1

	# ---- 1. the partition we are told to write must actually exist ----------
	# Property test, not a board-name test: this platform.sh is shared by every
	# falcon device, and the precondition is simply that PART_NAME resolves.
	# Without this, mtd falls through to open("linux") in the CWD and the failure
	# arrives only after sysupgrade has killed userspace.
	part_size="$(mtd_get_part_size "$PART_NAME")"
	case "$part_size" in
	""|*[!0-9]*|0)
		v "No usable mtd partition named \"$PART_NAME\" (mtd_get_part_size gave \"$part_size\")."
		v "This kernel's partition map does not match platform.sh -- see /proc/mtd."
		[ -r /proc/mtd ] && sed 's/^/  /' /proc/mtd >&2
		notify_firmware_test_result target_partition_present 0
		return 74
		;;
	esac
	notify_firmware_test_result target_partition_present 1

	# ---- 2. it must start with a legacy U-Boot uImage header ---------------
	# U-Boot bootm and mtdsplit_uimage both key on 0x27051956 at offset 0
	# (mtdsplit_uimage.c uimage_verify_default(); IH_MAGIC).
	magic="$(get_magic_long "$1")"
	if [ "$magic" != "27051956" ]; then
		v "Invalid image: expected a uImage magic 27051956 at offset 0, got \"$magic\"."
		notify_firmware_test_result uimage_magic 0
		return 74
	fi
	notify_firmware_test_result uimage_magic 1

	# ---- 3. the declared kernel length must be sane ------------------------
	# ih_size is the big-endian u32 at offset 12; the payload starts at 64.
	ih_size="$(falcon_image_be32 "$1" 12)"
	case "$ih_size" in
	""|*[!0-9a-fA-F]*)
		v "Invalid image: could not read the uImage ih_size field."
		notify_firmware_test_result uimage_size_sane 0
		return 74
		;;
	esac
	ih_size=$((0x$ih_size))
	# Size as default_do_upgrade will actually pipe it: get_image auto-decompresses
	# a gzip/bzip2/xz wrapper, so the on-flash length is get_image's output length,
	# not the file's length on disk.
	file_size="$(get_image "$1" | wc -c)"
	kernel_span=$((64 + ih_size))
	if [ "$ih_size" -le 0 ] || [ "$kernel_span" -ge "$file_size" ]; then
		v "Invalid image: uImage ih_size=$ih_size does not fit the $file_size-byte file."
		notify_firmware_test_result uimage_size_sane 0
		return 74
	fi
	notify_firmware_test_result uimage_size_sane 1

	# ---- 4. a squashfs must sit exactly where mtdsplit will look ------------
	# __mtdsplit_parse_uimage() calls mtd_find_rootfs_from(master, uimage_offset
	# + uimage_size, ...) and mtd_find_rootfs_from probes that EXACT offset
	# first. mtd_check_rootfs_magic() tests le32(magic) == SQUASHFS_MAGIC
	# (0x73717368), i.e. the on-flash bytes "hsqs" = 68 73 71 73. Without this
	# the kernel boots and then has no rootfs -- and CONFIG_MTD_ROOTFS_ROOT_DEV
	# has nothing named "rootfs" to point ROOT_DEV at.
	rootfs_off="$kernel_span"
	rootfs_magic="$(falcon_image_be32 "$1" "$rootfs_off")"
	if [ "$rootfs_magic" != "68737173" ]; then
		v "Invalid image: no squashfs at offset $rootfs_off (found \"$rootfs_magic\", want 68737173 = \"hsqs\")."
		v "mtdsplit would find no rootfs, so the flashed kernel would boot with no root filesystem."
		notify_firmware_test_result rootfs_at_split_offset 0
		return 74
	fi
	notify_firmware_test_result rootfs_at_split_offset 1

	# ---- 5. the whole file must fit the partition ---------------------------
	# default_do_upgrade pipes the file through unchanged, INCLUDING the fwtool
	# metadata (and signature) trailer, which the build appends AFTER
	# Build/check-size -- so IMAGE_SIZE at build time does not bound what gets
	# written here. mtd write prints "Insufficient space." and exit(1)s on a
	# short write, but only after having already erased and written up to the
	# partition end, which destroys the slot. Refuse instead.
	if [ "$file_size" -gt "$part_size" ]; then
		v "Image too big for \"$PART_NAME\": $file_size > $part_size bytes."
		v "mtd write would erase and partially fill the slot before failing."
		notify_firmware_test_result fits_partition 0
		return 74
	fi
	notify_firmware_test_result fits_partition 1

	# ---- 6. U-Boot must be willing to copy the whole kernel ----------------
	# ADVISORY IF UNREADABLE, REFUSAL IF READABLE AND TOO SMALL. This is the one
	# check that is about the ENVIRONMENT rather than the image, so it returns 1
	# (invalid but forceable) not 74: an operator who has already raised
	# max_kernel_size in U-Boot's RAM-only env, which fw_printenv cannot see, is
	# entitled to override with `sysupgrade -F`.
	max_kernel_size="$(falcon_uboot_env_get max_kernel_size)"
	case "$max_kernel_size" in
	"")
		v "WARNING: could not read U-Boot \${max_kernel_size} -- CHECK 6 DID NOT RUN."
		v "U-Boot copies only that many bytes of the slot before bootm; if it is smaller"
		v "than $kernel_span, the flashed image will fail bootm's data CRC and will not boot."
		;;
	*)
		max_kernel_size="${max_kernel_size#0x}"
		case "$max_kernel_size" in
		*[!0-9a-fA-F]*|"")
			v "WARNING: \${max_kernel_size} = \"$max_kernel_size\" is not hex -- CHECK 6 DID NOT RUN."
			return 0
			;;
		esac
		max_kernel_size=$((0x$max_kernel_size))
		if [ "$kernel_span" -gt "$max_kernel_size" ]; then
			v "U-Boot would not load this kernel: \${max_kernel_size} = $max_kernel_size but the uImage is $kernel_span bytes."
			v "bootm verifies ih_size bytes and would report \"Bad Data CRC\"; the unit would fall back to the other slot only if that slot's imageN_is_valid is 0."
			v "Fix the environment first, then re-run, e.g. from U-Boot:  setenv max_kernel_size 300000 ; saveenv"
			v "(hex, no 0x -- U-Boot's sf read takes it as hex. 0x300000 = 3145728 leaves headroom and stays below ram_addr + mem.)"
			notify_firmware_test_result uboot_max_kernel_size 0
			return 1
		fi
		notify_firmware_test_result uboot_max_kernel_size 1
		;;
	esac

	return 0
}

platform_do_upgrade() {
	# Plain NOR firmware-partition write. default_do_upgrade appends the config
	# tarball as a jffs2 file (mtd -j "$UPGRADE_BACKUP") when SAVE_CONFIG=1,
	# which lands in the "rootfs_data" sub-partition mtdsplit_squashfs creates
	# inside "$PART_NAME" -- so PART_NAME must span kernel + rootfs +
	# rootfs_data, i.e. the whole slot. It does.
	# 🔴 FORCE A WHOLE-PARTITION ERASE. Added 2026-09-03.
	#    default_do_upgrade runs `mtd $MTD_ARGS ... write - "$PART_NAME"`, and plain `mtd write`
	#    erases only as much as it WRITES. Our image is 7,340,301 B in a 7,602,176 B slot, so
	#    **261,875 bytes of the previous jffs2 tail would survive the upgrade.**
	#    That is verbatim the failure the firmware author documents (changelog, 2023.10.11 item
	#    8b): "my firmware does not contain a jffs2 partition and is smaller than the actual
	#    partition, and the auto-flash tool erases only the firmware-sized region rather than the
	#    whole partition, which can leave the jffs2 partition abnormal and therefore unable to
	#    save configuration" — and he notes his own web sysupgrade already passes the full-erase
	#    parameter. Symptom is NOT a failed flash: it boots fine and then silently will not
	#    persist config, which is a miserable thing to debug after the fact.
	# ⚠ MTD_ARGS is a plain (non-local) variable read by default_do_upgrade at
	#   package/base-files/files/lib/upgrade/common.sh:313/315, so injecting it here is the
	#   supported seam — no need to duplicate the mtd invocation.
	# ⚠ `-e` composes with the `-j "$UPGRADE_BACKUP"` that default_do_upgrade adds when
	#   SAVE_CONFIG=1: mtd's own usage lists them as independent options ("-e <device> erase
	#   <device> before executing the command" / "-j <name> integrate <file> into jffs2 data").
	#   Erase-then-write-then-append is the order we want.
	MTD_ARGS="-e $PART_NAME"
	default_do_upgrade "$1"
}
