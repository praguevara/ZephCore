/* SPDX-License-Identifier: MIT */
#ifndef APP_H
#define APP_H
#include "meshfw_flash.h"
struct app {
	void (*init)(void);
	int (*read)(void *, enum meshfw_area, uint32_t, void *, uint32_t);
	int (*write)(void *, enum meshfw_area, uint32_t, const void *, uint32_t);
	int (*erase)(void *, enum meshfw_area, uint32_t);
	uint32_t (*size)(void *, enum meshfw_area);
	uint32_t (*running_len)(void *);
	enum meshfw_boot (*boot_state)(void *);
	int (*preflight)(void *);
	int (*arm)(void *, uint32_t, const uint8_t[32]);
	int (*confirm)(void *);
	int (*go_back)(void *);
	const struct meshfw_image_tag *tag;
	const struct meshfw_keep *(*keep_get)(void);
	int (*keep_put)(struct meshfw_keep *);
	bool (*keep_start)(struct meshfw_keep *, uint8_t, uint8_t);
	bool (*keep_prefs_due)(uint8_t);
	void (*keep_clock)(uint32_t);
};
#endif
