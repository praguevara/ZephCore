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

namespace dio1 {
// A chip whose DIO1 follows its pending interrupts, and the pass that reads
// and clears them, ending in the driver's sx126x_hal_dio1_irq_enable().
struct gpio_dt_spec {};
struct sx126x_hal_config { gpio_dt_spec dio1; };
struct sx126x_hal_data { uint8_t dio1_high_passes; };
struct device { const sx126x_hal_config *config; sx126x_hal_data *data; };
constexpr uint8_t SX126X_DIO1_HIGH_PASSES_MAX = 5;

unsigned pending, late;   // raised now, and between the read and the clear
int pin_error, queued, errors;
bool stuck;

sx126x_hal_data *get_hal_data(const device *dev) { return dev->data; }
int gpio_pin_get_dt(const gpio_dt_spec *) { return pin_error ? pin_error : (stuck || pending != 0); }
void lora_radio_irq(const device *) { queued++; }
#define LOG_ERR(...) (++errors)
#include "ztc_sx_dio1.inc"
#undef LOG_ERR

unsigned run(const device *dev, int *passes)
{
	unsigned handled = 0;

	for (*passes = 0, queued = 1; queued > 0; ++*passes) {
		CHECK(*passes < 20);
		queued = 0;
		unsigned read = pending;
		pending |= late;
		late = 0;
		pending &= ~read;
		handled |= read;
		sx126x_hal_dio1_irq_enable(dev);
	}
	return handled;
}
} // namespace dio1

TEST(sx_dio1_late_event, "ZTC-SXHAL-003", "An event raised during a pass is handled without a new edge") {
	dio1::sx126x_hal_config config{};
	dio1::sx126x_hal_data data{};
	const dio1::device dev{&config, &data};
	int passes;

	dio1::pending = 0x10;
	CHECK(dio1::run(&dev, &passes) == 0x10 && passes == 1);
	dio1::pending = 0x10;
	dio1::late = 0x02;
	CHECK(dio1::run(&dev, &passes) == 0x12 && passes == 2);
	CHECK(dio1::pending == 0 && data.dio1_high_passes == 0 && dio1::errors == 0);
}

TEST(sx_dio1_stuck, "ZTC-SXHAL-004", "A DIO1 that never falls or cannot be read does not spin") {
	dio1::sx126x_hal_config config{};
	dio1::sx126x_hal_data data{};
	const dio1::device dev{&config, &data};
	int passes;

	dio1::stuck = true;
	dio1::run(&dev, &passes);
	CHECK(passes == 6 && dio1::errors == 1);

	// Once it falls the next late event is served again
	dio1::stuck = false;
	dio1::run(&dev, &passes);
	dio1::pending = 0x10;
	dio1::late = 0x02;
	CHECK(dio1::run(&dev, &passes) == 0x12 && passes == 2);

	dio1::pin_error = -EIO;
	dio1::run(&dev, &passes);
	CHECK(passes == 1);
}

namespace rx_error {
enum lora_radio_op {
	LORA_RADIO_OP_NONE, LORA_RADIO_OP_TX, LORA_RADIO_OP_CAD, LORA_RADIO_OP_CW,
	LORA_RADIO_OP_RX, LORA_RADIO_OP_RX_DUTY_CYCLE,
};
struct device;
struct lora_radio_ops { int (*stop)(const device *dev, lora_radio_op op); };
struct lora_radio_config { const lora_radio_ops *ops; };
struct lora_radio_data { lora_radio_op op; void (*rx_cb)(); };
struct device { const lora_radio_config *config; lora_radio_data *data; };

std::vector<int> calls;   // the operation stopped, then -1 for the restart
int stop(const device *, lora_radio_op op) { calls.push_back(op); return 0; }
void lora_radio_rx_restart(const device *) { calls.push_back(-1); }
#include "ztc_lora_rx_survives.inc"
} // namespace rx_error

TEST(lora_rx_survives_bus_error, "ZTC-SXHAL-005", "A failed interrupt read restarts an async reception and nothing else") {
	using namespace rx_error;
	const lora_radio_ops ops{rx_error::stop};
	const lora_radio_config config{&ops};
	lora_radio_data data{};
	const rx_error::device dev{&config, &data};

	for (lora_radio_op op : {LORA_RADIO_OP_RX, LORA_RADIO_OP_RX_DUTY_CYCLE}) {
		calls.clear();
		data = {op, [] {}};
		CHECK(lora_radio_rx_survives(&dev) && calls == std::vector<int>({op, -1}));
		CHECK(data.op == op && data.rx_cb != nullptr);
		// A blocked caller is told of the error instead
		data.rx_cb = nullptr;
		CHECK(!lora_radio_rx_survives(&dev) && calls.size() == 2);
	}
	calls.clear();
	for (lora_radio_op op : {LORA_RADIO_OP_NONE, LORA_RADIO_OP_TX, LORA_RADIO_OP_CAD, LORA_RADIO_OP_CW}) {
		data = {op, [] {}};
		CHECK(!lora_radio_rx_survives(&dev) && calls.empty());
	}
}
