# SPDX-License-Identifier: GPL-2.0-only
#
# A/B dual-slot sysupgrade helper for CZ.NIC Turris Omnia (mvebu).
#
# Partition layout on eMMC / SATA:
#   p1 (FAT)      : boot.scr, slot_a/{zImage,*.dtb}, slot_b/{zImage,*.dtb}
#   p2 (rootfs_a) : Slot A rootfs
#   p3 (rootfs_b) : Slot B rootfs
#
# When p3 is present, flashes ONLY the inactive slot from the standard
# OpenWrt sysupgrade.img.gz disk image and configures U-Boot env for
# automatic rollback. When p3 is absent, falls back to legacy_sdcard_do_upgrade.

turris_omnia_get_current_slot() {
	local slot
	slot=$(sed -n 's/.*ab_slot=\([ab]\).*/\1/p' /proc/cmdline 2>/dev/null)
	if [ "$slot" = "a" ] || [ "$slot" = "b" ]; then
		echo "$slot"
		return
	fi

	local rootdev
	rootdev=$(awk '$2 == "/" && $1 ~ /^\/dev\// { print $1; exit }' /proc/mounts 2>/dev/null)
	case "$rootdev" in
	*p3|*3) echo "b" ;;
	*)      echo "a" ;;
	esac
}

turris_omnia_ab_do_upgrade() {
	local img="$1"
	local diskdev bootdev rootdev_a rootdev_b
	local cur_slot target_slot target_rootdev
	local p1_start p1_size p2_start p2_size
	local loopdev

	export_bootdevice && export_partdevice diskdev 0 || {
		v "Unable to determine boot device, falling back to legacy upgrade"
		legacy_sdcard_do_upgrade "$img"
		return $?
	}

	if ! export_partdevice rootdev_b 3; then
		v "Partition 3 (rootfs_b) not found; using legacy single-slot upgrade (run 'ab-ctl init' to enable A/B)"
		legacy_sdcard_do_upgrade "$img"
		return $?
	fi

	export_partdevice bootdev 1 && export_partdevice rootdev_a 2 || {
		v "Unable to locate boot (p1) or rootfs_a (p2) partition"
		return 1
	}

	cur_slot=$(turris_omnia_get_current_slot)
	if [ "$cur_slot" = "a" ]; then
		target_slot="b"
		target_rootdev="/dev/$rootdev_b"
	else
		target_slot="a"
		target_rootdev="/dev/$rootdev_a"
	fi

	# Parse MBR partition table from sysupgrade.img.gz
	get_image "$img" | dd of=/tmp/omnia_mbr.bin bs=512 count=1 2>/dev/null
	get_partitions /tmp/omnia_mbr.bin /tmp/omnia_partmap.image || {
		v "Failed to parse partition table from upgrade image"
		return 1
	}

	p1_start=$(awk '$1 == 1 { print $2 }' /tmp/omnia_partmap.image)
	p1_size=$(awk '$1 == 1 { print $3 }' /tmp/omnia_partmap.image)
	p2_start=$(awk '$1 == 2 { print $2 }' /tmp/omnia_partmap.image)
	p2_size=$(awk '$1 == 2 { print $3 }' /tmp/omnia_partmap.image)

	if [ -z "$p1_start" ] || [ -z "$p1_size" ] || [ -z "$p2_start" ] || [ -z "$p2_size" ]; then
		v "Invalid partition offsets in upgrade image"
		return 1
	fi

	v "Turris Omnia A/B upgrade: active slot=${cur_slot}, flashing inactive slot=${target_slot} (${target_rootdev})"

	# 1. Extract new boot FAT image and update /boot/slot_<target>/ + boot.scr
	get_image "$img" | dd of=/tmp/omnia_new_boot.img ibs=512 obs=1M skip="$p1_start" count="$p1_size" 2>/dev/null
	mkdir -p /tmp/omnia_boot /tmp/omnia_new_boot
	mount -o rw,noatime "/dev/$bootdev" /tmp/omnia_boot || {
		v "Failed to mount /dev/$bootdev"
		return 1
	}

	loopdev=$(losetup -f)
	losetup -r "$loopdev" /tmp/omnia_new_boot.img && mount -o ro "$loopdev" /tmp/omnia_new_boot || {
		umount /tmp/omnia_boot 2>/dev/null
		losetup -d "$loopdev" 2>/dev/null
		v "Failed to mount extracted boot image"
		return 1
	}

	mkdir -p "/tmp/omnia_boot/slot_${target_slot}"
	cp -f /tmp/omnia_new_boot/zImage "/tmp/omnia_boot/slot_${target_slot}/zImage"
	cp -f /tmp/omnia_new_boot/*.dtb "/tmp/omnia_boot/slot_${target_slot}/" 2>/dev/null || true

	# Update boot.scr to latest A/B bootscript
	[ -f /tmp/omnia_new_boot/boot.scr ] && cp -f /tmp/omnia_new_boot/boot.scr /tmp/omnia_boot/boot.scr

	# Preserve active slot kernel/dtb into slot_<cur> on first A/B migration
	if [ ! -f "/tmp/omnia_boot/slot_${cur_slot}/zImage" ] && [ -f "/tmp/omnia_boot/zImage" ]; then
		mkdir -p "/tmp/omnia_boot/slot_${cur_slot}"
		cp -f /tmp/omnia_boot/zImage "/tmp/omnia_boot/slot_${cur_slot}/zImage"
		cp -f /tmp/omnia_boot/*.dtb "/tmp/omnia_boot/slot_${cur_slot}/" 2>/dev/null || true
	fi

	date -u +"%Y-%m-%d %H:%M:%S UTC" > "/tmp/omnia_boot/slot_${target_slot}/flashed_at"

	sync
	umount /tmp/omnia_new_boot
	losetup -d "$loopdev" 2>/dev/null
	umount /tmp/omnia_boot
	rm -f /tmp/omnia_new_boot.img /tmp/omnia_mbr.bin /tmp/omnia_partmap.image

	# 2. Flash new rootfs to inactive slot partition
	v "Writing rootfs to ${target_rootdev}..."
	get_image_dd "$img" of="$target_rootdev" ibs=512 obs=1M skip="$p2_start" count="$p2_size" conv=fsync

	# 3. Update U-Boot A/B env for automatic rollback on boot failure
	if command -v fw_setenv >/dev/null 2>&1; then
		v "Setting U-Boot A/B env: ab_active=${cur_slot}, ab_try=${target_slot}, ab_tries=2"
		fw_setenv ab_active "$cur_slot"
		fw_setenv ab_try "$target_slot"
		fw_setenv ab_tries 2
	else
		v "WARNING: fw_setenv not found; cannot update U-Boot A/B env!"
	fi

	sync
	sleep 1
	return 0
}
