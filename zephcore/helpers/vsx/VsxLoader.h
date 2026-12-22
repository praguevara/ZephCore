/* SPDX-License-Identifier: MIT */
#pragma once

#include "VsxProtocol.h"

#if defined(__unix__) || defined(__APPLE__)
#include <dlfcn.h>
#include <stdio.h>
#endif

namespace ztc::vsx {

using Dio1Callback = void (*)(void* user, int asserted);

// POSIX dynamic loader for MeshBench's libvirtualsx1262.{so,dylib} (ABI 1.3-1.9).
// Symbols match MeshBench VirtualSX1262Lib.cs verbatim.
class Library {
public:
	Library() = default;
	~Library() { close(); }
	Library(const Library&) = delete;
	Library& operator=(const Library&) = delete;

	using AbiVersionFn = void (*)(int* major, int* minor);
	using CreateFn = void* (*)();
	using DestroyFn = void (*)(void* chip);
	using SetDio1CallbackFn = void (*)(void* chip, Dio1Callback fn, void* user);
	using SpiBeginFn = void (*)(void* chip);
	using SpiByteFn = uint8_t (*)(void* chip, uint8_t out_byte);
	using SpiEndFn = void (*)(void* chip);
	using BusyFn = int (*)(void* chip);
	using TickFn = void (*)(void* chip, uint64_t now_ms);
	using SetChannelBusyFn = void (*)(void* chip, int busy);
	using DeliverFrameFn = void (*)(void* chip, const uint8_t* frame, size_t len);
	using TransmitFinishedFn = void (*)(void* chip);
	using TakeTxFn = size_t (*)(void* chip, uint8_t* dst, size_t cap);
	using SetFemEnabledFn = void (*)(void* chip, int enabled);
	using SetLastSignalFn = void (*)(void* chip, float rssi_dbm, float snr_db);
	using GetStateFn = void (*)(void* chip, State* state);
	using GetCountersFn = void (*)(void* chip, Counters* counters);
	using SetNoiseSeedFn = void (*)(void* chip, uint64_t seed);

	AbiVersionFn abi_version = nullptr;
	CreateFn create = nullptr;
	DestroyFn destroy = nullptr;
	SetDio1CallbackFn set_dio1_callback = nullptr;
	SpiBeginFn spi_begin = nullptr;
	SpiByteFn spi_byte = nullptr;
	SpiEndFn spi_end = nullptr;
	BusyFn busy = nullptr;
	TickFn tick = nullptr;
	SetChannelBusyFn set_channel_busy = nullptr;
	DeliverFrameFn deliver_frame = nullptr;
	TransmitFinishedFn transmit_finished = nullptr;
	TakeTxFn take_tx = nullptr;
	SetFemEnabledFn set_fem_enabled = nullptr;
	SetLastSignalFn set_last_signal = nullptr;
	GetStateFn get_state = nullptr;
	GetCountersFn get_counters = nullptr;
	SetNoiseSeedFn set_noise_seed = nullptr;

	bool isOpen() const { return _handle != nullptr; }
	int abiMinor() const { return _abi_minor; }
	const char* error() const { return _error; }

	bool open(const char* path)
	{
		close();
#if defined(__unix__) || defined(__APPLE__)
		if (!path || !path[0]) {
			setError("empty library path");
			return false;
		}
		_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
		if (!_handle) {
			const char* err = dlerror();
			setError(err ? err : "dlopen failed");
			return false;
		}
		if (!bind(abi_version, "vsx_abi_version") ||
		    !bind(create, "vsx_create") ||
		    !bind(destroy, "vsx_destroy") ||
		    !bind(set_dio1_callback, "vsx_set_dio1_callback") ||
		    !bind(spi_begin, "vsx_spi_begin") ||
		    !bind(spi_byte, "vsx_spi_byte") ||
		    !bind(spi_end, "vsx_spi_end") ||
		    !bind(busy, "vsx_busy") ||
		    !bind(tick, "vsx_tick") ||
		    !bind(set_channel_busy, "vsx_set_channel_busy") ||
		    !bind(deliver_frame, "vsx_deliver_frame") ||
		    !bind(transmit_finished, "vsx_transmit_finished") ||
		    !bind(take_tx, "vsx_take_tx") ||
		    !bind(set_fem_enabled, "vsx_set_fem_enabled") ||
		    !bind(set_last_signal, "vsx_set_last_signal") ||
		    !bind(get_state, "vsx_get_state") ||
		    !bind(get_counters, "vsx_get_counters") ||
		    !bind(set_noise_seed, "vsx_set_noise_seed")) {
			close(true);
			return false;
		}
		int major = 0, minor = 0;
		abi_version(&major, &minor);
		if (!abiSupported(major, minor)) {
			snprintf(_error, sizeof(_error), "unsupported virtual-sx1262 ABI %d.%d", major, minor);
			close(true);
			return false;
		}
		_abi_minor = minor;
		_error[0] = '\0';
		return true;
#else
		(void)path;
		setError("dlopen unavailable on this platform");
		return false;
#endif
	}

	void close() { close(false); }

private:
	void* _handle = nullptr;
	int _abi_minor = 0;
	char _error[160] = {};

	void setError(const char* msg)
	{
#if defined(__unix__) || defined(__APPLE__)
		snprintf(_error, sizeof(_error), "%s", msg ? msg : "unknown error");
#else
		(void)msg;
#endif
	}

	void clearSymbols()
	{
		abi_version = nullptr;
		create = nullptr;
		destroy = nullptr;
		set_dio1_callback = nullptr;
		spi_begin = nullptr;
		spi_byte = nullptr;
		spi_end = nullptr;
		busy = nullptr;
		tick = nullptr;
		set_channel_busy = nullptr;
		deliver_frame = nullptr;
		transmit_finished = nullptr;
		take_tx = nullptr;
		set_fem_enabled = nullptr;
		set_last_signal = nullptr;
		get_state = nullptr;
		get_counters = nullptr;
		set_noise_seed = nullptr;
	}

	void close(bool keep_error)
	{
#if defined(__unix__) || defined(__APPLE__)
		if (_handle) {
			dlclose(_handle);
			_handle = nullptr;
		}
#endif
		_abi_minor = 0;
		clearSymbols();
		if (!keep_error) _error[0] = '\0';
	}

	template <typename Fn>
	bool bind(Fn& out, const char* name)
	{
#if defined(__unix__) || defined(__APPLE__)
		dlerror();
		void* sym = dlsym(_handle, name);
		if (!sym) {
			snprintf(_error, sizeof(_error), "missing symbol %s", name);
			return false;
		}
		out = reinterpret_cast<Fn>(sym);
		return true;
#else
		(void)out;
		(void)name;
		return false;
#endif
	}
};

// Move-only chip handle wrapping one virtual-sx1262 instance and byte-SPI transactions.
class Chip {
public:
	Chip() = default;
	~Chip() { reset(); }
	Chip(const Chip&) = delete;
	Chip& operator=(const Chip&) = delete;

	bool init(const Library& lib)
	{
		reset();
		if (!lib.isOpen() || !lib.create || !lib.destroy) return false;
		_chip = lib.create();
		if (!_chip) return false;
		_lib = &lib;
		return true;
	}

	void reset()
	{
		if (_chip && _lib && _lib->destroy) _lib->destroy(_chip);
		_chip = nullptr;
		_lib = nullptr;
	}

	bool valid() const { return _chip != nullptr && _lib != nullptr; }

	void setDio1Callback(Dio1Callback fn, void* user)
	{
		if (valid()) _lib->set_dio1_callback(_chip, fn, user);
	}

	void spiTransceive(const uint8_t* tx, uint8_t* rx, size_t len)
	{
		if (!valid()) return;
		_lib->spi_begin(_chip);
		for (size_t i = 0; i < len; ++i) {
			const uint8_t out = tx ? tx[i] : 0;
			const uint8_t in = _lib->spi_byte(_chip, out);
			if (rx) rx[i] = in;
		}
		_lib->spi_end(_chip);
	}

	bool busy() const { return valid() && _lib->busy(_chip) != 0; }
	void tick(uint64_t now_ms) { if (valid()) _lib->tick(_chip, now_ms); }
	void setChannelBusy(bool busy) { if (valid()) _lib->set_channel_busy(_chip, busy ? 1 : 0); }
	void deliverFrame(const uint8_t* frame, size_t len) { if (valid()) _lib->deliver_frame(_chip, frame, len); }
	void transmitFinished() { if (valid()) _lib->transmit_finished(_chip); }
	size_t takeTx(uint8_t* dst, size_t cap) { return valid() ? _lib->take_tx(_chip, dst, cap) : 0; }
	void setFemEnabled(bool enabled) { if (valid()) _lib->set_fem_enabled(_chip, enabled ? 1 : 0); }
	void setLastSignal(float rssi_dbm, float snr_db) { if (valid()) _lib->set_last_signal(_chip, rssi_dbm, snr_db); }
	void setNoiseSeed(uint64_t seed) { if (valid()) _lib->set_noise_seed(_chip, seed); }

	bool getState(State& out) const
	{
		if (!valid()) return false;
		out = {};
		_lib->get_state(_chip, &out);
		return true;
	}

	bool getCounters(Counters& out) const
	{
		if (!valid()) return false;
		out = {};
		_lib->get_counters(_chip, &out);
		return true;
	}

private:
	const Library* _lib = nullptr;
	void* _chip = nullptr;
};

} // namespace ztc::vsx
