"""Unit tests for MeshBench console JSON extraction helpers."""

import importlib.util
import sys
import tempfile
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MESH_DIR = str(ROOT / "tests/meshbench")
if MESH_DIR not in sys.path:
	sys.path.insert(0, MESH_DIR)

# test_relay.py imports pytest at module level; provide a tiny stub when pytest is absent.
if "pytest" not in sys.modules:
	stub = types.ModuleType("pytest")
	stub.mark = types.SimpleNamespace(
		skipif=lambda *a, **kw: (lambda f: f),
		parametrize=lambda *a, **kw: (lambda f: f),
	)
	stub.param = lambda *a, **kw: a[0]
	stub.fail = lambda msg: (_ for _ in ()).throw(AssertionError(msg))
	sys.modules["pytest"] = stub

SPEC = importlib.util.spec_from_file_location("meshbench_test_relay", ROOT / "tests/meshbench/test_relay.py")
test_relay = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(test_relay)


class MeshbenchRelayHelperTests(unittest.TestCase):
	def test_soak_distinguishes_direct_advert_from_flood(self):
		def tx(sender, mid):
			return types.SimpleNamespace(kind="tx", from_=sender, message_id=mid, detail="116 bytes, 508 ms on air")
		events = [tx("Alice", 1), tx("Relay", 1), tx("Alice", 2)]
		delta = {"direct_tx": 1, "flood_tx": 1}
		self.assertIs(test_relay.soak_flood(events, delta), events[0])
		for invalid in (events[::2], events + [tx("Relay", 2)], events + [events[0]]):
			with self.assertRaises(AssertionError):
				test_relay.soak_flood(invalid, delta)

	def test_late_ack_requires_matching_complete_confirmation(self):
		sent = bytes.fromhex("3e0a0006017146869b94130000")
		ack = bytes.fromhex("3e0900827146869bd0130000")
		self.assertEqual(test_relay.late_ack(sent + ack), {"estimate_ms": 5012, "confirmed_ms": 5072})
		for data in (ack, ack + sent, sent + ack[:-1], sent + ack.replace(b"q", b"x"),
				sent + ack[:-4] + sent[-4:], sent + b">\x0d\x00\x88" + ack):
			self.assertIsNone(test_relay.late_ack(data))

	def test_bbs_late_confirmation_after_send_only(self):
		with tempfile.TemporaryDirectory() as tmp:
			log = Path(tmp) / "usb"
			sent = bytes.fromhex("3e0a000600316f9ff56c030000")
			ack = bytes.fromhex("3e090082316f9ff537040000")
			log.write_bytes(sent + ack)
			record = {}
			match = test_relay.confirmation(log, log.stat().st_size, "/del 128 1", record)
			state = {"recent": ["no ack from NodeA within 876 ms: /del 128 1"]}
			self.assertFalse(match(state))
			log.write_bytes((sent + ack) * 2)
			self.assertFalse(match({"recent": ["no ack from NodeA within 876 ms: /del 128 2"]}))
			self.assertTrue(match(state))
			self.assertEqual(record["late_ack"], {"estimate_ms": 876, "confirmed_ms": 1079})

	def test_channel_rx_with_interleaved_nodeinfo(self):
		def pair(pid, size):
			return [types.SimpleNamespace(kind="tx", from_="Bob", packet_id=pid, detail=f"{size} bytes, 238 ms on air"),
				types.SimpleNamespace(kind="rx", to="Relay", packet_id=pid)]
		msg = pair(6, 37)
		info = pair(7, 88)
		self.assertIs(test_relay.channel_rx(info + msg, "Bob"), msg[1])
		for invalid in (info, msg[:1] + info, msg + pair(8, 37)):
			with self.assertRaises(AssertionError):
				test_relay.channel_rx(invalid, "Bob")

	def test_extract_json_rejects_truncated_line(self):
		partial = 'stats-core\r\n  -> {"battery_mv":4199,"uptime_secs":59,"errors":0,'
		self.assertIsNone(test_relay.extract_json_object(partial, '"uptime_secs"'))

	def test_extract_json_skips_other_objects_and_parses_complete_line(self):
		output = (
			'stats-packets\r\n  -> {"recv":1,"sent":2}\r\n'
			'stats-core\r\n  -> {"battery_mv":4199,"uptime_secs":59,"errors":0,"queue_len":0}\r\n'
		)
		self.assertEqual(
			test_relay.extract_json_object(output, '"uptime_secs"'),
			{"battery_mv": 4199, "uptime_secs": 59, "errors": 0, "queue_len": 0},
		)

	def test_extract_json_handles_malformed_prefix_brace(self):
		output = 'log {not json} -> {"recv":0,"recv_errors":0}\r\n'
		self.assertEqual(
			test_relay.extract_json_object(output, '"recv_errors"'),
			{"recv": 0, "recv_errors": 0},
		)

	def test_expect_json_reads_from_offset(self):
		with tempfile.TemporaryDirectory() as tmp:
			log = Path(tmp) / "console.log"
			old = 'stats-core\r\n  -> {"uptime_secs":1,"queue_len":9}\r\n'
			new = 'stats-core\r\n  -> {"uptime_secs":2,"queue_len":0}\r\n'
			log.write_text(old + new)
			self.assertEqual(
				test_relay.expect_json(log, '"uptime_secs"', len(old), timeout=1),
				{"uptime_secs": 2, "queue_len": 0},
			)


if __name__ == "__main__":
	unittest.main()
