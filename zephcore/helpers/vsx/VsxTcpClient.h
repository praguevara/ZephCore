/* SPDX-License-Identifier: MIT */
#pragma once

#include "VsxLoader.h"

#if defined(__unix__) || defined(__APPLE__)
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace ztc::vsx {

struct TcpEngineHooks {
	void* user = nullptr;
	void (*settle)(void* user) = nullptr;
	bool (*fem_level)(void* user) = nullptr;
	uint32_t (*cpu_ms)(void* user) = nullptr;
};

// POSIX TCP client implementing MeshBench's VirtualSX1262Engine.cs wire loop.
// Serializes chip calls under _lock and invokes settle() outside _lock.
class TcpEngineClient {
public:
	using Hooks = TcpEngineHooks;

	TcpEngineClient(const Library& lib, Chip& chip, Hooks hooks = {})
		: _lib(lib), _chip(chip), _hooks(hooks)
	{
#if defined(__unix__) || defined(__APPLE__)
		pthread_mutex_init(&_lock, nullptr);
		pthread_mutex_init(&_tx_lock, nullptr);
#endif
	}

	~TcpEngineClient()
	{
		close();
#if defined(__unix__) || defined(__APPLE__)
		pthread_mutex_destroy(&_tx_lock);
		pthread_mutex_destroy(&_lock);
#endif
	}

	TcpEngineClient(const TcpEngineClient&) = delete;
	TcpEngineClient& operator=(const TcpEngineClient&) = delete;

	uint32_t simMs() const { return _sim_ms; }

	bool connectTo(const char* host, uint16_t port)
	{
		close();
#if defined(__unix__) || defined(__APPLE__)
		if (!host || !host[0] || !port) return false;
		char port_str[8];
		snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned>(port));
		addrinfo hints{};
		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_STREAM;
		addrinfo* res = nullptr;
		if (getaddrinfo(host, port_str, &hints, &res) != 0) return false;
		int fd = -1;
		for (addrinfo* it = res; it; it = it->ai_next) {
			fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
			if (fd < 0) continue;
			if (::connect(fd, it->ai_addr, it->ai_addrlen) == 0) break;
			::close(fd);
			fd = -1;
		}
		freeaddrinfo(res);
		if (fd < 0) return false;
		int one = 1;
		(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		_fd = fd;
		return true;
#else
		(void)host;
		(void)port;
		return false;
#endif
	}

	bool attachFd(int fd)
	{
		close();
#if defined(__unix__) || defined(__APPLE__)
		if (fd < 0) return false;
		_fd = fd;
		return true;
#else
		(void)fd;
		return false;
#endif
	}

	void close()
	{
#if defined(__unix__) || defined(__APPLE__)
		if (_fd >= 0) {
			::shutdown(_fd, SHUT_RDWR);
			::close(_fd);
			_fd = -1;
		}
#endif
	}

	// Process one wire message from the engine; returns false on EOF or protocol/I/O error.
	bool stepOnce()
	{
#if defined(__unix__) || defined(__APPLE__)
		if (_fd < 0) return false;
		uint8_t header[HEADER_SIZE];
		if (!readAll(header, sizeof(header))) return false;
		uint8_t kind = 0;
		uint16_t length = 0;
		if (!decodeHeader(header, sizeof(header), kind, length)) return false;
		uint8_t payload[MAX_FRAME_PAYLOAD];
		if (length > sizeof(payload)) {
			// Skip oversized payloads without allocating or killing the link.
			uint8_t scratch[64];
			size_t left = length;
			while (left > 0) {
				const size_t chunk = left < sizeof(scratch) ? left : sizeof(scratch);
				if (!readAll(scratch, chunk)) return false;
				left -= chunk;
			}
			return true;
		}
		if (length > 0 && !readAll(payload, length)) return false;
		handleMessage(kind, payload, length);
		return true;
#else
		return false;
#endif
	}

	void serve()
	{
		while (stepOnce()) {
		}
		close();
	}

	// Access the chip under the same lock used by the engine receive loop.
	template <typename Fn>
	void withChip(Fn&& fn)
	{
#if defined(__unix__) || defined(__APPLE__)
		pthread_mutex_lock(&_lock);
		fn(_chip);
		pthread_mutex_unlock(&_lock);
#else
		fn(_chip);
#endif
	}

private:
	const Library& _lib;
	Chip& _chip;
	Hooks _hooks;
	int _fd = -1;
	uint32_t _sim_ms = 0;
#if defined(__unix__) || defined(__APPLE__)
	pthread_mutex_t _lock{};
	pthread_mutex_t _tx_lock{};
#endif

	void settle()
	{
		if (_hooks.settle) _hooks.settle(_hooks.user);
	}

	void handleMessage(uint8_t kind, const uint8_t* payload, uint16_t length)
	{
		switch (kind) {
		case KIND_FRAME:
			if (length > 0) {
				withChip([&](Chip& c) { c.deliverFrame(payload, length); });
			}
			break;
		case KIND_TX_DONE:
			withChip([](Chip& c) { c.transmitFinished(); });
			break;
		case KIND_SIGNAL: {
			float rssi = 0.0f, snr = 0.0f;
			if (decodeSignal(payload, length, rssi, snr)) {
				withChip([&](Chip& c) { c.setLastSignal(rssi, snr); });
			}
			break;
		}
		case KIND_CHANNEL_BUSY:
			if (length >= 1) {
				const bool is_busy = payload[0] != 0;
				withChip([&](Chip& c) { c.setChannelBusy(is_busy); });
			}
			break;
		case KIND_TICK: {
			uint32_t to_ms = 0;
			if (decodeTick(payload, length, to_ms)) {
				advance(to_ms);
				return;
			}
			break;
		}
		default:
			// Unknown kinds (e.g. console traffic) are ignored per VirtualSX1262Engine.cs.
			break;
		}
		settle();
	}

	void advance(uint32_t to_ms)
	{
		withChip([&](Chip& c) {
			while (_sim_ms < to_ms) {
				++_sim_ms;
				c.tick(_sim_ms);
				drainTx(c);
			}
			c.tick(_sim_ms);
			drainTx(c);
			sendStats(c);
		});
		settle();
		uint8_t ack[HEADER_SIZE + 4];
		const size_t n = encodeAck(ack, sizeof(ack), to_ms);
		if (n > 0) (void)writeAll(ack, n);
	}

	void drainTx(Chip& c)
	{
		uint8_t frame[MAX_FRAME_PAYLOAD];
		const size_t n = c.takeTx(frame, sizeof(frame));
		if (n == 0) return;
		const size_t clamped = n <= sizeof(frame) ? n : sizeof(frame);
		uint8_t msg[HEADER_SIZE + MAX_FRAME_PAYLOAD];
		const size_t total = encodeMessage(msg, sizeof(msg), KIND_FRAME, frame, static_cast<uint16_t>(clamped));
		if (total > 0) (void)writeAll(msg, total);
	}

	void sendStats(Chip& c)
	{
		State st{};
		Counters cnt{};
		if (!c.getState(st) || !c.getCounters(cnt)) return;
		const bool fem = _hooks.fem_level ? _hooks.fem_level(_hooks.user) : false;
		const uint32_t cpu = _hooks.cpu_ms ? _hooks.cpu_ms(_hooks.user) : _sim_ms;
		uint8_t body[STATS_SIZE];
		const size_t body_len = encodeStatsPayload(body, sizeof(body), _lib.abiMinor(), st, cnt, fem, cpu, _sim_ms, false);
		if (body_len == 0) return;
		uint8_t msg[HEADER_SIZE + STATS_SIZE];
		const size_t total = encodeMessage(msg, sizeof(msg), KIND_RADIO_STATS, body, static_cast<uint16_t>(body_len));
		if (total > 0) (void)writeAll(msg, total);
	}

#if defined(__unix__) || defined(__APPLE__)
	bool readAll(uint8_t* dst, size_t len)
	{
		size_t got = 0;
		while (got < len) {
			const ssize_t r = ::recv(_fd, dst + got, len - got, 0);
			if (r <= 0) return false;
			got += static_cast<size_t>(r);
		}
		return true;
	}

	bool writeAll(const uint8_t* src, size_t len)
	{
		pthread_mutex_lock(&_tx_lock);
		size_t sent = 0;
		bool ok = true;
		while (sent < len) {
			const ssize_t w = ::send(_fd, src + sent, len - sent, 0);
			if (w <= 0) {
				ok = false;
				break;
			}
			sent += static_cast<size_t>(w);
		}
		pthread_mutex_unlock(&_tx_lock);
		return ok;
	}
#endif
};

} // namespace ztc::vsx
