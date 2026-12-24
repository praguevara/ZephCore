#!/bin/sh
# SPDX-License-Identifier: MIT
# build.sh <out>: needs the west workspace (bootloader/mcuboot)
set -e
cd "$(dirname "$0")"
root=../../.. mcu=$root/bootloader/mcuboot
S=$mcu/boot/bootutil/src
core="$(ls $root/zephcore/lib/meshfw/*.c | grep -v zcboot) $root/zephcore/lib/monocypher/monocypher.c $root/zephcore/lib/monocypher/monocypher-ed25519.c"
RRAM="-DUNIT=16u -DMCUBOOT_BOOT_MAX_ALIGN=16 -DMCUBOOT_SUPPORT_DEV_WITHOUT_ERASE"
while read -r name size page unit; do
	for prog in swap node; do
	gcc -std=gnu11 -g -O2 -w ${SAN--fsanitize=address,undefined -fno-sanitize-recover=all} -o "$1/$prog-$name" \
		-D__BOOTSIM__ -DMCUBOOT_USE_FLASH_AREA_GET_SECTORS -DMCUBOOT_HAVE_ASSERT_H -DMCUBOOT_HAVE_LOGGING -DMCUBOOT_IMAGE_NUMBER=1 \
		-DMCUBOOT_MAX_IMG_SECTORS=$((size / page)) -DMCUBOOT_SWAP_USING_MOVE=1 -DMCUBOOT_USE_TINYCRYPT \
		-DMCUBOOT_VALIDATE_PRIMARY_SLOT -DCONFIG_MCUBOOT_BOOTLOADER_MODE_SWAP_USING_MOVE=1 -DCONFIG_BOARD='"simulated"' \
		-DZEPHCORE_MESHFW_VERSION=0 -DCONFIG_ZEPHCORE_DATASTORE_LOG_LEVEL=0 -DCONFIG_FLASH_BASE_ADDRESS=0 \
		-DSLOT_BYTES=$((size))u -DMESHFW_PAGE=$page $([ "$unit" = 16 ] && echo $RRAM) \
		-Ishim -I$root/zephcore/adapters/meshfw -I$root/zephcore/lib/meshfw -I$mcu/sim/mcuboot-sys/csupport \
		-I$mcu/boot/bootutil/include -I$S -I$mcu/ext/tinycrypt/lib/include \
		-I$root/zephcore/lib/monocypher $prog.c flash.c $root/zephcore/adapters/meshfw/meshfw_mcuboot.c $root/zephcore/adapters/meshfw/meshfw_keep.c \
		$core $S/loader.c $S/bootutil_loader.c $S/bootutil_area.c $S/bootutil_misc.c \
		$S/bootutil_public.c $S/bootutil_img_hash.c $S/image_validate.c $S/swap_misc.c $S/swap_move.c $S/tlv.c $S/caps.c \
		$S/bootutil_find_key.c $S/fault_injection_hardening.c \
		$mcu/ext/tinycrypt/lib/source/sha256.c $mcu/ext/tinycrypt/lib/source/utils.c
	done
done < chips.txt
