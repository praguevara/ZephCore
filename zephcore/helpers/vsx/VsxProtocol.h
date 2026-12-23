/* SPDX-License-Identifier: MIT */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Wire format and ABI 1.7-1.9 structs matching MeshBench's VirtualSX1262Engine.cs and VirtualSX1262Lib.cs.
namespace ztc::vsx {

constexpr uint8_t KIND_FRAME = 0x01;
constexpr uint8_t KIND_TICK = 0x02;
constexpr uint8_t KIND_ACK = 0x03;
constexpr uint8_t KIND_TX_DONE = 0x04;
constexpr uint8_t KIND_CHANNEL_BUSY = 0x08;
constexpr uint8_t KIND_RADIO_STATS = 0x09;
constexpr uint8_t KIND_SIGNAL = 0x0C;

constexpr uint8_t CAP_SIGNAL = 0x10;
constexpr int ABI_MAJOR = 1;
constexpr int ABI_MIN_MINOR = 3;
constexpr int ABI_IRQ_SUPPRESSED = 4;
constexpr int ABI_MAX_MINOR = 9;

constexpr size_t HEADER_SIZE = 3;
constexpr size_t STATS_SIZE = 57;
constexpr size_t STATS_LEGACY_SIZE = 43;
constexpr size_t MAX_FRAME_PAYLOAD = 512;

struct State {
	uint32_t freq_hz;
	uint32_t bandwidth_hz;
	uint16_t preamble_syms;
	uint16_t irq_mask;
	uint16_t irq_flags;
	uint8_t spreading_factor;
	uint8_t coding_rate;
	uint8_t mode;
	int8_t tx_power_dbm;
	uint8_t rx_gain_reg;
	uint8_t fem_at_tx;
	uint16_t dio1_mask;
	// ABI 1.4
	uint8_t cad_symbol_num;
	uint8_t cad_det_peak;
	uint8_t cad_det_min;
	uint8_t cad_exit_mode;
	// ABI 1.5
	uint16_t sync_word;
	uint8_t low_data_rate_optimize;
	// ABI 1.6
	uint8_t packet_type;
	uint8_t fallback_mode;
	uint8_t regulator_mode;
	uint8_t dio2_as_rf_switch;
	uint8_t dio3_as_tcxo;
	uint8_t pa_duty_cycle;
	uint8_t pa_hp_max;
	uint8_t pa_device_sel;
	uint8_t symb_num_timeout;
	uint8_t stop_timer_on_preamble;
	uint8_t tx_continuous_wave;
	uint8_t tx_infinite_preamble;
	uint8_t header_implicit;
	uint8_t crc_on;
	uint8_t invert_iq;
	uint32_t rx_duty_rx_period;
	uint32_t rx_duty_sleep_period;
};

struct Counters {
	uint32_t irq_reads;
	uint32_t busy_reads;
	uint32_t busy_ms;
	uint32_t spurious_raises;
	uint32_t preamble_raises;
	uint32_t frames_dropped;
	// ABI 1.4
	uint32_t irq_suppressed;
	uint32_t cad_runs;
	uint32_t cad_detections;
	// ABI 1.5
	uint32_t sync_mismatches;
	uint32_t params_rejected;
	// ABI 1.6
	uint16_t stat_rx_packets;
	uint16_t stat_crc_errors;
	uint16_t stat_header_errors;
};

static_assert(sizeof(State) == 52, "vsx_state layout mismatch against ABI 1.7-1.9");
static_assert(sizeof(Counters) == 52, "vsx_counters layout mismatch against ABI 1.7-1.9");

inline void putBe16(uint8_t* out, uint16_t v)
{
	out[0] = static_cast<uint8_t>(v >> 8);
	out[1] = static_cast<uint8_t>(v);
}

inline void putBe32(uint8_t* out, uint32_t v)
{
	out[0] = static_cast<uint8_t>(v >> 24);
	out[1] = static_cast<uint8_t>(v >> 16);
	out[2] = static_cast<uint8_t>(v >> 8);
	out[3] = static_cast<uint8_t>(v);
}

inline uint16_t getBe16(const uint8_t* in)
{
	return static_cast<uint16_t>((static_cast<uint16_t>(in[0]) << 8) | in[1]);
}

inline uint32_t getBe32(const uint8_t* in)
{
	return (static_cast<uint32_t>(in[0]) << 24) |
	       (static_cast<uint32_t>(in[1]) << 16) |
	       (static_cast<uint32_t>(in[2]) << 8) |
	       static_cast<uint32_t>(in[3]);
}

inline bool abiSupported(int major, int minor)
{
	return major == ABI_MAJOR && minor >= ABI_MIN_MINOR && minor <= ABI_MAX_MINOR;
}

inline size_t encodeMessage(uint8_t* out, size_t cap, uint8_t kind, const uint8_t* payload, uint16_t length)
{
	if (!out || cap < HEADER_SIZE + length || (length > 0 && !payload)) return 0;
	out[0] = kind;
	putBe16(out + 1, length);
	if (length > 0) memcpy(out + HEADER_SIZE, payload, length);
	return HEADER_SIZE + length;
}

inline bool decodeHeader(const uint8_t* in, size_t len, uint8_t& kind, uint16_t& payload_len)
{
	if (!in || len < HEADER_SIZE) return false;
	kind = in[0];
	payload_len = getBe16(in + 1);
	return true;
}

inline bool decodeSignal(const uint8_t* payload, size_t len, float& rssi_dbm, float& snr_db)
{
	if (!payload || len < 4) return false;
	const int16_t rssi_q = static_cast<int16_t>(getBe16(payload));
	const int16_t snr_q = static_cast<int16_t>(getBe16(payload + 2));
	rssi_dbm = rssi_q / 4.0f;
	snr_db = snr_q / 4.0f;
	return true;
}

inline bool decodeTick(const uint8_t* payload, size_t len, uint32_t& to_ms)
{
	if (!payload || len != 4) return false;
	to_ms = getBe32(payload);
	return true;
}

inline size_t encodeAck(uint8_t* out, size_t cap, uint32_t to_ms)
{
	uint8_t body[4];
	putBe32(body, to_ms);
	return encodeMessage(out, cap, KIND_ACK, body, sizeof(body));
}

inline size_t encodeStatsPayload(uint8_t* out, size_t cap, int abi_minor, const State& state,
				 const Counters& counters, bool fem_level, uint32_t cpu_ms,
				 uint32_t sim_ms, bool lockstep)
{
	const bool modern = abi_minor >= ABI_IRQ_SUPPRESSED;
	const size_t needed = modern ? STATS_SIZE : STATS_LEGACY_SIZE;
	if (!out || cap < needed) return 0;
	putBe32(out + 0, counters.irq_reads);
	putBe32(out + 4, counters.busy_reads);
	putBe32(out + 8, counters.busy_ms);
	putBe32(out + 12, counters.spurious_raises);
	out[16] = state.rx_gain_reg;
	out[17] = static_cast<uint8_t>(state.tx_power_dbm);
	out[18] = fem_level ? 1 : 0;
	out[19] = state.mode;
	out[20] = state.spreading_factor;
	out[21] = state.coding_rate;
	putBe32(out + 22, state.freq_hz);
	putBe32(out + 26, state.bandwidth_hz);
	putBe16(out + 30, state.preamble_syms);
	putBe16(out + 32, state.irq_mask);
	putBe16(out + 34, state.irq_flags);
	out[36] = state.fem_at_tx;
	putBe16(out + 37, state.dio1_mask);
	putBe32(out + 39, 0); // uart baud: 0 on virtual/non-UART bridge
	if (modern) {
		putBe32(out + 43, counters.irq_suppressed);
		out[47] = CAP_SIGNAL;
		putBe32(out + 48, cpu_ms);
		putBe32(out + 52, sim_ms);
		out[56] = lockstep ? 1 : 0;
	}
	return needed;
}

} // namespace ztc::vsx
