#include "test.h"
#include <cerrno>
#include <cstdint>

namespace {
// The included functions are the driver's, from patch 0003. The clock, the
// BUSY pin and the SPI bus are modeled here.
struct spi_dt_spec {};
struct spi_buf { void *buf; size_t len; };
struct spi_buf_set { spi_buf *buffers; int count; };
struct sx126x_hal_config { spi_dt_spec spi; };
struct device { const sx126x_hal_config *config; };
constexpr uint8_t SX126X_CMD_GET_STATUS = 0xC0;
constexpr uint32_t SX126X_BUSY_DEFAULT_TIMEOUT = 1000;

uint64_t now_us;
uint64_t busy_until_us;   // BUSY falls by itself at this time
bool wakes_on_edge;       // BUSY falls with the NSS edge
int edges, spi_error;

void k_busy_wait(uint32_t us) { now_us += us; }
void k_msleep(uint32_t ms) { now_us += ms * 1000U; }
bool sx126x_hal_is_busy(const device *) { return now_us < busy_until_us; }
int spi_write_dt(const spi_dt_spec *, const spi_buf_set *set)
{
	CHECK(set->count == 1 && *static_cast<uint8_t *>(set->buffers[0].buf) == SX126X_CMD_GET_STATUS);
	CHECK(++edges <= 4);   // stops a recovery that calls itself
	if (wakes_on_edge) busy_until_us = now_us;
	return spi_error;
}
template<typename Condition, typename Delay>
bool wait_for(Condition condition, uint64_t timeout_us, Delay delay)
{
	for (uint64_t start = now_us; !condition(); delay())
		if (now_us - start >= timeout_us) return false;
	return true;
}
#define WAIT_FOR(condition, timeout_us, delay) \
	wait_for([&] { return condition; }, timeout_us, [&] { delay; })
#define LOG_WRN(...) ((void)0)
#define LOG_ERR(...) ((void)0)
#include "ztc_sx_hal.inc"
#undef WAIT_FOR
#undef LOG_WRN
#undef LOG_ERR

const sx126x_hal_config config{};
const device dev{&config};

void chip(uint64_t busy_us, bool wakes = false, int error = 0)
{
	now_us = 0;
	busy_until_us = busy_us;
	wakes_on_edge = wakes;
	edges = 0;
	spi_error = error;
}
} // namespace

TEST(sx_busy_stuck, "ZTC-SXHAL-001", "BUSY stuck high ends in a timeout after one wake edge") {
	chip(UINT64_MAX);
	CHECK(sx126x_hal_wait_busy(&dev, 1000) == -ETIMEDOUT);
	CHECK(edges == 1 && now_us < 2100000);

	chip(UINT64_MAX);
	CHECK(sx126x_hal_wakeup(&dev) == -ETIMEDOUT);
	CHECK(edges == 2 && now_us < 2100000);
}

TEST(sx_busy_recovers, "ZTC-SXHAL-002", "BUSY that falls in time or with the wake edge is no error") {
	chip(600);
	CHECK(sx126x_hal_wait_busy(&dev, 1000) == 0 && edges == 0);
	chip(5000);
	CHECK(sx126x_hal_wait_busy(&dev, 1000) == 0 && edges == 0);
	chip(UINT64_MAX, true);
	CHECK(sx126x_hal_wait_busy(&dev, 1000) == 0 && edges == 1);
	chip(UINT64_MAX, true);
	CHECK(sx126x_hal_wakeup(&dev) == 0 && edges == 1 && now_us < 1000);
	chip(0, false, -EIO);
	CHECK(sx126x_hal_wakeup(&dev) == -EIO);
}
