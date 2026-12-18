/*
 * SPDX-License-Identifier: MIT
 * SX126x family (SX1261/2/8, LLCC68, STM32WL) for LoRaRadio.
 */

#include "LoRaRadioOps.h"

extern "C" {
#include <zephyr/drivers/lora/sx126x_ext.h>
}

namespace mesh {

/* ZTC: sync byte 0xXY is 0xX4Y4; hybrid takes MeshCore's 1st nibble + MT's 2nd. */
static uint16_t sx126x_sync_reg(SyncKind kind)
{
	switch (kind) {
	case SyncKind::Meshtastic:
		return 0x24B4;
	case SyncKind::HybridRx:
		return 0x14B4;
	default:
		return 0x1424;
	}
}

static void sx126x_set_sync_word_kinds(const struct device *dev, SyncKind rx, SyncKind tx)
{
	sx126x_set_sync_words(dev, sx126x_sync_reg(rx), sx126x_sync_reg(tx));
}

/* The one family with the jammed-AGC fault, so reset_agc is set (the remedy
 * re-issues CalibrateImage itself); drift recalibration is not specified by
 * the datasheet, so recalibrate stays NULL. */
const LoRaRadioOps kLoRaRadioOps = {
	.sx127x = false,
	.rssi_inst = sx126x_get_rssi_inst,
	.rssi_burst = nullptr,
	.is_receiving = sx126x_is_receiving,
	.set_rx_boost = sx126x_set_rx_boost,
	.set_fem_rx = sx126x_set_fem_rx_enable,
	.is_chip_busy = sx126x_is_chip_busy,
	.wakeup_time_us = sx126x_get_wakeup_time_us,
	.dc_restarts = sx126x_get_dc_timeout_restarts,
	.reset_dc_restarts = sx126x_reset_dc_timeout_restarts,
	.reset_agc = sx126x_reset_agc,
	.recalibrate = nullptr,
	.cad_probe = sx126x_cad_probe,
	.cad_rx_outcome = sx126x_cad_rx_outcome,
	.cad_rx_timeout_ms = sx126x_cad_rx_timeout_ms,
	.cad_set_peak_offset = sx126x_cad_set_peak_offset,
	.cad_base_peak = sx126x_cad_base_peak,
	.cad_peak_min = sx126x_cad_peak_min,
	.cad_peak_max = sx126x_cad_peak_max,
	.side_detectors = nullptr,
	.reset_stats = nullptr,
	.format_freq_error = nullptr,
	.lbt_rx_evidence = sx126x_lbt_rx_evidence,
	.last_snr_x4 = sx126x_get_last_snr_x4,
	/* ZTC: RADIO-1 & dual-protocol sync words / TX preamble */
	.abort_tx = sx126x_abort_tx,
	.set_sync_words = sx126x_set_sync_word_kinds,
	.set_tx_preamble_len = sx126x_set_tx_preamble_len,
};

} /* namespace mesh */
