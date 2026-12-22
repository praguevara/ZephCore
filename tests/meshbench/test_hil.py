"""Opt-in hardware-in-the-loop (HIL) smoke tests over real USB/UART serial ports.

Disabled unless ZTC_HIL_PORT_A is set (and ZTC_HIL_PORT_B for two-node RF checks).
Wait until the bench hardware matches docs/zephtacore/HIL_BENCH.md before enabling.
"""
import json
import os
import time

import pytest

from test_relay import extract_json_object


needs_hil = pytest.mark.skipif(
	"ZTC_HIL_PORT_A" not in os.environ,
	reason="requires physical bench hardware (ZTC_HIL_PORT_A)",
)
needs_hil_pair = pytest.mark.skipif(
	"ZTC_HIL_PORT_A" not in os.environ or "ZTC_HIL_PORT_B" not in os.environ,
	reason="requires two physical nodes (ZTC_HIL_PORT_A and ZTC_HIL_PORT_B)",
)


def _send_cli(port, command, expect_substr, timeout_s=5.0):
	port.reset_input_buffer()
	port.write((command.strip() + "\n").encode("utf-8"))
	deadline = time.monotonic() + timeout_s
	buf = ""
	while time.monotonic() < deadline:
		chunk = port.read(port.in_waiting or 1).decode("utf-8", errors="replace")
		if chunk:
			buf += chunk
			if expect_substr in buf:
				return buf
	pytest.fail(f"{command!r} missing {expect_substr!r} in serial output: {buf!r}")


def _stats_packets(port, timeout_s=5.0):
	port.reset_input_buffer()
	port.write(b"stats-packets\n")
	deadline = time.monotonic() + timeout_s
	buf = ""
	while time.monotonic() < deadline:
		chunk = port.read(port.in_waiting or 1).decode("utf-8", errors="replace")
		if chunk:
			buf += chunk
			data = extract_json_object(buf, '"flood_rx"')
			if data is not None:
				return data
	pytest.fail(f"Could not parse complete stats-packets JSON from: {buf!r}")


@needs_hil
def test_hil_cli_smoke():
	serial = pytest.importorskip("serial")
	baud = int(os.environ.get("ZTC_HIL_BAUD", "115200"))
	with serial.Serial(os.environ["ZTC_HIL_PORT_A"], baud, timeout=0.25) as dev:
		_send_cli(dev, "ver", "Build:")
		_send_cli(dev, "stats-core", '"uptime_secs"')


@needs_hil_pair
def test_hil_rf_advert():
	serial = pytest.importorskip("serial")
	baud = int(os.environ.get("ZTC_HIL_BAUD", "115200"))
	tempradio = os.environ.get("ZTC_HIL_TEMPRADIO", "869.618,62.5,8,5,10")
	with (
		serial.Serial(os.environ["ZTC_HIL_PORT_A"], baud, timeout=0.25) as node_a,
		serial.Serial(os.environ["ZTC_HIL_PORT_B"], baud, timeout=0.25) as node_b,
	):
		for dev in (node_a, node_b):
			_send_cli(dev, f"tempradio {tempradio}", "OK - temp params")
		time.sleep(2.5)  # tempradio schedules set_radio_at = futureMillis(2000)
		before = _stats_packets(node_b)
		_send_cli(node_a, "advert", "OK - Advert sent")
		deadline = time.monotonic() + 10.0
		while time.monotonic() < deadline:
			after = _stats_packets(node_b)
			if after["flood_rx"] > before["flood_rx"]:
				return
			time.sleep(0.5)
		pytest.fail(f"Node B flood_rx did not increment (before={before}, after={after})")
