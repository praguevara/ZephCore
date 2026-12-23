/* SPDX-License-Identifier: MIT  nRF52840 glue: vectors, NVMC, jump. No libc, no interrupts, no .data/.bss. */
#include "zcboot.h"
#define R(a) (*(volatile uint32_t *)(a))
#define NVMC 0x4001E000u

extern uint32_t __stack[];
void Reset_Handler(void);
_Static_assert(LOG + 3 * ZC_MAXP + TRIES + 6 <= PAGE / 4, "job page too small");
static void Fault(void);

__attribute__((section(".vectors"), used)) static void (*const vec[16])(void) = {
	(void (*)(void))__stack, Reset_Handler, Fault, Fault, Fault, Fault, Fault, Fault,
	Fault, Fault, Fault, Fault, Fault, Fault, Fault, Fault};

uint32_t fl_rd(uint32_t a) { return R(a); }
static void nv(uint32_t mode) { R(NVMC + 0x504) = mode; __asm__ volatile("dsb\n isb"); }
static void busy(void) { while (!(R(NVMC + 0x400) & 1)) {} }
void fl_wr(uint32_t a, uint32_t v) { nv(1); R(a) = v; busy(); nv(0); }
void fl_er(uint32_t a) { nv(2); R(NVMC + 0x508) = a; busy(); nv(0); }

/* A supply that keeps collapsing must not erase the same page all night: 2, 4, 8 ... 1024 s. TIMER0 at 31250 Hz. */
void fl_settle(uint32_t n)
{
	uint32_t ticks = n ? 31250u << (n < 10 ? n : 10) : 0;

	R(0x40008508u) = 3;
	R(0x40008510u) = 9;
	R(0x4000800Cu) = 1;
	R(0x40008000u) = 1;
	do {
		R(0x40010600u) = 0x6E524635u;    /* feed a watchdog an earlier trial may have left running */
		R(0x40008040u) = 1;
	} while (R(0x40008540u) < ticks);
	R(0x40008004u) = 1;
}

/* Nothing bootable, or a fault in here: ask the UF2 bootloader for Bluetooth DFU, reachable without a cable. */
static void __attribute__((noreturn)) dead(void)
{
	R(0x4000051Cu) = 0xA8;                   /* POWER.GPREGRET = OTA DFU */
	__asm__ volatile("dsb");
	R(0xE000ED0Cu) = 0x05FA0004u;            /* AIRCR.SYSRESETREQ */
	for (;;) {}
}
static void Fault(void) { dead(); }

#ifdef TRIAL_WDT_S
static void wdt_start(void)
{
	R(0x4001050Cu) = 1;                      /* CONFIG: run in sleep, pause on debug halt */
	R(0x40010504u) = TRIAL_WDT_S * 32768u - 1;
	R(0x40010508u) = 1;
	R(0x40010000u) = 1;
}
#endif

void Reset_Handler(void)
{
	__asm__ volatile("cpsid i");
	static const struct zc_geo g = {ZC_BASE, ZC_MAXP};
	int r = zc_run(&g);
	uint32_t a = SLOT_A(&g), sp = R(a), pc = R(a + 4);

	if (r == ZC_DEAD || sp - 0x20000000u > 0x40000u || !(pc & 1) || pc - a >= ZC_MAXP * PAGE) {
		dead();
	}
#ifdef TRIAL_WDT_S
	if (r == ZC_TRIAL) {
		wdt_start();
	}
#endif
	for (uint32_t i = 0; i < 8; i++) {       /* write-protect this page until the next reset (first free ACL) */
		uint32_t acl = 0x4001E800u + 16u * i;

		if (!R(acl + 8)) {
			R(acl) = ZC_BASE; R(acl + 4) = PAGE; R(acl + 8) = 1u << 1;
			break;
		}
	}
	R(0xE000ED08u) = a;                      /* VTOR */
	__asm__ volatile("msr control, %2\n isb\n msr msp, %0\n cpsie i\n bx %1" :: "r"(sp), "r"(pc), "r"(0));
	__builtin_unreachable();
}
