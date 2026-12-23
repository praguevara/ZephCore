/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <zephyr/drivers/lora/zc_lora_timing.h>

/* The acquisition timing is measured only for this split profile. */
static inline bool ztc_lr_split(uint8_t sf, uint32_t hz, uint16_t preamble)
{
	return sf == 7 && hz == 62500 && preamble == 32;
}

static inline struct zc_lora_rx_duty ztc_lr_window(uint8_t sf, uint32_t hz,
		uint16_t short_pre, uint16_t long_pre, uint16_t detect,
		uint32_t margin, uint32_t trans)
{
	bool split = short_pre == 16 && ztc_lr_split(sf, hz, long_pre);
	struct zc_lora_rx_duty w = zc_lora_rx_duty_window(sf, hz, short_pre,
							split ? 5 : detect, margin, trans);

	if (split && w.reason == ZC_LORA_RX_DUTY_OK) {
		/* Sleep must fit the short preamble, acquisition must cover the long one. */
		uint32_t sym = (uint32_t)((1000000ULL << sf) / hz);

		w.rx_us = ((long_pre + 14U) * sym - w.sleep_us + 1U) / 2U;
	}
	return w;
}
