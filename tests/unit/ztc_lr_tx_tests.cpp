#include "test.h"
#include <cerrno>

extern "C" int ztc_lr_attempt(int fault, int *observed);

TEST(lr_launch, "ZTC-LRTX-001", "Every failed LR11xx setup write stops TX and restores DIO1") {
	int bus[5];
	CHECK(ztc_lr_attempt(0, bus) == 0);
	CHECK(bus[0] == 11 && bus[1] == 1 && bus[2] && bus[3] == 0x12 && bus[4] == 0xaa);
	for (int fault = 1; fault <= 11; fault++) {
		CHECK(ztc_lr_attempt(fault, bus) == -EIO);
		CHECK(bus[0] == fault && bus[1] == (fault == 11) && bus[2]);
		if (fault == 4) CHECK(bus[3] == 0x2b);
		if (fault == 9) CHECK(bus[4] == 0x55);
	}
}
