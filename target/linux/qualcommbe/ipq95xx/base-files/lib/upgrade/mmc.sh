#
# Copyright (C) 2016 lede-project.org
#

# Generic MMC/NVMe upgrade script with A/B dual-slot support for Turris Omnia NG.
#
# Partition layout:
#   p1 ("boot")     : ext4 boot partition with /boot/boot.scr, /boot/slot_a/, /boot/slot_b/
#   p2 ("rootfs" or "rootfs_a") : Slot A rootfs (squashfs + f2fs rootfs_data)
#   p3 ("rootfs_b") : Slot B rootfs (squashfs + f2fs rootfs_data)
#
# When p3 ("rootfs_b") is present, sysupgrade flashes ONLY the inactive slot,
# updates U-Boot env (ab_active / ab_try / ab_tries=2), and leaves the active
# slot completely untouched for instant rollback.
# When p3 is absent, falls back to legacy single-slot upgrade.

. /lib/functions.sh

mmc_get_current_slot() {
	local slot
	slot=$(sed -n 's/.*ab_slot=\([ab]\).*/\1/p' /proc/cmdline 2>/dev/null)
	if [ "$slot" = "a" ] || [ "$slot" = "b" ]; then
		echo "$slot"
		return
	fi

	# Fallback: detect from active root device partition number
	local rootdev
	rootdev=$(awk '$2 == "/" && $1 ~ /^\/dev\// { print $1; exit }' /proc/mounts 2>/dev/null)
	case "$rootdev" in
	*p3|*3) echo "b" ;;
	*)      echo "a" ;;
	esac
}

mmc_find_slot_b_part() {
	local rootfs_a="$1"
	local part_b

	part_b=$(find_mmc_part "rootfs_b" 2>/dev/null)
	if [ -n "$part_b" ] && [ -b "$part_b" ]; then
		echo "$part_b"
		return 0
	fi

	# Derive p3 from p2 on the same block device (e.g. /dev/mmcblk0p2 -> /dev/mmcblk0p3)
	case "$rootfs_a" in
	*p2)
		part_b="${rootfs_a%p2}p3"
		[ -b "$part_b" ] && echo "$part_b" && return 0
		;;
	esac

	return 1
}

mmc_do_upgrade() {
	local tar_file="$1"
	local rootfs_a=
	local rootfs_b=
	local kernel=
	local ab_mode=0
	local cur_slot="a"
	local target_slot="a"
	local target_rootfs=

	[ -z "$kernel" ] && kernel=$(find_mmc_part "${kernelname}")
	[ -z "$rootfs_a" ] && rootfs_a=$(find_mmc_part "${rootfsname}")
	[ -z "$rootfs_a" ] && rootfs_a=$(find_mmc_part "rootfs_a")

	[ -z "$kernel" ] && echo "Upgrade failed: kernel partition not found! Rebooting..." && reboot -f
	[ -z "$rootfs_a" ] && echo "Upgrade failed: rootfs partition not found! Rebooting..." && reboot -f

	rootfs_b=$(mmc_find_slot_b_part "$rootfs_a")
	if [ -n "$rootfs_b" ]; then
		ab_mode=1
		cur_slot=$(mmc_get_current_slot)
		if [ "$cur_slot" = "a" ]; then
			target_slot="b"
			target_rootfs="$rootfs_b"
		else
			target_slot="a"
			target_rootfs="$rootfs_a"
		fi
		echo "A/B upgrade: active slot=${cur_slot}, flashing inactive slot=${target_slot} (${target_rootfs})"
	else
		ab_mode=0
		target_rootfs="$rootfs_a"
		echo "Legacy single-slot upgrade (rootfs_b not found; run 'ab-ctl init' to enable A/B)"
	fi

	mmc_do_flash "$tar_file" "$kernel" "$target_rootfs" "$ab_mode" "$cur_slot" "$target_slot"

	return 0
}

mmc_do_flash() {
	local tar_file=$1
	local kernel_part=$2
	local rootfs_part=$3
	local ab_mode=${4:-0}
	local cur_slot=${5:-a}
	local target_slot=${6:-a}

	losetup --detach-all || {
		echo "Failed to detach all loop devices. Skip this try."
		reboot -f
	}

	local board_dir=$(tar tf "$tar_file" | grep -m 1 '^sysupgrade-.*/$')
	board_dir=${board_dir%/}

	echo "Mounting boot partition and flashing Kernel & DTB..."
	mkdir -p /tmp/new_boot
	mount "$kernel_part" /tmp/new_boot || {
		echo "ERROR: Failed to mount boot partition!"
		sleep 5
		reboot -f
	}

	local boot_subdir="/tmp/new_boot/boot"
	if [ "$ab_mode" = "1" ]; then
		boot_subdir="/tmp/new_boot/boot/slot_${target_slot}"
		mkdir -p "$boot_subdir"
	fi

	echo "Flashing pure Image to ${boot_subdir}/Image..."
	tar xf "$tar_file" "${board_dir}/kernel" -O > "${boot_subdir}/Image"

	echo "Flashing Device Tree to ${boot_subdir}..."
	local env_dtb=$(fw_printenv -n fdtfile 2>/dev/null)
	local dtb_name=""

	if [ -n "$env_dtb" ]; then
		dtb_name=$(basename "$env_dtb")
		echo "Detected DTB name from U-Boot env: $dtb_name"
		tar xf "$tar_file" "${board_dir}/dtb" -O > "${boot_subdir}/${dtb_name}"
	else
		local existing_dtb=$(ls /tmp/new_boot/boot/*.dtb "${boot_subdir}"/*.dtb 2>/dev/null | head -n 1)
		if [ -n "$existing_dtb" ]; then
			dtb_name=$(basename "$existing_dtb")
			tar xf "$tar_file" "${board_dir}/dtb" -O > "${boot_subdir}/${dtb_name}"
		else
			tar xf "$tar_file" "${board_dir}/dtb" -O > "${boot_subdir}/ipq9574-turris-omnia-ng.dtb"
		fi
	fi

	if tar tf "$tar_file" "${board_dir}/boot.scr" >/dev/null 2>&1; then
		echo "Updating /boot/boot.scr..."
		tar xf "$tar_file" "${board_dir}/boot.scr" -O > /tmp/new_boot/boot/boot.scr
	fi

	if [ "$ab_mode" = "1" ]; then
		# Ensure active slot also has its slot directory populated on first A/B migration
		local active_subdir="/tmp/new_boot/boot/slot_${cur_slot}"
		if [ ! -f "${active_subdir}/Image" ] && [ -f "/tmp/new_boot/boot/Image" ]; then
			mkdir -p "$active_subdir"
			cp -a /tmp/new_boot/boot/Image "${active_subdir}/Image"
			cp -a /tmp/new_boot/boot/*.dtb "${active_subdir}/" 2>/dev/null || true
		fi
		date -u +"%Y-%m-%d %H:%M:%S UTC" > "${boot_subdir}/flashed_at"
	fi

	sync
	umount /tmp/new_boot

	echo "Flashing rootfs to ${rootfs_part}..."
	tar xf "$tar_file" "${board_dir}/root" -O > "${rootfs_part}"

	# a padded rootfs is needed for overlay fs creation
	local offset=$(tar xf "$tar_file" "${board_dir}/root" -O | wc -c)
	[ "$offset" -lt 65536 ] && {
		echo "Wrong size for rootfs: $offset"
		sleep 10
		reboot -f
	}

	# Mount loop for rootfs_data
	local loopdev="$(losetup -f)"
	losetup -o "$offset" "$loopdev" "$rootfs_part" || {
		echo "Failed to mount looped rootfs_data."
		sleep 10
		reboot -f
	}

	echo "Format new rootfs_data at position ${offset}."
	mkfs.f2fs -f -q -l rootfs_data "$loopdev"
	mkdir -p /tmp/new_root
	mount -t f2fs "$loopdev" /tmp/new_root && {
		if [ -n "$UPGRADE_BACKUP" ] && [ -f "$UPGRADE_BACKUP" ]; then
			echo "Saving config to rootfs_data at position ${offset}."
			cp -v "$UPGRADE_BACKUP" "/tmp/new_root/$BACKUP_FILE"
		fi
		umount /tmp/new_root
	}

	# Cleanup
	losetup -d "$loopdev" >/dev/null 2>&1

	if [ "$ab_mode" = "1" ]; then
		if command -v fw_setenv >/dev/null 2>&1; then
			echo "Setting U-Boot A/B env: ab_active=${cur_slot}, ab_try=${target_slot}, ab_tries=2"
			fw_setenv ab_active "$cur_slot"
			fw_setenv ab_try "$target_slot"
			fw_setenv ab_tries 2
		else
			echo "WARNING: fw_setenv not found; cannot update U-Boot A/B env!"
		fi
	fi

	sync
	umount -a
	reboot -f
}
