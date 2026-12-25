/* SPDX-License-Identifier: MIT
 * A P1 for node.c: internal flash at its real addresses, and the 2 MB flash chip behind six pins. */
#ifndef SIM_FLASH_H
#define SIM_FLASH_H
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <meshfw.h>
#include "app.h"

#define SLOT_BYTES 0xA3000u
extern uint8_t *const flash;		/* slot A */
extern long cut;			/* power goes at the cut-th write or erase from now; -1 never */
extern jmp_buf dark;			/* and this is where it continues */
extern unsigned failed;
#define HAS_CHIP
extern bool chip_dead;			/* the external flash does not answer */

uint32_t rnd(uint32_t n);
void check(bool ok, const char *what, unsigned run);
void put_bootloader(bool ours);
void flash_blank(void);
bool run_loader(unsigned run, unsigned cuts);
void idle(void);			/* nothing to do for a while: the chip goes to sleep */
const struct app *app(int image);
#endif
