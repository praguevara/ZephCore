/*
 * SPDX-License-Identifier: MIT
 * LR20xx family (LR2021) for LoRaRadio.
 */

#include "LoRaRadioOps.h"
#include <stdio.h>

extern "C" {
#include <zephyr/drivers/lora/lr20xx_lora.h>
}

namespace mesh {

/* Carrier frequency error over received packets. Spread and count matter as
 * much as the mean: only a mean over many different peers approximates this
 * node's own reference error. */
static int lr2021_format_freq_error(const struct device *dev, char *buf, int cap)
{
	struct lr20xx_freq_offset_stats st;

	if (lr20xx_get_freq_offset(dev, &st) == 0) {
		return snprintf(buf, cap, "no packets measured yet");
	}
	return snprintf(buf, cap, "mean %d Hz, min %d, max %d, %u pkts",
			st.mean_hz, st.min_hz, st.max_hz, (unsigned)st.count);
}

/* ZTC: 8-bit words: MeshCore 0x12, Meshtastic 0x2B, HybridRx 0x22. */
static uint8_t lr20xx_sync_word(SyncKind kind)
{
	return kind == SyncKind::Meshtastic ? 0x2B : kind == SyncKind::HybridRx ? 0x22 : 0x12;
}

static void lr20xx_set_sync_word_kinds(const struct device *dev, SyncKind rx, SyncKind tx)
{
	lr20xx_set_sync_words(dev, lr20xx_sync_word(rx), lr20xx_sync_word(tx));
}

/* No AGC reset (no such fault on this part). Drift recalibration is specified.
 * Adaptive CAD probing runs CAD_ONLY plus an explicit SetRx in the driver,
 * so the 524 ms cad_timeout never bounds it; not yet hardware-verified on an
 * LR2021 (LLD 05). */
const LoRaRadioOps kLoRaRadioOps = {
	.sx127x = false,
	.rssi_inst = lr20xx_get_rssi_inst,
	.rssi_burst = lr20xx_get_rssi_burst,
	.is_receiving = lr20xx_is_receiving,
	.set_rx_boost = lr20xx_set_rx_boost,
	.set_fem_rx = nullptr,
	.is_chip_busy = nullptr,
	.wakeup_time_us = lr20xx_get_wakeup_time_us,
	.dc_restarts = lr20xx_get_dc_timeout_restarts,
	.reset_dc_restarts = lr20xx_reset_dc_timeout_restarts,
	.reset_agc = nullptr,
	.recalibrate = lr20xx_recalibrate,
	.cad_probe = lr20xx_cad_probe,
	.cad_rx_outcome = lr20xx_cad_rx_outcome,
	.cad_rx_timeout_ms = lr20xx_cad_rx_timeout_ms,
	.cad_set_peak_offset = lr20xx_cad_set_peak_offset,
	.cad_base_peak = lr20xx_cad_base_peak,
	.cad_peak_min = lr20xx_cad_peak_min,
	.cad_peak_max = lr20xx_cad_peak_max,
	.side_detectors = lr20xx_configure_side_detectors,
	.reset_stats = lr20xx_reset_freq_offset,
	.format_freq_error = lr2021_format_freq_error,
	.lbt_rx_evidence = nullptr,
	.last_snr_x4 = lr20xx_get_last_snr_x4,
	/* ZTC: RADIO-1 & dual-protocol sync words / TX preamble */
	.abort_tx = lr20xx_abort_tx,
	.set_sync_words = lr20xx_set_sync_word_kinds,
	.set_tx_preamble_len = lr20xx_set_tx_preamble_len,
};

} /* namespace mesh */
