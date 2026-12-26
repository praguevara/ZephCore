/* SPDX-License-Identifier: MIT */
#ifndef SIM_FLASH_H
#define SIM_FLASH_H
#include <setjmp.h>
#include <meshfw.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>

#include "app.h"

#define PAGE ((uint32_t)MESHFW_PAGE)

/* Bytes in one write. 16 is the RRAM of the nRF54L: no erase needed, a write replaces what was there. */
#ifndef UNIT
#define UNIT 4u
#endif
#define RRAM (UNIT == 16)

#define BOOT_BYTES 0x10000u
extern uint8_t flash[2 * SLOT_BYTES + BOOT_BYTES];	/* slot 0, slot 1, the bootloader */
extern const struct flash_area area[3];
void put_bootloader(bool ours);
extern unsigned long ops;		/* writes and erases so far */
extern unsigned long longest;		/* and in the longest swap */
extern long cut;			/* power goes at the cut-th write or erase from now; -1 never */
extern jmp_buf dark;			/* and this is where it continues */
extern unsigned failed;

uint32_t rnd(uint32_t n);
void check(bool ok, const char *what, unsigned run);
bool run_mcuboot(unsigned run, unsigned cuts);
#define run_loader run_mcuboot
void flash_blank(void);
static inline void idle(void) {}
const struct app *app(int image);
void lose_mcuboot(void);		/* a start that ends without power somewhere in the swap */
#endif
