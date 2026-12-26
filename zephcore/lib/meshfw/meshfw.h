/* SPDX-License-Identifier: MIT
 * meshfw: firmware patches over LoRa, only the ones an admin ordered. Portable core: no heap, no RTOS, no
 * MeshCore types. */
#ifndef MESHFW_H
#define MESHFW_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define MESHFW_MAX_FRAME 162 /* RAW_CUSTOM payload: a stock companion passes 172 - 2 - path */
#define MESHFW_PATH      8   /* longest path in bytes: 4 repeaters with 2-byte hashes */
#define MESHFW_REPLY     160 /* longest CLI reply, terminator included */
#ifndef MESHFW_PAGE
#define MESHFW_PAGE 4096 /* erase unit of the flash; 8192 works too */
#endif
#define MESHFW_SIZE    2048  /* >= meshfw_size(), for a static buffer (align 8) */
#define MESHFW_SCRATCH 22528 /* >= meshfw_scratch(), align 8 */

enum meshfw_area {
	MESHFW_RUNNING, /* slot A, read only */
	MESHFW_STAGE,   /* where the loader wants the new image (zcboot: slot B + one page), up to STORE */
	MESHFW_STORE,   /* tail of slot B: manifest page, then tag pages and patch */
	MESHFW_STATE,   /* two pages for the core's own records */
};

enum meshfw_boot { MESHFW_BOOT_CONFIRMED, MESHFW_BOOT_TRIAL, MESHFW_BOOT_REVERTED };

/* Repeaters on the way, the one nearest to the sender first */
struct meshfw_path {
	uint8_t count, hash_size; /* hash_size 1 or 2 */
	uint8_t hash[MESHFW_PATH];
};

/* What the product must supply. Callbacks return 0 on success, negative on error. */
struct meshfw_port {
	void *ctx;
	/* flash, from both threads: write needs 4-byte alignment and erased cells, or cells holding the same
	 * data half written; erase is one MESHFW_PAGE */
	int (*read)(void *ctx, enum meshfw_area a, uint32_t off, void *buf, uint32_t len);
	int (*write)(void *ctx, enum meshfw_area a, uint32_t off, const void *buf, uint32_t len);
	int (*erase)(void *ctx, enum meshfw_area a, uint32_t off);
	uint32_t (*size)(void *ctx, enum meshfw_area a);
	uint32_t (*running_len)(void *ctx); /* bytes of the running image */
	/* radio: lowest priority; path NULL = zero hop, else direct-routed. airtime in ms of a frame with
	 * that many bytes of path and payload; quiet = ms since any packet; busy = 0..100 */
	int (*send)(void *ctx, const uint8_t *frame, uint32_t len, const struct meshfw_path *path);
	uint32_t (*airtime)(void *ctx, uint32_t len);
	bool (*idle)(void *ctx);
	uint32_t (*rand32)(void *ctx);
	uint32_t (*battery_mv)(void *ctx); /* 0 = unknown */
	/* loader; arm and go_back run on the worker thread and may take seconds, everything else on the main
	 * thread */
	enum meshfw_boot (*boot_state)(void *ctx);
	int (*preflight)(void *ctx); /* 0 = this node can take an update, else one of these: */
#define MESHFW_PF_NO_LOADER  (-1)
#define MESHFW_PF_BOOTLOADER (-2)
#define MESHFW_PF_EXT        (-3)                                   /* the external flash does not answer */
	int (*arm)(void *ctx, uint32_t len, const uint8_t sha[32]); /* files the job; does not reset */
	int (*confirm)(void *ctx);
	int (*go_back)(void *ctx); /* files the way back, in or after a trial */
	void (*reset)(void *ctx, uint32_t delay_ms);
	/* before arm() and go_back(): save identity, preferences and wall clock. `next` tells how the
	 * firmware to come stores its settings. identity_ok(): running identity equals the saved one */
	int (*save_critical)(void *ctx, uint8_t next);
	bool (*identity_ok)(void *ctx);
	/* health probes: start one; results arrive through meshfw_evidence() */
	void (*probe)(void *ctx, uint32_t what);
	void (*wake_worker)(void *ctx); /* meshfw_work() has something to do */
};

/* evidence bits; also the `what` of probe() */
#define MESHFW_EV_HEARD    0x01
#define MESHFW_EV_ANSWERED 0x02 /* a neighbour answered a discover */
#define MESHFW_EV_TRACE    0x04 /* TRACE me>n>me>n>me came back */
#define MESHFW_EV_FLOOD    0x08 /* a flood I forwarded was forwarded on by someone else */
#define MESHFW_EV_ALL      0x0f

struct meshfw; /* opaque; size from meshfw_size() */
size_t meshfw_size(void);
/* product: "zephcore/<board>/<role>"; settings: goes up when older firmware cannot read what this one writes
 */
int meshfw_init(struct meshfw *m, const struct meshfw_port *port, const char *product, uint32_t version,
		uint8_t settings, uint64_t now_ms);
/* main thread. Returns ms until it wants to be called again. */
uint32_t meshfw_tick(struct meshfw *m, uint64_t now_ms);
/* Every RAW_CUSTOM frame heard, also one that still has hops to go. Call meshfw_tick() after this, after
 * meshfw_cli() and after meshfw_work() returned false. */
void meshfw_on_frame(struct meshfw *m, const uint8_t *frame, uint32_t len, uint64_t now_ms);
void meshfw_evidence(struct meshfw *m, uint32_t bits, uint64_t now_ms);
/* Worker: a preemptible thread below the main one. True while there is more. At most one page of flash work
 * per call, except: the rebuild runs the patch decoder to its end inside one call (seconds), and arm() and
 * go_back() are one call each. None of them holds a lock, so only threads of the same or a lower priority
 * wait. scratch >= meshfw_scratch(), 8-byte aligned; need not keep its contents between calls. */
size_t meshfw_scratch(void);
bool meshfw_work(struct meshfw *m, void *scratch);
/* `cmd` is the whole line ("fw ...", "set fw. ...", "get fw. ..."). usb = typed on the cable. Returns false
 * if not ours. */
bool meshfw_cli(struct meshfw *m, const char *cmd, bool usb, char reply[MESHFW_REPLY], uint64_t now_ms);
bool meshfw_in_trial(const struct meshfw *m); /* callers refuse reboot/radio changes and storage formatting */
#ifdef __cplusplus
}
#endif
#endif
