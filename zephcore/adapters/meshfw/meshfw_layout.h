/*
 * SPDX-License-Identifier: MIT
 * How slot B is shared between an image and the package it was built from.
 */
#ifndef MESHFW_LAYOUT_H
#define MESHFW_LAYOUT_H

#include <stdint.h>

/* Pages for the package, at the top of slot B. The loader needs one page more than
 * the larger image; of the rest a quarter, rounded down, is left for the next image to grow into.
 * tools/meshfw/release.py computes the same. */
static inline uint32_t meshfw_store_pages(uint32_t slot_b_pages, uint32_t image_pages)
{
	uint32_t rest = slot_b_pages > image_pages + 1 ? slot_b_pages - 1 - image_pages : 0;

	return rest - rest / 4;
}
#endif
