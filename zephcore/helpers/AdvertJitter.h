/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>
#include <mesh/Utils.h>

namespace ztc {

/* Delay to the next periodic advert: the interval +/- 10 %, drawn for each advert,
 * so nodes powered up together drift apart (ztc ADR 0048). */
inline uint32_t advertDelayMs(uint32_t interval_ms, mesh::RNG& rng)
{
	const uint32_t spread = interval_ms / 10;

	return interval_ms - spread + rng.nextInt(0, 2 * spread + 1);
}

} // namespace ztc
