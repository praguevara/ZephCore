#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <zephyr/drivers/lora/ztc_lr_duty.h>

#define CONFIG_ZEPHTACORE_MESHTASTIC 1
typedef int lr11xx_status_t;
typedef int lr11xx_radio_lora_sf_t;
enum { LR11XX_STATUS_OK, LR11XX_RADIO_LORA_PKT_EXPLICIT, LR11XX_RADIO_LORA_CRC_OFF,
	LR11XX_RADIO_LORA_CRC_ON, LR11XX_RADIO_LORA_IQ_INVERTED, LR11XX_RADIO_LORA_IQ_STANDARD,
	LR11XX_RADIO_PA_SEL_HP, LR11XX_RADIO_PA_REG_SUPPLY_VBAT };
struct lora_modem_config {
	int frequency, datarate, bandwidth, coding_rate, preamble_len, packet_crc_disable;
	int iq_inverted, public_network, tx_power;
};
struct lr11xx_config { int pa_duty_cycle, pa_hp_sel; };
struct lr11xx_data {
	int hal_ctx;
	struct lora_modem_config modem_cfg;
	uint8_t tx_sync_word, rx_sync_word;
	bool in_standby;
	struct { int switch_us, duty_us; } dual;
};
struct device { struct lr11xx_data *data; const struct lr11xx_config *config; };
typedef struct { int sf, bw, cr, ldro; } lr11xx_radio_mod_params_lora_t;
typedef struct { int preamble_len_in_symb, header_type, pld_len_in_bytes, crc, iq; } lr11xx_radio_pkt_params_lora_t;
typedef struct { int pa_sel, pa_reg_supply, pa_duty_cycle, pa_hp_sel; } lr11xx_radio_pa_cfg_t;

static int fail_at, calls, word, payload, launches;
static bool dio;
static int command(void) { return ++calls == fail_at; }
#define lr11xx_hal_disable_dio1_irq(ctx) (dio = false)
#define lr11xx_hal_enable_dio1_irq(ctx) (dio = true)
#define ztc_lr_config(...) ((void)0)
#define bw_enum_to_lr11xx(x) (x)
#define cr_enum_to_lr11xx(x) (x)
#define lr11xx_ldro(mc) 0
#define lr11xx_tx_preamble(data) 32
#define lr11xx_radio_set_rf_freq(ctx, freq) ((void)(ctx), command())
#define lr11xx_radio_set_lora_mod_params(ctx, mod) ((void)(mod), command())
#define lr11xx_radio_set_lora_pkt_params(ctx, pkt) ((void)(pkt), command())
#define lr11xx_radio_set_lora_sync_word(ctx, value) (command() ? 1 : (word = (value), 0))
#define lr11xx_radio_set_pa_cfg(ctx, pa) ((void)(pa), command())
#define lr11xx_radio_set_tx_params(...) command()
#define lr11xx_system_set_dio_irq_params(...) command()
#define lr11xx_regmem_write_buffer8(ctx, data, len) (command() ? 1 : (payload = *(data), 0))
#define lr11xx_system_clear_irq_status(...) command()
#define lr11xx_radio_set_tx_with_timeout_in_rtc_step(ctx, steps) (launches++, command())

#include "ztc_lr_tx.inc"

int ztc_lr_attempt(int fault, int *observed)
{
	struct lr11xx_data data = {.tx_sync_word = 0x12, .rx_sync_word = 0x22, .dual = {35000, 0}};
	const struct lr11xx_config cfg = {0};
	const struct device dev = {&data, &cfg};
	const uint8_t frame[] = {0xaa};
	fail_at = fault;
	calls = launches = 0;
	word = 0x2b;
	payload = 0x55;
	dio = true;
	int rc = lr11xx_tx_start(&dev, frame, sizeof(frame), 100);
	observed[0] = calls;
	observed[1] = launches;
	observed[2] = dio;
	observed[3] = word;
	observed[4] = payload;
	return rc;
}
