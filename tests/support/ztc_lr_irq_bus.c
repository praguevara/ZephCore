/* Compile the driver IRQ path with an event between status and acknowledgement. */
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#define CONFIG_ZEPHTACORE_MESHTASTIC 1
#define LOG_ERR(...) ((void)0)
typedef int lr11xx_status_t;
typedef uint32_t lr11xx_system_irq_mask_t;
enum lora_radio_op { LORA_RADIO_OP_TX = 3, LORA_RADIO_OP_RX = 5, LORA_RADIO_OP_RX_DUTY_CYCLE = 6 };
enum { LR11XX_STATUS_OK, LR11XX_SYSTEM_STANDBY_CFG_XOSC,
	LR11XX_SYSTEM_IRQ_PREAMBLE_DETECTED = 16, LR11XX_SYSTEM_IRQ_SYNC_WORD_HEADER_VALID = 32,
	LR11XX_SYSTEM_IRQ_HEADER_ERROR = 64, LR11XX_SYSTEM_IRQ_CMD_ERROR = 1 << 22,
	LR11XX_SYSTEM_IRQ_ERROR = 1 << 23 };
struct masks { unsigned irq_terminal, irq_header_valid; };
struct bus { unsigned busy_timeouts, flags, late, acquisitions, fail, calls, stuck; };
struct lr11xx_data {
	struct bus hal_ctx;
	struct { enum lora_radio_op op; struct { unsigned rx_us, sleep_us; } duty_cycle; } common;
	struct { unsigned duty_us; } dual;
	struct { struct masks *ops; bool rx_packet_active; } zc;
	unsigned last_irq_raw, dio1_stuck_count;
	bool acquired, in_standby;
};
struct device { struct lr11xx_data *data; };
static int lr11xx_system_get_irq_status(struct bus *bus, unsigned *raw)
{
	if (++bus->calls == bus->fail) {
		bus->busy_timeouts += bus->stuck;
		return 1;
	}
	*raw = bus->flags;
	bus->flags |= bus->late;
	bus->late = 0;
	return 0;
}
static int lr11xx_system_clear_irq_status(struct bus *bus, unsigned mask)
{
	if (++bus->calls == bus->fail) return 1;
	bus->flags &= ~mask;
	if (!(mask & LR11XX_SYSTEM_IRQ_CMD_ERROR)) bus->flags |= LR11XX_SYSTEM_IRQ_CMD_ERROR;
	return 0;
}
#define lr11xx_system_set_standby(bus, mode) (++(bus)->calls == (bus)->fail)
static int lr11xx_radio_set_rx_with_timeout_in_rtc_step(struct bus *bus, unsigned steps)
{
	if (++bus->calls == bus->fail || steps != 3089) return 1;
	bus->acquisitions++;
	return 0;
}
static unsigned recovered;
#define lr11xx_recover(dev) ((void)(dev), recovered++)
#define ztc_lr_irq(...) 0
#define atomic_set(...) ((void)0)
#define lora_radio_zc_irq_note(...) ((void)0)
#include "ztc_lr_irq.inc"

int ztc_lr_inject(unsigned late, unsigned *out)
{
	struct masks masks = {0x4c8, 32};
	struct lr11xx_data data = {.common = {6, {45502, 3235}}, .dual = {35000}, .zc = {&masks, false}};
	const struct device dev = {&data};
	data.in_standby = true;
	data.hal_ctx.flags = 16;
	if (lr11xx_irq_get(&dev, out) || data.hal_ctx.acquisitions) return -4;
	data.in_standby = false;
	data.hal_ctx.flags = 16;
	if (lr11xx_irq_get(&dev, out)) return -1;
	data.hal_ctx.flags = 16;
	data.hal_ctx.late = late;
	if (lr11xx_irq_get(&dev, out)) return -2;
	out[1] = data.hal_ctx.flags;
	if (lr11xx_irq_get(&dev, out + 2)) return -3;
	out[3] = data.hal_ctx.flags;
	out[4] = data.hal_ctx.acquisitions;
	return 0;
}

/* out: whether the event was reported, chip resets, acquisitions, IRQ bits still pending */
int ztc_lr_irq_failure(int op, bool standby, unsigned fault, bool busy, unsigned *out)
{
	struct masks masks = {0x4c8, 32};
	struct lr11xx_data data = {.common = {op, {45502, 3235}}, .dual = {35000}, .zc = {&masks, false}};
	const struct device dev = {&data};
	unsigned irq = 16;

	data.in_standby = standby;
	data.hal_ctx.flags = irq;
	data.hal_ctx.fail = fault;
	data.hal_ctx.stuck = busy;
	recovered = 0;
	int rc = lr11xx_irq_get(&dev, &irq);

	out[0] = irq;
	out[1] = recovered;
	out[2] = data.hal_ctx.acquisitions + data.acquired;
	out[3] = data.hal_ctx.flags;
	return rc;
}
