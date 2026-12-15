// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

namespace bbs {

struct Reservation {
	uint32_t start;
	uint32_t size;
	uint32_t application;
	uint32_t slot;
	uint32_t tail;

	bool fits(uint32_t image) const
	{
		if (!image || !size || start <= application || start % 4096 || size % 4096 ||
		    slot > UINT32_MAX - application) return false;
		const uint32_t offset = start - application;
		return offset <= slot && image <= offset && size <= slot - offset &&
		       tail <= slot - offset - size;
	}
};

namespace volume {
int mount();
int close();
bool canReset();
int resetStep();
}
}
