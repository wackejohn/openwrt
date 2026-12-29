include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/image.mk

DEVICE_VARS += BOOT_SCRIPT UBOOT

define Build/nvme-boot-scr
	rm -f $@-boot.scr
	sed -e 's#@DTB@#$(firstword $(DEVICE_DTS))#g' \
		$(BOOT_SCRIPT) > $@-new.bootscript
	mkimage -A arm64 -O linux -T script -C none -a 0 -e 0 -n boot -d $@-new.bootscript $@.boot.scr
endef

define Build/append-boot-scr-tar
	rm -rf $@.bscr
	mkdir -p $@.bscr/sysupgrade-$(BOARD_NAME)
	$(CP) $@.boot.scr $@.bscr/sysupgrade-$(BOARD_NAME)/boot.scr
	tar -rf $@ -C $@.bscr --owner=0 --group=0 --numeric-owner sysupgrade-$(BOARD_NAME)/boot.scr
	rm -rf $@.bscr
endef

define Build/nvme-boot-dir
	rm -fR $@.boot
	mkdir -p $@.boot/boot $@.boot/boot/slot_a
	$(CP) $(KDIR)/Image $@.boot/boot/Image
	$(CP) $(KDIR)/image-$(firstword $(DEVICE_DTS)).dtb $@.boot/boot/$(firstword $(DEVICE_DTS)).dtb
	$(CP) $(KDIR)/Image $@.boot/boot/slot_a/Image
	$(CP) $(KDIR)/image-$(firstword $(DEVICE_DTS)).dtb $@.boot/boot/slot_a/$(firstword $(DEVICE_DTS)).dtb
	$(CP) $@.boot.scr $@.boot/boot/boot.scr
endef

define Build/nvme-img
	GUID=`uuidgen` PADDING=1 $(SCRIPT_DIR)/gen_image_gpt.sh \
		$@ \
		$(if $(CONFIG_TARGET_KERNEL_PARTSIZE),$(CONFIG_TARGET_KERNEL_PARTSIZE),16) $@.boot \
		$(if $(CONFIG_TARGET_ROOTFS_PARTSIZE),$(CONFIG_TARGET_ROOTFS_PARTSIZE),1024) $(IMAGE_ROOTFS) \
		256
endef

define Device/Default
	PROFILES := Default
	KERNEL_LOADADDR := 0x41000000
	DEVICE_DTS = $$(SOC)-$(lastword $(subst _, ,$(1)))
	DEVICE_DTS_CONFIG := config@1
	DEVICE_DTS_DIR := ../dts
	IMAGES := sysupgrade.bin
	IMAGE/sysupgrade.bin = sysupgrade-tar | append-metadata
	IMAGE/sysupgrade.bin/squashfs :=
endef

define Device/FitImage
	KERNEL_SUFFIX := -uImage.itb
	KERNEL = kernel-bin | libdeflate-gzip | fit gzip $$(KDIR)/image-$$(DEVICE_DTS).dtb
	KERNEL_NAME := Image
endef

define Device/FitImageLzma
	KERNEL_SUFFIX := -uImage.itb
	KERNEL = kernel-bin | lzma | fit lzma $$(KDIR)/image-$$(DEVICE_DTS).dtb
	KERNEL_NAME := Image
endef

define Device/EmmcImage
	IMAGES += factory.bin
	IMAGE/factory.bin := append-rootfs | pad-rootfs | pad-to 64k
	IMAGE/sysupgrade.bin/squashfs := append-rootfs | pad-to 64k | sysupgrade-tar rootfs=$$$$@ | append-metadata
endef

define Device/UbiFit
	KERNEL_IN_UBI := 1
	IMAGES += factory.ubi
	IMAGE/factory.ubi := append-ubi
endef

define Device/NvmeImage
	IMAGES += nvme.img.gz
	IMAGE/nvme.img.gz := nvme-boot-scr | nvme-boot-dir | nvme-img | libdeflate-gzip | append-metadata
endef

include $(SUBTARGET).mk

$(eval $(call BuildImage))
