/*
 * SPDX-License-Identifier: MIT
 * A listing that walks an array by index, streamed over many loop passes, while
 * items can be removed from the array.
 */
#pragma once

/* Item `removed` left the array and the ones after it moved down: keep `next` (the
 * item to send) on the same item. `end` is the bound taken when the listing began;
 * an item past it was never part of the listing. */
inline void listItemRemoved(int removed, int &next, int &end)
{
	if (removed < 0 || removed >= end) {
		return;
	}
	end--;
	if (removed < next) {
		next--;
	}
}
