/* SPDX-License-Identifier: Apache-2.0 */
/* ZTC: dual RX on the main LR LoRa detector. Caller holds common.lock. */
#pragma once

#ifdef CONFIG_ZEPHTACORE_MESHTASTIC
enum ztc_lr_phase { ZTC_IDLE, ZTC_WAIT, ZTC_HOLD };

struct ztc_lr_sync {
	struct k_work_delayable work;
	const struct device *dev;
	int (*write)(const struct device *, uint8_t);
	void (*recover)(const struct device *); /* reset the chip, back into RX */
	uint32_t switch_us;
	uint32_t hold_us;
	uint32_t duty_us;
	enum ztc_lr_phase phase;
};

static void ztc_lr_cancel(struct ztc_lr_sync *s)
{
	if (s->phase != ZTC_IDLE) {
		s->phase = ZTC_IDLE;
		k_work_cancel_delayable(&s->work);
	}
}

static void ztc_lr_config(struct ztc_lr_sync *s, uint8_t rx, const struct lora_modem_config *mc)
{
	uint32_t hz = zc_lora_bw_hz((uint16_t)mc->bandwidth);

	ztc_lr_cancel(s);
	s->switch_us = 0;
	s->duty_us = 0;
	if (rx == 0x22 && mc->preamble_len == 32 && hz) {
		/* Scale the measured SF7/BW62.5 interval by Tsym / 2048 us. */
		uint64_t scale = 1000000ULL << mc->datarate;
		uint64_t divisor = 2048ULL * hz;

		s->switch_us = (40000 * scale + divisor / 2) / divisor;
		s->hold_us = (62000 * scale + divisor / 2) / divisor;
	}
}

static int ztc_lr_schedule(struct ztc_lr_sync *s, uint32_t us)
{
	struct lora_radio_data *radio = (struct lora_radio_data *)s->dev->data;
	int rc = k_work_reschedule_for_queue(radio->irq_workq, &s->work, K_USEC(us));

	if (rc < 0) {
		s->phase = ZTC_IDLE;
		return rc;
	}
	return 0;
}

static void ztc_lr_work(struct k_work *work)
{
	struct ztc_lr_sync *s = CONTAINER_OF(k_work_delayable_from_work(work),
					     struct ztc_lr_sync, work);
	struct lora_radio_data *radio = (struct lora_radio_data *)s->dev->data;

	k_mutex_lock(&radio->lock, K_FOREVER);
	/* A cancelled invocation may have waited on the lock across a rearm. */
	bool duty = radio->op == LORA_RADIO_OP_RX_DUTY_CYCLE && s->duty_us;

	if ((radio->op == LORA_RADIO_OP_RX || duty) && s->phase != ZTC_IDLE &&
	    !k_work_delayable_remaining_get(&s->work)) {
		bool restore = s->phase == ZTC_HOLD;
		int rc = s->write(s->dev, restore ? 0x2b : 0x12);

		s->phase = ZTC_IDLE;
		if (!rc && !restore && !duty) {
			s->phase = ZTC_HOLD;
			rc = ztc_lr_schedule(s, s->hold_us);
		}
		/* Not an abort: that ends the reception and nobody re-enters it. */
		if (rc < 0 && radio->op != LORA_RADIO_OP_NONE) {
			s->recover(s->dev);
		}
	}
	k_mutex_unlock(&radio->lock);
}

/* A CAD probe that stays in RX enters it without rx_start(): drop the switch, or
 * the duty-cycle acquisition, the CAD cut short and listen on the short-preamble
 * word again, so the next preamble starts afresh. */
static int ztc_lr_cad_rx(struct ztc_lr_sync *s, bool *acquired)
{
	/* switch_us 0: one word for all. acquired may be left over from dual RX. */
	if (!s->switch_us || (s->phase == ZTC_IDLE && !(acquired && *acquired))) {
		return 0;
	}
	if (acquired) {
		*acquired = false;
	}
	ztc_lr_cancel(s);
	return s->write(s->dev, 0x2b);
}

static int ztc_lr_irq(struct ztc_lr_sync *s, struct lora_radio_zc *zc, uint32_t irq)
{
	struct lora_radio_data *radio = (struct lora_radio_data *)s->dev->data;

	uint32_t delay = radio->op == LORA_RADIO_OP_RX ? s->switch_us :
			 radio->op == LORA_RADIO_OP_RX_DUTY_CYCLE ? s->duty_us : 0;

	if (!delay || zc->rx_packet_active || !(irq & zc->ops->irq_preamble) ||
	    (irq & (zc->ops->irq_terminal | zc->ops->irq_header_valid))) {
		return 0;
	}
	/* Repeated detections do not extend a grace that is running. */
	uint32_t now = k_uptime_get_32();
	uint32_t taken = (uint32_t)atomic_get(&zc->preamble_taken_at_ms);

	if (taken == 0 || (now - taken) >= zc->ops->preamble_grace_ms(s->dev)) {
		atomic_set(&zc->preamble_taken_at_ms, (atomic_val_t)(now == 0 ? 1U : now));
	}
	if (s->phase == ZTC_IDLE) {
		s->phase = ZTC_WAIT;
		return ztc_lr_schedule(s, delay);
	}
	return 0;
}
#endif
