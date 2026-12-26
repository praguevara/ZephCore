/* SPDX-License-Identifier: MIT
 * The loader as it is built for the P1, except the last jump: its registers are those of flash.c. */
#include <stdint.h>
uint32_t reg_rd(uint32_t a);
void reg_wr(uint32_t a, uint32_t v);
#define rd reg_rd
#define wr reg_wr
#define sync() ((void)0)
#define ZC_HOST
#define ZC_LOADER_ONLY
#define ZC_COPY_EXTERN
#define ZC_BASE 0x27000u
#define ZC_MAXP 163u
#define ZC_SLOT_B 0x12100000u
#define ZC_EXT_BASE 0x12000000u
#define ZC_EXT_SCK 21u
#define ZC_EXT_CS 25u
#define ZC_EXT_IO0 20u
#define ZC_EXT_IO1 24u
#define ZC_EXT_IO2 22u
#define ZC_EXT_IO3 23u
/* the application has the same functions with another flash driver */
#define fl_rd loader_rd
#define fl_wr loader_wr
#define fl_er loader_er
#define fl_cp loader_cp
#define fl_settle loader_settle
#define zc_run loader_run
#define zc_crc loader_crc
#define zc_request loader_request
#define zc_confirm loader_confirm
#include "../../../zephcore/lib/meshfw/zcboot.c"
#include "../../../zephcore/adapters/meshfw/loader/main_nrf.c"
uint32_t loader(void) { return choose(); }
