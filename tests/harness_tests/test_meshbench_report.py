"""Pins how tests/meshbench/report.py classifies each MeshBench outcome."""

import contextlib
import importlib.util
import io
import shutil
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("meshbench_report", ROOT / "tests/meshbench/report.py")
report = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(report)

COLLECTED = """tests/meshbench/test_relay.py::test_relay[candidate]
tests/meshbench/test_relay.py::test_relay[chain]
tests/meshbench/test_relay.py::test_relay[interop]
tests/meshbench/test_relay.py::test_relay[soak]
tests/meshbench/test_bbs.py::test_bbs[bbs_sync_pair]
tests/meshbench/test_bbs.py::test_bbs_lite_rotation
tests/meshbench/test_hil.py::test_hil_cli_smoke

7 tests collected in 0.05s
"""


def case(module, name, body=""):
	return f'<testcase classname="tests.meshbench.{module}" name="{name}" time="1.0">{body}</testcase>'


def junit(*cases):
	return '<?xml version="1.0" encoding="utf-8"?><testsuites><testsuite name="pytest">' + "".join(cases) + "</testsuite></testsuites>"


PASS_CANDIDATE = case("test_relay", "test_relay[candidate]")
FAIL_ASSERT = case("test_relay", "test_relay[chain]",
	'<failure message="AssertionError: Bob got 0&#10;assert 0 == 1">E   AssertionError: Bob got 0\n\ntests/meshbench/test_relay.py:57: AssertionError</failure>')
FAIL_BARE_ASSERT = case("test_relay", "test_relay[chain]",
	'<failure message="assert 0 &gt;= 1&#10; +  where 0 = len([])">E     assert 0 &gt;= 1\n\ntests/meshbench/test_relay.py:57: AssertionError</failure>')
FAIL_PYTEST = case("test_relay", "test_relay[chain]",
	'<failure message="Failed: missing reply">E   Failed: missing reply\n\ntests/meshbench/test_bbs.py:38: Failed</failure>')
FAIL_EXCEPTION = case("test_relay", "test_relay[interop]",
	'<failure message="TimeoutError: engine timed out">E   TimeoutError: engine timed out\n\n/x/meshbench/client.py:9: TimeoutError</failure>')
SETUP_ERROR = case("test_relay", "test_relay[interop]",
	'<error message="failed on setup with &quot;OSError: socket&quot;">E   OSError: socket\n\ntests/meshbench/test_relay.py:4: OSError</error>')
SKIP_SOAK = case("test_relay", "test_relay[soak]", '<skipped type="pytest.skip" message="extended run">x</skipped>')
SKIP_INTEROP = case("test_relay", "test_relay[interop]", '<skipped type="pytest.skip" message="requires companion UF2">x</skipped>')
SKIP_BBS = case("test_bbs", "test_bbs[bbs_sync_pair]", '<skipped type="pytest.skip" message="requires ZTC_BBS_UF2">x</skipped>')
PASS_BBS = case("test_bbs", "test_bbs[bbs_sync_pair]")
PASS_LITE = case("test_bbs", "test_bbs_lite_rotation")
SKIP_LITE = case("test_bbs", "test_bbs_lite_rotation", '<skipped type="pytest.skip" message="requires ZTC_BBS_LITE_UF2">x</skipped>')
SKIP_HIL = case("test_hil", "test_hil_cli_smoke", '<skipped type="pytest.skip" message="requires bench">x</skipped>')

PROFILE = ["test_relay.py::test_relay[soak]", "test_bbs.py::*", "test_hil.py::*"]


class Lab:
	def __init__(self, xml=None, collected=COLLECTED, evidence=("candidate", "chain", "interop")):
		self._tmp = tempfile.TemporaryDirectory()
		self.path = Path(self._tmp.name)
		if xml is not None:
			(self.path / "report.xml").write_text(xml)
		if collected is not None:
			(self.path / "collected.txt").write_text(collected)
		for name in evidence:
			out = self.path / "results" / name
			out.mkdir(parents=True)
			(out / "engine.log").write_text("")

	def states(self, expect_skip=PROFILE):
		return {cid: state for cid, state, _ in report.verdict(self.path, expect_skip)}

	def run(self, *argv):
		buf = io.StringIO()
		with contextlib.redirect_stdout(buf):
			code = report.main([str(self.path), *argv])
		return code, buf.getvalue()

	def close(self):
		self._tmp.cleanup()


class MeshbenchReportTests(unittest.TestCase):
	def lab(self, *args, **kwargs):
		lab = Lab(*args, **kwargs)
		self.addCleanup(lab.close)
		return lab

	def full(self, *cases):
		base = {"candidate": PASS_CANDIDATE, "chain": case("test_relay", "test_relay[chain]"),
			"interop": case("test_relay", "test_relay[interop]"), "soak": SKIP_SOAK, "bbs": SKIP_BBS, "lite": SKIP_LITE, "hil": SKIP_HIL}
		for key, value in cases:
			base[key] = value
		return junit(*base.values())

	def test_clean_profile_passes_check(self):
		code, out = self.lab(self.full()).run("--check", *sum((["--expect-skip", p] for p in PROFILE), []))
		self.assertEqual(code, 0)
		self.assertIn("MeshBench verdict: PASS", out)

	def test_assertion_and_pytest_fail_are_functional(self):
		for body in (FAIL_ASSERT, FAIL_BARE_ASSERT, FAIL_PYTEST):
			states = self.lab(self.full(("chain", body))).states()
			self.assertEqual(states["test_relay.py::test_relay[chain]"], report.FUNCTIONAL)

	def test_other_exception_and_setup_error_are_infrastructure(self):
		for body in (FAIL_EXCEPTION, SETUP_ERROR):
			states = self.lab(self.full(("interop", body))).states()
			self.assertEqual(states["test_relay.py::test_relay[interop]"], report.INFRASTRUCTURE)

	def test_skip_outside_profile_is_unexpected(self):
		lab = self.lab(self.full(("interop", SKIP_INTEROP)))
		self.assertEqual(lab.states()["test_relay.py::test_relay[interop]"], report.UNEXPECTED_SKIP)
		self.assertEqual(lab.states()["test_relay.py::test_relay[soak]"], report.EXPECTED_SKIP)

	def test_bracket_in_pattern_is_literal(self):
		states = self.lab(self.full()).states(["test_relay.py::test_relay[s]", "test_bbs.py::*", "test_hil.py::*"])
		self.assertEqual(states["test_relay.py::test_relay[soak]"], report.UNEXPECTED_SKIP)

	def test_collected_case_absent_from_junit_is_missing(self):
		xml = junit(PASS_CANDIDATE, SKIP_SOAK, SKIP_BBS, SKIP_LITE, SKIP_HIL)
		states = self.lab(xml).states()
		self.assertEqual(states["test_relay.py::test_relay[chain]"], report.MISSING)
		self.assertEqual(states["test_relay.py::test_relay[interop]"], report.MISSING)

	def test_no_junit_fails_and_lists_every_case(self):
		lab = self.lab(None)
		states = lab.states()
		self.assertEqual(states["(run)"], report.INFRASTRUCTURE)
		self.assertEqual(sum(s == report.MISSING for s in states.values()), 7)
		code, out = lab.run("--check")
		self.assertEqual(code, 1)
		self.assertIn("MeshBench verdict: FAIL", out)

	def test_unreadable_junit_is_infrastructure(self):
		code, out = self.lab("<testsuites><testcase").run("--check")
		self.assertEqual(code, 1)
		self.assertIn("unreadable JUnit report", out)

	def test_missing_inventory_is_infrastructure(self):
		states = self.lab(self.full(), collected=None).states()
		self.assertEqual(states["(run)"], report.INFRASTRUCTURE)

	def test_pass_without_engine_log_is_infrastructure(self):
		states = self.lab(self.full(), evidence=("candidate", "interop")).states()
		self.assertEqual(states["test_relay.py::test_relay[chain]"], report.INFRASTRUCTURE)

	def test_bbs_evidence_uses_its_own_scenario_directory(self):
		lab = self.lab(self.full(("bbs", PASS_BBS), ("lite", PASS_LITE)),
			evidence=("candidate", "chain", "interop", "bbs_sync_pair", "bbs_lite_rotation"))
		states = lab.states()
		self.assertEqual(states["test_bbs.py::test_bbs[bbs_sync_pair]"], report.PASSED)
		self.assertEqual(states["test_bbs.py::test_bbs_lite_rotation"], report.PASSED)

	def test_bbs_results_do_not_break_relay_table(self):
		lab = self.lab(self.full(("bbs", PASS_BBS)), evidence=("candidate", "chain", "interop", "bbs_sync_pair"))
		(lab.path / "results/bbs_sync_pair/images.json").write_text('{"NodeA": "aa", "NodeB": "bb"}')
		code, out = lab.run()
		self.assertEqual(code, 0)
		self.assertIn("relay traffic", out)
		self.assertNotIn("bbs_sync_pair |", out.split("relay traffic")[1])

	def test_profile_without_relay_cases_has_no_relay_table(self):
		collected = "tests/meshbench/test_esp32s3_mcuboot.py::test_mcuboot_overwrite_preserves_bbs_nvs_lfs\n\n1 test collected\n"
		xml = junit(case("test_esp32s3_mcuboot", "test_mcuboot_overwrite_preserves_bbs_nvs_lfs"))
		code, out = self.lab(xml, collected=collected, evidence=()).run("--check")
		self.assertEqual(code, 0)
		self.assertIn("MeshBench verdict: PASS", out)
		self.assertNotIn("relay traffic", out)

	def test_without_check_failures_still_exit_zero(self):
		code, out = self.lab(self.full(("chain", FAIL_ASSERT))).run()
		self.assertEqual(code, 0)
		self.assertIn("MeshBench verdict: FAIL", out)

	def attempts(self, *outcomes):
		tmp = tempfile.TemporaryDirectory()
		self.addCleanup(tmp.cleanup)
		root = Path(tmp.name)
		collected = "tests/meshbench/test_relay.py::test_relay[chain]\n\n1 test collected\n"
		for number, body in enumerate(outcomes, 1):
			lab = self.lab(junit(body), collected=collected, evidence=("chain",))
			shutil.copytree(lab.path, root / f"meshbench-results-{number}")
		return root

	def repeats(self, root, attempts):
		buf = io.StringIO()
		with contextlib.redirect_stdout(buf):
			code = report.main([str(root), "--check", "--repeats", str(attempts)])
		return code, buf.getvalue()

	def test_repeats_count_passes_and_durations_per_case(self):
		passed = case("test_relay", "test_relay[chain]")
		code, out = self.repeats(self.attempts(passed, passed), 2)
		self.assertEqual(code, 0)
		self.assertIn("| test_relay.py::test_relay[chain] | 2/2 | — | 1 / 1 / 1 |", out)
		code, out = self.repeats(self.attempts(passed, FAIL_ASSERT), 2)
		self.assertEqual(code, 1)
		self.assertIn("| test_relay.py::test_relay[chain] | 1/2 | functional failure: 1 |", out)

	def test_repeats_fail_when_an_attempt_left_no_evidence(self):
		code, out = self.repeats(self.attempts(case("test_relay", "test_relay[chain]")), 2)
		self.assertEqual(code, 1)
		self.assertIn("Attempts with evidence: 1 of 2", out)

	def test_percentile_interpolates_deterministically(self):
		self.assertEqual(report.percentile([1200], 95), 1200)
		self.assertEqual(report.percentile([100, 200, 300, 400], 50), 250)
		self.assertAlmostEqual(report.percentile([100, 200, 300, 400], 95), 385.0)

	def test_r6_compares_previous_and_upstream_sync_and_counts_dups_losses_and_companion(self):
		import json
		collected = "\n".join([
			"tests/meshbench/test_relay.py::test_relay[candidate]",
			"tests/meshbench/test_relay.py::test_relay[previous]",
			"tests/meshbench/test_relay.py::test_relay[upstream_sync]",
			"tests/meshbench/test_relay.py::test_relay[diamond]",
			"tests/meshbench/test_relay.py::test_relay[off]",
			"tests/meshbench/test_relay.py::test_relay[interop]",
		]) + "\n\n6 tests collected\n"
		xml = junit(
			case("test_relay", "test_relay[candidate]"),
			case("test_relay", "test_relay[previous]"),
			case("test_relay", "test_relay[upstream_sync]"),
			case("test_relay", "test_relay[diamond]"),
			case("test_relay", "test_relay[off]"),
			case("test_relay", "test_relay[interop]"),
		)
		lab = self.lab(xml, collected=collected, evidence=("candidate", "previous", "upstream_sync", "diamond", "off", "interop"))
		def write_relay(name, events, uf2_size, timing=None):
			out = lab.path / "results" / name
			(out / "images.json").write_text(json.dumps({"Relay": f"{name}-sha"}))
			(out / "sizes.json").write_text(json.dumps({"Relay": uf2_size}))
			(out / "events.json").write_text(json.dumps(events))
			if timing is not None:
				(out / "timing.json").write_text(json.dumps(timing))
		tx_origin = {"kind": "tx", "from_": "Alice", "to": "", "at_ms": 1000, "message_id": 1, "detail": "116 bytes, 508 ms on air"}
		write_relay("candidate", [
			tx_origin,
			{"kind": "tx", "from_": "Relay", "to": "", "at_ms": 1600, "message_id": 1, "detail": "117 bytes"},
			{"kind": "rx", "from_": "Relay", "to": "Bob", "at_ms": 2100, "message_id": 1, "detail": "ok"},
		], 700000, [{
			"reference_before_advert": {"engine_sent_ms": 1000, "uptime_secs": 10},
			"clock_checks": [{"engine_reply_ms": 11000, "uptime_secs": 15}],
		}])
		write_relay("previous", [
			tx_origin,
			{"kind": "tx", "from_": "Relay", "to": "", "at_ms": 1500, "message_id": 1, "detail": "117 bytes"},
			{"kind": "rx", "from_": "Relay", "to": "Bob", "at_ms": 2000, "message_id": 1, "detail": "ok"},
		], 695000)
		write_relay("upstream_sync", [
			tx_origin,
			{"kind": "tx", "from_": "Relay", "to": "", "at_ms": 1550, "message_id": 1, "detail": "117 bytes"},
			{"kind": "rx", "from_": "Relay", "to": "Bob", "at_ms": 2050, "message_id": 1, "detail": "ok"},
		], 570000)
		write_relay("diamond", [
			tx_origin,
			{"kind": "tx", "from_": "Relay", "to": "", "at_ms": 1500, "message_id": 1, "detail": "117 bytes"},
			{"kind": "tx", "from_": "Relay2", "to": "", "at_ms": 1700, "message_id": 1, "detail": "117 bytes"},
			{"kind": "rx", "from_": "Relay", "to": "Bob", "at_ms": 2000, "message_id": 1, "detail": "ok"},
			{"kind": "rx", "from_": "Relay2", "to": "Bob", "at_ms": 2200, "message_id": 1, "detail": "ok"},
		], 700000)
		write_relay("off", [tx_origin], 700000)
		interop_out = lab.path / "results/interop"
		(interop_out / "images.json").write_text(json.dumps({"Alice": "alice-sha"}))
		(interop_out / "messages.json").write_text(json.dumps([
			{"step": "message", "source": "Alice", "dest": "Bob", "text": "ztc-ping", "engine_ms": 1000, "received_ms": 1700, "ack_ms": 2500},
			{"step": "message", "source": "Bob", "dest": "Alice", "text": "ztc-pong", "engine_ms": 3000, "received_ms": 3600},
		]))
		(lab.path / "memory.json").write_text(json.dumps({
			"repeater": {"flash": 350000, "ram": 108000, "text": 346000, "data": 4000, "bss": 104000, "uf2": 700000},
		}))
		code, out = lab.run("--check")
		self.assertEqual(code, 0)
		self.assertIn("| previous | passed | passed | 1 / 1 | 1100 vs 1000 (+100) | 700000 vs 695000 (+5000) |", out)
		self.assertIn("| upstream_sync | passed | passed | 1 / 1 | 1100 vs 1050 (+50) | 700000 vs 570000 (+130000) |", out)
		self.assertIn("| candidate | 1 | 0 | 0 | 1 | 1100 / 1100 / 1100 | 0.50x |", out)
		self.assertIn("| diamond | 1 | 1 | 0 | 2 | 1000 / 1000 / 1000 |", out)
		self.assertIn("| off | 0 | 0 | 1 | 0 | — |", out)
		self.assertIn("| interop | Alice -> Bob | `ztc-ping` | yes | yes | 700 | 1500 |", out)
		self.assertIn("| interop | Bob -> Alice | `ztc-pong` | yes | no | 600 | — |", out)
		self.assertIn("Firmware memory (RAK4631 ELF vs UF2)", out)
		self.assertIn("| repeater | 350000 | 108000 |", out)

	def test_soak_trend_reports_first_and_second_half_medians(self):
		import json
		collected = "tests/meshbench/test_relay.py::test_relay[soak]\n\n1 test collected\n"
		xml = junit(case("test_relay", "test_relay[soak]"))
		lab = self.lab(xml, collected=collected, evidence=("soak",))
		out = lab.path / "results/soak"
		(out / "images.json").write_text(json.dumps({"Relay": "soak-sha"}))
		for idx, latency in enumerate((1000, 1020, 1040, 1100)):
			name = "events.json" if idx == 0 else f"events-{idx}.json"
			(out / name).write_text(json.dumps([
				{"kind": "tx", "from_": "Alice", "to": "", "at_ms": idx * 10000, "message_id": idx + 1, "detail": "116 bytes, 508 ms on air"},
				{"kind": "tx", "from_": "Relay", "to": "", "at_ms": idx * 10000 + 600, "message_id": idx + 1, "detail": "117 bytes"},
				{"kind": "rx", "from_": "Relay", "to": "Bob", "at_ms": idx * 10000 + latency, "message_id": idx + 1, "detail": "ok"},
			]))
		code, text = lab.run("--check")
		self.assertEqual(code, 0)
		self.assertIn("### Soak latency trend (engine ms)", text)
		self.assertIn("| 4 | 1010 | 1070 | +60 | 1000 / 1100 |", text)


if __name__ == "__main__":
	unittest.main()
