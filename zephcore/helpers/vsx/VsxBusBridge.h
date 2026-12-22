/* SPDX-License-Identifier: MIT */
#pragma once

#include "VsxTcpClient.h"

#include <atomic>
#include <errno.h>
#include <stdlib.h>

namespace ztc::vsx {

struct EnvConfig {
	const char* lib_path = nullptr;
	const char* engine_host = nullptr;
	uint16_t engine_port = 0;
};

// Parse port string in 1..65535; returns 0 on empty or invalid input.
inline uint16_t parsePort(const char* s)
{
	if (!s || !s[0]) return 0;
	char* end = nullptr;
	errno = 0;
	const unsigned long v = strtoul(s, &end, 10);
	if (errno != 0 || end == s || *end != '\0' || v == 0 || v > 65535UL) return 0;
	return static_cast<uint16_t>(v);
}

inline EnvConfig loadEnvConfig()
{
	EnvConfig cfg{};
	cfg.lib_path = getenv("MESHBENCH_RADIO_LIB");
	cfg.engine_host = getenv("MESHBENCH_ENGINE_HOST");
	cfg.engine_port = parsePort(getenv("MESHBENCH_ENGINE_PORT"));
	return cfg;
}

// Host-testable SPI/GPIO bridge surface for a Zephyr native_sim driver over virtual-sx1262.
// Keeps chip access serialized with TcpEngineClient::withChip() and tracks DIO1/FEM/RESET pins.
class BusBridge {
public:
	explicit BusBridge(TcpEngineClient& client, const Library& lib)
		: _client(client), _lib(lib)
	{
	}

	~BusBridge() { attachDio1(nullptr, nullptr); }

	// Runs under the chip lock. The callback may read pinDio1(), but must not issue SPI.
	void attachDio1(Dio1Callback cb, void* user)
	{
		_client.withChip([this, cb, user](Chip& c) {
			_dio1_cb = cb;
			_dio1_user = user;
			c.setDio1Callback(cb ? &BusBridge::onDio1Trampoline : nullptr, cb ? this : nullptr);
		});
	}

	bool pinBusy() const
	{
		bool busy = false;
		_client.withChip([&](Chip& c) { busy = c.busy(); });
		return busy;
	}

	bool pinDio1() const { return _dio1_level; }
	bool femEnabled() const { return _fem_en; }
	bool inReset() const { return _in_reset; }

	void setPinTxEn(bool level)
	{
		_tx_en = level;
		updateFem();
	}

	void setPinRxEn(bool level)
	{
		_rx_en = level;
		updateFem();
	}

	// Assert (true) or release (false) active-low SX126x reset; release recreates the virtual chip.
	bool setPinReset(bool asserted)
	{
		if (asserted) {
			_client.withChip([](Chip& c) { c.reset(); });
			_in_reset = true;
			_dio1_level = false;
			return true;
		}
		if (!_in_reset) return true;
		bool ok = false;
		_client.withChip([&](Chip& c) {
			_dio1_level = false;
			ok = c.init(_lib);
			if (ok) {
				c.setDio1Callback(&BusBridge::onDio1Trampoline, this);
				c.setFemEnabled(_fem_en);
			}
		});
		if (ok) {
			_in_reset = false;
		}
		return ok;
	}

	void spiTransceive(const uint8_t* tx, uint8_t* rx, size_t len)
	{
		if (_in_reset || len == 0) return;
		_client.withChip([&](Chip& c) { c.spiTransceive(tx, rx, len); });
	}

private:
	TcpEngineClient& _client;
	const Library& _lib;
	Dio1Callback _dio1_cb = nullptr;
	void* _dio1_user = nullptr;
	std::atomic<bool> _dio1_level{false};
	bool _tx_en = false;
	bool _rx_en = false;
	bool _fem_en = false;
	bool _in_reset = false;

	static void onDio1Trampoline(void* user, int asserted)
	{
		auto* self = static_cast<BusBridge*>(user);
		const bool level = asserted != 0;
		self->_dio1_level = level;
		if (self->_dio1_cb) self->_dio1_cb(self->_dio1_user, asserted);
	}

	void updateFem()
	{
		_fem_en = _tx_en || _rx_en;
		_client.withChip([this](Chip& c) { c.setFemEnabled(_fem_en); });
	}
};

} // namespace ztc::vsx
