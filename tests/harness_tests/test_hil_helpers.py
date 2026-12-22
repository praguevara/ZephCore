"""Unit tests for HIL serial JSON parsing helpers."""

import importlib.util
import sys
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MESH_DIR = str(ROOT / "tests/meshbench")
if MESH_DIR not in sys.path:
	sys.path.insert(0, MESH_DIR)

if "pytest" not in sys.modules:
	stub = types.ModuleType("pytest")
	stub.mark = types.SimpleNamespace(
		skipif=lambda *a, **kw: (lambda f: f),
		parametrize=lambda *a, **kw: (lambda f: f),
	)
	stub.param = lambda *a, **kw: a[0]
	stub.fail = lambda msg: (_ for _ in ()).throw(AssertionError(msg))
	sys.modules["pytest"] = stub

SPEC = importlib.util.spec_from_file_location("meshbench_test_hil", ROOT / "tests/meshbench/test_hil.py")
test_hil = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(test_hil)


class _ChunkedPort:
	def __init__(self, chunks):
		self._chunks = list(chunks)
		self.sent = []

	def reset_input_buffer(self):
		pass

	def write(self, data):
		self.sent.append(data)

	@property
	def in_waiting(self):
		return len(self._chunks[0]) if self._chunks else 0

	def read(self, _n):
		return self._chunks.pop(0) if self._chunks else b""


class HilHelperTests(unittest.TestCase):
	def test_stats_packets_waits_for_complete_json_across_chunks(self):
		port = _ChunkedPort([
			b'stats-packets\r\n  -> {"recv":1,"sent":2,"flood_rx":',
			b'1,"direct_rx":0}\r\n',
		])
		self.assertEqual(
			test_hil._stats_packets(port, timeout_s=1.0),
			{"recv": 1, "sent": 2, "flood_rx": 1, "direct_rx": 0},
		)
		self.assertEqual(port.sent, [b"stats-packets\n"])

	def test_stats_packets_fails_on_incomplete_reply(self):
		port = _ChunkedPort([b'  -> {"recv":1,"flood_rx":'])
		with self.assertRaises(AssertionError):
			test_hil._stats_packets(port, timeout_s=0.1)


if __name__ == "__main__":
	unittest.main()
