"""Opt-in RF round trip with real Companion frames. See docs/zephtacore/lr-rx/TX.md."""
import hashlib
import hmac
import json
import os
import secrets
import struct
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack

import pytest


class Companion:
	def __init__(self, path):
		self.path = path
		self.open()

	def open(self):
		import serial
		self.port = serial.Serial(self.path, 115200, timeout=.2, exclusive=True)
		time.sleep(.4)

	def close(self):
		self.port.close()

	def frames(self, seconds):
		deadline = time.monotonic() + seconds
		while time.monotonic() < deadline:
			if self.port.read() != b">":
				continue
			size, = struct.unpack("<H", self.port.read(2))
			assert 0 < size < 1024
			frame = self.port.read(size)
			assert len(frame) == size
			yield frame

	def command(self, data, reply=0):
		self.port.write(b"<" + struct.pack("<H", len(data)) + data)
		for frame in self.frames(4):
			assert frame[0] != 1, ("command refused", data[0], frame[1])
			if frame[0] == reply:
				return frame[1:]
		raise TimeoutError(data[0])

	def cli(self, text):
		return self.command(b"B" + text.encode(), 29).decode()

	def slot(self):
		value = self.command(bytes([31, 8]), 18)
		assert len(value) == 49 and value[0] == 8
		return value[1:]

	def diagnostic(self):
		# The USB console selects binary or text for the lifetime of a connection.
		self.close()
		time.sleep(.4)
		try:
			self.open()
			self.port.write(b"txdiag\r")
			end = time.monotonic() + 4
			while time.monotonic() < end:
				line = self.port.readline()
				if b"  -> T " in line:
					values = list(map(int, line.split(b"  -> T ")[1].split()))
					assert len(values) == 13
					return values
			raise TimeoutError("txdiag")
		finally:
			self.close()
			time.sleep(.4)
			self.open()

	def heard(self, matches):
		for frame in self.frames(4):
			if frame[0] == 0x88 and matches(frame[3:]):
				return frame[3:]
		return None


def original(raw, key, stamp, text):
	from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
	if len(raw) < 21 or raw[0] != 0x15 or raw[1] & 63 or raw[2] != hashlib.sha256(key).digest()[0]:
		return False
	if not hmac.compare_digest(raw[3:5], hmac.digest(key, raw[5:], "sha256")[:2]):
		return False
	plain = Cipher(algorithms.AES(key), modes.ECB()).decryptor().update(raw[5:]).rstrip(b"\0")
	return plain[:5] == stamp + b"\0" and plain.endswith(b": " + text)


def restore_slot(node, temporary):
	if node.slot() == temporary:
		node.command(bytes([32, 8]) + bytes(48))
	assert not any(node.slot())


def set_power(node, dbm):
	node.cli(f"set tx {dbm}")
	assert node.cli("get tx") == f"> {dbm}"


@pytest.mark.skipif(os.getenv("ZTC_HIL_ECHO") != "1", reason="requires dedicated T1000-E and M1")
def test_channel_echo():
	passive = os.getenv("ZTC_ECHO_PASSIVE") == "1"
	count = int(os.getenv("ZTC_ECHO_COUNT", "3"))
	assert 1 <= count <= 32
	key = secrets.token_bytes(16)
	slot = ("echo" + secrets.token_hex(4)).encode().ljust(32, b"\0") + key
	results = []
	with ExitStack() as cleanup:
		nodes = []
		for suffix, board in (("A", "T1000-E"), ("B", "ThinkNode M1")):
			node = Companion(os.environ["ZTC_HIL_PORT_" + suffix])
			cleanup.callback(node.close)
			nodes.append(node)
			assert node.cli("board") == board
			assert node.cli("get radio") == "> 869.618,62.5,7,6"
			assert node.cli("get tx") == "> 22"
		tx, peer = nodes
		assert tx.cli("get rxduty") == "> 1"
		previous = tx.diagnostic()[0]
		assert not any(tx.slot()), "slot 8 must be empty"
		if not passive:
			info = peer.command(bytes([1]) + bytes(7), 5)
			assert len(info) >= 35
		cleanup.callback(restore_slot, tx, slot)
		tx.command(bytes([32, 8]) + slot)
		assert tx.slot() == slot
		for node in ([tx] if passive else nodes):
			cleanup.callback(set_power, node, 22)
			set_power(node, -9)
		resend = False
		for index in range(count):
			start = time.monotonic()
			stamp = struct.pack("<I", int(time.time()))
			if not resend:
				text = b"Echo " + secrets.token_hex(4).encode()
			before = json.loads(peer.cli("stats-packets"))
			tx.command(bytes([3, 0, 8]) + stamp + text)
			raw = peer.heard(lambda f: original(f, key, stamp, text))
			paths = None
			echo = None
			if raw:
				width = 1 + (raw[1] >> 6)
				if passive:
					def matching_path(f):
						if len(f) < 3 or f[0] != raw[0] or not (f[1] & 63):
							return False
						pos = 2 + (f[1] & 63) * (1 + (f[1] >> 6))
						return f[pos:] == raw[2:]
					def echoes(node):
						return [(f[3:], struct.unpack("bb", f[1:3])) for f in node.frames(4)
							if f[0] == 0x88 and matching_path(f[3:])]

					with ThreadPoolExecutor(2) as pool:
						local, remote = pool.map(echoes, (tx, peer))
					echo = bool(local)
					def metrics(items, other):
						seen = {f for f, _ in other}
						return [[f[1] & 63, rssi, snr / 4, f in seen] for f, (snr, rssi) in items]

					paths = [metrics(local, remote), metrics(remote, local)]
				else:
					repeated = raw[:1] + bytes([raw[1] + 1]) + info[3:3 + width] + raw[2:]
					peer.command(b"\x41\x01" + repeated)
					echo = tx.heard(lambda f: f == repeated)
			time.sleep(.45)
			trace = tx.diagnostic()
			after = json.loads(peer.cli("stats-packets"))
			delta = {k: after[k] - before[k] for k in ("sent", "recv", "recv_errors")}
			print(json.dumps(dict(index=index, resend=resend, peer=bool(raw), echo=bool(echo),
				paths=paths, delta=delta, trace=trace)), flush=True)
			seq, cmd, queued, setup, word, launch, done, rx, _, heard, _, pushed, _ = trace
			results.append(seq == previous + 1 and word == 0x12 and
				0 < cmd <= queued <= setup <= launch <= done <= rx and
				bool(echo) and 0 < pushed <= heard)
			resend = not pushed and not resend
			previous = seq
			time.sleep(max(0, 5 - (time.monotonic() - start)))
	assert all(results), results
