/* SPDX-License-Identifier: MIT */
#include "test.h"
#include "vsx/VsxBusBridge.h"
#include "vsx/VsxTcpClient.h"
#include <stdlib.h>

TEST(vsx_abi_and_framing, "ZTC-VSX-001", "ABI bounds and frame header encode/decode match VirtualSX1262Engine.cs")
{
	using namespace ztc::vsx;
	CHECK(!abiSupported(0, 9));
	CHECK(!abiSupported(1, 2));
	CHECK(abiSupported(1, 3));
	CHECK(abiSupported(1, 9));
	CHECK(!abiSupported(1, 10));

	uint8_t buf[16]{};
	const uint8_t payload[3] = {0xAA, 0xBB, 0xCC};
	CHECK(encodeMessage(buf, 5, KIND_FRAME, payload, 3) == 0);
	CHECK(encodeMessage(buf, sizeof(buf), KIND_FRAME, nullptr, 3) == 0);
	const size_t n = encodeMessage(buf, sizeof(buf), KIND_FRAME, payload, 3);
	CHECK(n == 6);
	CHECK(buf[0] == 0x01 && buf[1] == 0x00 && buf[2] == 0x03);
	CHECK(buf[3] == 0xAA && buf[4] == 0xBB && buf[5] == 0xCC);

	uint8_t kind = 0;
	uint16_t len = 0;
	CHECK(!decodeHeader(buf, 2, kind, len));
	CHECK(decodeHeader(buf, n, kind, len));
	CHECK(kind == KIND_FRAME && len == 3);
}

TEST(vsx_tick_ack_signal, "ZTC-VSX-002", "Tick, Ack and quarter-dB Signal decode big-endian signed values")
{
	using namespace ztc::vsx;
	uint8_t ack[16]{};
	CHECK(encodeAck(ack, sizeof(ack), 0x01020304U) == 7);
	CHECK(ack[0] == KIND_ACK && ack[1] == 0 && ack[2] == 4);
	uint32_t to_ms = 0;
	CHECK(!decodeTick(ack + 3, 3, to_ms));
	CHECK(decodeTick(ack + 3, 4, to_ms));
	CHECK(to_ms == 0x01020304U);

	// -95.25 dBm = -381 quarter-dB (0xFE83), +7.50 dB = +30 quarter-dB (0x001E).
	const uint8_t sig[4] = {0xFE, 0x83, 0x00, 0x1E};
	float rssi = 0, snr = 0;
	CHECK(!decodeSignal(sig, 3, rssi, snr));
	CHECK(decodeSignal(sig, 4, rssi, snr));
	CHECK(rssi == -95.25f && snr == 7.5f);
}

TEST(vsx_stats_layout, "ZTC-VSX-003", "RadioStats payload matches VirtualSX1262Engine.cs offsets for ABI 1.3 and 1.7")
{
	using namespace ztc::vsx;
	State s{};
	s.freq_hz = 869618000U;
	s.bandwidth_hz = 62500U;
	s.preamble_syms = 16;
	s.irq_mask = 0x0203;
	s.irq_flags = 0x0002;
	s.spreading_factor = 7;
	s.coding_rate = 6;
	s.mode = 1;
	s.tx_power_dbm = -9;
	s.rx_gain_reg = 0x96;
	s.fem_at_tx = 2;
	s.dio1_mask = 0x0201;

	Counters c{};
	c.irq_reads = 11;
	c.busy_reads = 22;
	c.busy_ms = 33;
	c.spurious_raises = 44;
	c.irq_suppressed = 55;

	uint8_t out[STATS_SIZE]{};
	CHECK(encodeStatsPayload(out, STATS_LEGACY_SIZE - 1, 3, s, c, true, 1000, 2000, false) == 0);
	CHECK(encodeStatsPayload(out, sizeof(out), 3, s, c, true, 1000, 2000, false) == STATS_LEGACY_SIZE);
	CHECK(encodeStatsPayload(out, STATS_SIZE - 1, 7, s, c, true, 1000, 2000, true) == 0);
	CHECK(encodeStatsPayload(out, sizeof(out), 7, s, c, true, 1000, 2000, true) == STATS_SIZE);

	CHECK(getBe32(out + 0) == 11);
	CHECK(getBe32(out + 4) == 22);
	CHECK(getBe32(out + 8) == 33);
	CHECK(getBe32(out + 12) == 44);
	CHECK(out[16] == 0x96 && static_cast<int8_t>(out[17]) == -9 && out[18] == 1);
	CHECK(out[19] == 1 && out[20] == 7 && out[21] == 6);
	CHECK(getBe32(out + 22) == 869618000U && getBe32(out + 26) == 62500U);
	CHECK(getBe16(out + 30) == 16 && getBe16(out + 32) == 0x0203 && getBe16(out + 34) == 0x0002);
	CHECK(out[36] == 2 && getBe16(out + 37) == 0x0201 && getBe32(out + 39) == 0);
	CHECK(getBe32(out + 43) == 55 && out[47] == CAP_SIGNAL);
	CHECK(getBe32(out + 48) == 1000U && getBe32(out + 52) == 2000U && out[56] == 1);
}

TEST(vsx_loader_and_chip, "ZTC-VSX-004", "POSIX dlopen loader fails cleanly on missing path and drives libvirtualsx1262 when set")
{
	using namespace ztc::vsx;
	Library lib;
	CHECK(!lib.open(""));
	CHECK(lib.error()[0] != '\0');
	CHECK(!lib.open("/nonexistent/libvirtualsx1262.so"));
	CHECK(!lib.isOpen());
	CHECK(lib.error()[0] != '\0');

	const char* path = getenv("MESHBENCH_RADIO_LIB");
	if (!path || !path[0]) return;

	CHECK(lib.open(path));
	CHECK(lib.isOpen());
	CHECK(lib.abiMinor() >= ABI_MIN_MINOR && lib.abiMinor() <= ABI_MAX_MINOR);

	Chip chip;
	CHECK(chip.init(lib));
	chip.setNoiseSeed(42);
	chip.setFemEnabled(true);
	chip.setLastSignal(-95.0f, 7.5f);
	chip.setChannelBusy(false);

	// SetStandby(STDBY_RC=0x00), SetPacketType(LoRa=0x01), SetRfFrequency(869618000 Hz), then GetStatus(0xC0, 0x00).
	const uint8_t standby[2] = {0x80, 0x00};
	const uint8_t pkt_lora[2] = {0x8A, 0x01};
	// PLL step: freq_hz * 2^25 / 32e6 = 911860564 (0x3659E354).
	const uint8_t set_freq[5] = {0x86, 0x36, 0x59, 0xE3, 0x54};
	uint8_t rx[5]{};
	chip.spiTransceive(standby, rx, sizeof(standby));
	chip.spiTransceive(pkt_lora, rx, sizeof(pkt_lora));
	chip.spiTransceive(set_freq, rx, sizeof(set_freq));
	chip.tick(10);
	CHECK(!chip.busy());

	const uint8_t get_status[2] = {0xC0, 0x00};
	chip.spiTransceive(get_status, rx, sizeof(get_status));
	State st{};
	Counters cnt{};
	CHECK(chip.getState(st));
	CHECK(chip.getCounters(cnt));
	CHECK(st.mode == 0);
	CHECK(st.packet_type == 1);
	CHECK(st.freq_hz >= 869617990U && st.freq_hz <= 869618010U);
	CHECK(rx[1] != 0);
	CHECK(chip.takeTx(rx, sizeof(rx)) == 0);
}

TEST(vsx_tcp_engine_loopback, "ZTC-VSX-005", "TcpEngineClient handles ChannelBusy, Signal, unknown kinds, Tick->Ack and RadioStats")
{
#if defined(__unix__) || defined(__APPLE__)
	using namespace ztc::vsx;
	Library lib;
	Chip chip;
	int fds[2]{-1, -1};
	CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
	int settles = 0;
	TcpEngineClient::Hooks hooks{};
	hooks.user = &settles;
	hooks.settle = [](void* u) { ++(*static_cast<int*>(u)); };
	hooks.fem_level = [](void*) { return true; };
	TcpEngineClient client(lib, chip, hooks);
	CHECK(!client.connectTo("", 0));
	CHECK(client.attachFd(fds[0]));

	const char* path = getenv("MESHBENCH_RADIO_LIB");
	if (!path || !path[0]) {
		// Without libvirtualsx1262, verify unknown kinds are skipped cleanly and EOF ends the loop.
		const uint8_t unk[5] = {0x7F, 0x00, 0x02, 0x01, 0x02};
		CHECK(::send(fds[1], unk, sizeof(unk), 0) == static_cast<ssize_t>(sizeof(unk)));
		CHECK(client.stepOnce());
		CHECK(settles == 1);
		::close(fds[1]);
		CHECK(!client.stepOnce());
		return;
	}

	CHECK(lib.open(path));
	CHECK(chip.init(lib));

	// Send ChannelBusy(1), Signal(-92.0 dBm, +6.5 dB), unknown kind, and Tick(5 ms).
	const uint8_t busy_msg[4] = {KIND_CHANNEL_BUSY, 0x00, 0x01, 0x01};
	const uint8_t sig_body[4] = {0xFE, 0x90, 0x00, 0x1A};
	uint8_t sig_msg[16]{};
	const size_t sig_n = encodeMessage(sig_msg, sizeof(sig_msg), KIND_SIGNAL, sig_body, sizeof(sig_body));
	const uint8_t unk_msg[4] = {0x7F, 0x00, 0x01, 0xAA};
	uint8_t tick_body[4]{};
	putBe32(tick_body, 5U);
	uint8_t tick_msg[16]{};
	const size_t tick_n = encodeMessage(tick_msg, sizeof(tick_msg), KIND_TICK, tick_body, sizeof(tick_body));

	CHECK(::send(fds[1], busy_msg, sizeof(busy_msg), 0) == static_cast<ssize_t>(sizeof(busy_msg)));
	CHECK(client.stepOnce());
	CHECK(::send(fds[1], sig_msg, sig_n, 0) == static_cast<ssize_t>(sig_n));
	CHECK(client.stepOnce());
	CHECK(::send(fds[1], unk_msg, sizeof(unk_msg), 0) == static_cast<ssize_t>(sizeof(unk_msg)));
	CHECK(client.stepOnce());
	CHECK(::send(fds[1], tick_msg, tick_n, 0) == static_cast<ssize_t>(tick_n));
	CHECK(client.stepOnce());
	CHECK(client.simMs() == 5U);
	CHECK(settles == 4);

	// Expect RadioStats (57 B) followed by Ack (to_ms=5).
	uint8_t hdr[HEADER_SIZE]{};
	uint8_t kind = 0;
	uint16_t len = 0;
	CHECK(::recv(fds[1], hdr, sizeof(hdr), MSG_WAITALL) == static_cast<ssize_t>(sizeof(hdr)));
	CHECK(decodeHeader(hdr, sizeof(hdr), kind, len));
	CHECK(kind == KIND_RADIO_STATS && len == STATS_SIZE);
	uint8_t stats[STATS_SIZE]{};
	CHECK(::recv(fds[1], stats, sizeof(stats), MSG_WAITALL) == static_cast<ssize_t>(sizeof(stats)));
	CHECK(stats[18] == 1); // fem_level hook
	CHECK(stats[47] == CAP_SIGNAL);
	CHECK(getBe32(stats + 52) == 5U); // sim_ms

	CHECK(::recv(fds[1], hdr, sizeof(hdr), MSG_WAITALL) == static_cast<ssize_t>(sizeof(hdr)));
	CHECK(decodeHeader(hdr, sizeof(hdr), kind, len));
	CHECK(kind == KIND_ACK && len == 4);
	uint8_t ack_body[4]{};
	CHECK(::recv(fds[1], ack_body, sizeof(ack_body), MSG_WAITALL) == static_cast<ssize_t>(sizeof(ack_body)));
	CHECK(getBe32(ack_body) == 5U);

	::close(fds[1]);
#endif
}

TEST(vsx_bus_bridge, "ZTC-VSX-006", "BusBridge parses env ports, tracks FEM/RESET pins, and serializes SPI with TcpEngineClient")
{
	using namespace ztc::vsx;
	CHECK(parsePort(nullptr) == 0);
	CHECK(parsePort("") == 0);
	CHECK(parsePort("0") == 0);
	CHECK(parsePort("65536") == 0);
	CHECK(parsePort("12abc") == 0);
	CHECK(parsePort("5000") == 5000);

	Library lib;
	Chip chip;
	TcpEngineClient client(lib, chip);
	BusBridge bridge(client, lib);
	CHECK(!bridge.femEnabled());
	CHECK(!bridge.inReset());
	CHECK(!bridge.pinDio1());
	bridge.setPinTxEn(true);
	CHECK(bridge.femEnabled());
	bridge.setPinTxEn(false);
	CHECK(!bridge.femEnabled());
	bridge.setPinRxEn(true);
	CHECK(bridge.femEnabled());
	bridge.setPinRxEn(false);
	CHECK(!bridge.femEnabled());

	CHECK(bridge.setPinReset(true));
	CHECK(bridge.inReset());
	const uint8_t standby[2] = {0x80, 0x00};
	uint8_t rx[2]{0xAA, 0xBB};
	bridge.spiTransceive(standby, rx, sizeof(standby));
	CHECK(rx[0] == 0xAA && rx[1] == 0xBB);

	const char* path = getenv("MESHBENCH_RADIO_LIB");
	if (!path || !path[0]) return;

	CHECK(lib.open(path));
	CHECK(bridge.setPinReset(false));
	CHECK(!bridge.inReset());
	static Dio1Callback irq;
	static void *context;
	lib.set_dio1_callback = [](void *, Dio1Callback cb, void *u) { irq = cb; context = u; };
	int dio1_calls = 0;
	bridge.attachDio1([](void* u, int) { ++(*static_cast<int*>(u)); }, &dio1_calls);

	const uint8_t pkt_lora[2] = {0x8A, 0x01};
	bridge.spiTransceive(standby, rx, sizeof(standby));
	bridge.spiTransceive(pkt_lora, rx, sizeof(pkt_lora));
	State st{};
	CHECK(chip.getState(st));
	CHECK(st.mode == 0 && st.packet_type == 1);
	CHECK(!bridge.pinBusy());
	CHECK(irq && context == &bridge);
	irq(context, 1);
	CHECK(bridge.pinDio1() && dio1_calls == 1);
	irq(context, 0);
	CHECK(!bridge.pinDio1() && dio1_calls == 2);
	irq(context, 1);
	CHECK(bridge.setPinReset(true) && !bridge.pinDio1() && !chip.valid());
	CHECK(bridge.setPinReset(false));
	bridge.attachDio1(nullptr, nullptr);
	CHECK(!irq && !context);
}
