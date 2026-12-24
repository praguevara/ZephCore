/* SPDX-License-Identifier: MIT */
#ifndef SIM_FLASH_H
#define SIM_FLASH_H
#include <setjmp.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>

#define PAGE 4096u

#define BOOT_BYTES 0x10000u
extern uint8_t flash[2 * SLOT_BYTES + BOOT_BYTES];	/* slot 0, slot 1, the bootloader */
extern const struct flash_area area[3];
void put_bootloader(bool ours);
extern unsigned long ops;		/* writes and erases so far */
extern long cut;			/* power goes at the cut-th write or erase from now; -1 never */
extern jmp_buf dark;			/* and this is where it continues */
extern unsigned failed;

uint32_t rnd(uint32_t n);
void check(bool ok, const char *what, unsigned run);
bool run_mcuboot(unsigned run, unsigned cuts);
#endif
