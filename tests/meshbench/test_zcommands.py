"""Opt-in MeshBench coverage for ZephtaCore mt.*/mc.*/zc.* CLI commands."""
from datetime import timedelta
import json
import os
from pathlib import Path
import random
import shutil
import socket
import struct
import sys
import tempfile
import time

import pytest

import radio_profile
from test_relay import expect, verify_flash

# Valid 32-byte AES-256 key (44 base64 chars), matching a real Meshtastic channel PSK.
AES256_KEY = "ypGb3jf/SHBgxCwcb7T2Yw6vZ/0Qga5eQLfNpDhJThY="


def _free_port():
	with socket.socket() as s:
		s.bind(("127.0.0.1", 0))
		return s.getsockname()[1]


def _setup_lab(monkeypatch, tmp_path, out_name):
	lab = Path(os.environ["ZTC_LAB"]).resolve()
	home = tmp_path / "home"
	if sys.platform == "linux":
		bin_dir = lab / "meshbench"
		binary = bin_dir / "meshbench"
		emulator, = bin_dir.glob("renode_*-portable/renode")
		monkeypatch.setenv("XDG_CACHE_HOME", str(home / ".cache"))
		cache = home / ".cache/meshbench"
	else:
		bin_dir = lab / "MeshBench.app/Contents/MacOS"
		binary = bin_dir / "meshbench-bin"
		emulator = bin_dir / "renode"
		cache = home / "Library/Caches/meshbench"
	out = lab / "results" / out_name
	out.mkdir(parents=True, exist_ok=True)
	for old in out.glob("*"):
		old.unlink()
	shutil.copytree(lab / "s140-6.1.1", cache / "softdevice/s140-6.1.1")
	monkeypatch.setenv("HOME", str(home))
	monkeypatch.setenv("RAK_RENODE", str(emulator))
	monkeypatch.setenv("MESHBENCH_RENODE", str(Path(__file__).with_name("renode")))
	monkeypatch.setenv("MESHBENCH_RENODE_SUPPORT", str(lab / "support"))
	return binary, cache / "nodefs", out


def _wait_tcp(port, timeout_s=60):
	deadline = time.monotonic() + timeout_s
	while time.monotonic() < deadline:
		try:
			sock = socket.create_connection(("127.0.0.1", port), timeout=1.0)
			sock.settimeout(0.5)
			return sock
		except OSError:
			time.sleep(0.25)
	pytest.fail(f"timed out connecting to USB CLI socket on port {port}")


def _usb_text_cmd(sock, line, expected, timeout_s=30):
	"""Send a line over raw USB CDC ACM text mode and wait for the full line holding expected."""
	sock.sendall((line + "\r\n").encode("ascii"))
	buf = bytearray()
	deadline = time.monotonic() + timeout_s
	while time.monotonic() < deadline:
		try:
			chunk = sock.recv(1024)
			if chunk:
				buf.extend(chunk)
				text = buf.decode("utf-8", errors="replace")
				pos = text.find(expected)
				if pos >= 0 and "\r\n" in text[pos:]:
					return text
		except socket.timeout:
			continue
	pytest.fail(f"USB text CLI {line!r}: missing {expected!r} in {buf.decode('utf-8', errors='replace')!r}")


def _usb_v3_frame(sock, payload):
	sock.sendall(b"<" + struct.pack("<H", len(payload)) + payload)


def _usb_read_v3_reply(sock, frame_type, timeout_s=30):
	buf = bytearray()
	deadline = time.monotonic() + timeout_s
	while time.monotonic() < deadline:
		try:
			chunk = sock.recv(1024)
			if chunk:
				buf.extend(chunk)
		except socket.timeout:
			pass
		pos = 0
		while True:
			idx = buf.find(b">", pos)
			if idx < 0 or idx + 3 > len(buf):
				break
			length = struct.unpack_from("<H", buf, idx + 1)[0]
			end = idx + 3 + length
			if end > len(buf):
				break
			payload = bytes(buf[idx + 3:end])
			if payload and payload[0] == frame_type:
				return payload
			pos = end
	pytest.fail(f"USB V3: missing reply frame 0x{frame_type:02x} in {bytes(buf)!r}")


@pytest.mark.skipif("ZTC_LAB" not in os.environ or "ZTC_COMPANION" not in os.environ,
	reason="requires prepared MeshBench lab and companion UF2")
def test_companion_usb_cli_and_channels(monkeypatch, tmp_path):
	"""Verify companion USB text CLI, AES-256 mt.channel.add persistence, and binary-session silence."""
	from meshbench import Board, Workbench

	binary, nodes, out = _setup_lab(monkeypatch, tmp_path, "zcommands_companion")
	image = Path(os.environ["ZTC_COMPANION"]).resolve()
	port = _free_port()
	monkeypatch.setenv("ZTC_ZEPHYR_NODES", "Alice")
	monkeypatch.setenv("ZTC_USB_CLI_NODES", f"Alice={port}")
	transcript = []

	def cmd(sock, line, expected):
		reply = _usb_text_cmd(sock, line, expected)
		transcript.append({"cmd": line, "expected": expected, "reply": reply})
		return reply

	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sockdir, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary), socket=f"{sockdir}/mb.sock", stderr=log) as wb:
				wb.project.new()
				peer = wb.nodes.place("Alice", board=Board.RAK_4631, lat=56.19, lon=-3.18)
				build = wb.firmware.import_(str(image), "repeater", board=Board.RAK_4631,
					label="companion-usb-cli", dialect="none")
				peer.set_firmware(build, apply=False)
				radio_profile.apply_engine(wb, 1, out)
				wb.sim.start(firmware_wait=timedelta(minutes=3))
				verify_flash(nodes / "Alice", image)
				def ready(after):
					# The boot banner precedes CLI callback registration. NodeInfo runs on the main loop.
					deadline = time.monotonic() + 120
					while not any(e.kind == "tx" and e.from_ == "Alice" and e.at_ms > after
							and e.detail.startswith("88 bytes,") for e in wb.events.recent(200)):
						if time.monotonic() >= deadline:
							pytest.fail("Missing companion startup NodeInfo")
						time.sleep(0.25)

				ready(0)

				with _wait_tcp(port) as usb:
					banner = cmd(usb, "zc.info", "> fw ")
					assert "=== ZephCore Companion ===" in banner
					cmd(usb, "zc.stats", "> mc: rx ")
					cmd(usb, "help mt", "> mt:")
					cmd(usb, "help zc", "> zc:")

					# Companion Meshtastic channel lifecycle including AES-256 PSK.
					cmd(usb, "mt.channel", "-> > ")
					cmd(usb, f"mt.channel.add Naiokos {AES256_KEY}", "-> OK")
					assert "Naiokos=key" in cmd(usb, "mt.channel", "Naiokos=key")
					cmd(usb, "mt.channel.add naiokos AQ==", "Error: a channel with that name already exists")
					cmd(usb, "mt.channel.add BadKey AAEC", "Error: key is 1, 16 or 32 bytes in base64")
					cmd(usb, f"channel.add NoPrefix {AES256_KEY}", "Unknown command")

					# Core companion zcmd coverage.
					for line, expected in [
						("mt.enable", "-> > "),
						("mt.role", "-> > "),
						("mt.relay", "-> > "),
						("mt.relay.opaque", "-> > "),
						("mt.hops", "-> > "),
						("mt.zerohop", "-> > "),
						("mt.zerohop.add 12345678", "-> OK"),
						("mt.zerohop.remove 12345678", "-> OK"),
						("mt.zerohop.clear", "-> OK"),
						("mt.nodeinfo.interval", "-> > "),
						("mt.stats", "-> > "),
						("mt.neighbors", "-> "),
						("mt.trace", "-> "),
						("mt.ping", "-> "),
						("mt.ping.enable", "-> > "),
						("mt.ping.trigger", "-> > "),
						("mc.neighbors", "-> "),
						("mc.ping", "-> "),
						("mc.ping.enable", "-> > "),
						("mc.ping.trigger", "-> > "),
						("zc.ping.snr", "-> > "),
						("zc.ping.rssi", "-> > "),
						("zc.ping.ignore.direct", "-> > "),
						("zc.ping.ignore.remote", "-> > "),
						("zc.autoshutdown", "-> "),
					]:
						cmd(usb, line, expected)

					# Reboot to verify AES-256 channel persisted in prefs.json.
					reboot_at = wb.sim.state().now_ms
					log_path = nodes / "Alice" / "console.log"
					offset = len(log_path.read_text(errors="replace"))
					cmd(usb, "reboot", "OK - rebooting")
					expect(log_path, "*** Booting Zephyr", offset)
					ready(reboot_at)

					# Start a fresh session in binary mode. Text sessions stay text until reboot.
					for line, fragment in (("mt.channel", b"Naiokos=key"), ("mt.channel.remove Naiokos", b"OK"),
							("mt.channel", b"> ")):
						_usb_v3_frame(usb, b"B" + line.encode())
						reply = _usb_read_v3_reply(usb, 0x1D)
						assert fragment in reply, reply
						transcript.append({"cmd": line, "reply": reply[1:].decode()})
					assert b"Naiokos" not in reply

					# Once a V3 binary frame starts a session, printable CLI text is ignored until DTR drop/reboot.
					_usb_v3_frame(usb, bytes([0x42]) + b"zc.info")
					reply = _usb_read_v3_reply(usb, 0x1D)
					assert b"> fw " in reply
					usb.sendall(b"zc.info\r\n")
					silence = bytearray()
					deadline = time.monotonic() + 2.0
					while time.monotonic() < deadline:
						try:
							chunk = usb.recv(256)
							if chunk:
								silence.extend(chunk)
						except socket.timeout:
							continue
					assert silence == b"", f"expected text CLI silence in binary session, got {bytes(silence)!r}"
				wb.events.dump(str(out / "events-all.jsonl"))
	finally:
		(out / "commands.json").write_text(json.dumps(transcript, indent=2))
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")


@pytest.mark.skipif("ZTC_LAB" not in os.environ or "ZTC_COMPANION" not in os.environ,
	reason="requires prepared MeshBench lab and companion UF2")
@pytest.mark.parametrize("region", ["erased_settings", "foreign_settings"])
def test_companion_ble(region, monkeypatch, tmp_path):
	"""The companion advertises over Bluetooth, also when another firmware left its code in the settings region."""
	from meshbench import Board, Workbench

	binary, nodes, out = _setup_lab(monkeypatch, tmp_path, f"companion_ble_{region}")
	image = Path(os.environ["ZTC_COMPANION"]).resolve()
	channels = out / "ble-channels.txt"
	monkeypatch.setenv("ZTC_ZEPHYR_NODES", "Alice")
	monkeypatch.delenv("ZTC_USB_CLI_NODES", raising=False)
	monkeypatch.setenv("ZTC_BLE_LOG", f"Alice={channels}")
	if region == "foreign_settings":
		foreign = out / "foreign.bin"
		foreign.write_bytes(random.Random(1).randbytes(0x4000))
		monkeypatch.setenv("ZTC_FOREIGN_SETTINGS", f"Alice={foreign}")
	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sockdir, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary), socket=f"{sockdir}/mb.sock", stderr=log) as wb:
				wb.project.new()
				peer = wb.nodes.place("Alice", board=Board.RAK_4631, lat=56.19, lon=-3.18)
				peer.set_firmware(wb.firmware.import_(str(image), "repeater", board=Board.RAK_4631,
					label="companion-ble", dialect="none"), apply=False)
				radio_profile.apply_engine(wb, 1, out)
				wb.sim.start(firmware_wait=timedelta(minutes=3))
				verify_flash(nodes / "Alice", image)
				# The startup NodeInfo shows that the main loop runs, after bt_enable().
				def seen():
					return set(channels.read_text().split()) if channels.exists() else set()

				def booted():
					return any(e.kind == "tx" and e.from_ == "Alice" and e.detail.startswith("88 bytes,")
						for e in wb.events.recent(200))

				deadline = time.monotonic() + 120
				while not (booted() and {"2", "26", "80"} <= seen()):
					if time.monotonic() >= deadline:
						pytest.fail(f"booted={booted()}, Bluetooth advertising channels used: {sorted(seen())}")
					time.sleep(0.25)
	finally:
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")


@pytest.mark.skipif("ZTC_LAB" not in os.environ or "ZTC_UF2" not in os.environ,
	reason="requires prepared MeshBench lab and repeater UF2")
def test_repeater_zcommands(monkeypatch, tmp_path):
	"""Verify repeater mt.*, mc.*, and zc.* CLI commands over serial console."""
	from meshbench import Board, Workbench

	binary, nodes, out = _setup_lab(monkeypatch, tmp_path, "zcommands_repeater")
	image = Path(os.environ["ZTC_UF2"]).resolve()
	monkeypatch.setenv("ZTC_ZEPHYR_NODES", "Relay")
	monkeypatch.delenv("ZTC_USB_CLI_NODES", raising=False)
	transcript = []

	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sockdir, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary), socket=f"{sockdir}/mb.sock", stderr=log) as wb:
				wb.project.new()
				relay = wb.nodes.place("Relay", board=Board.RAK_4631, lat=56.19, lon=-3.17)
				build = wb.firmware.import_(str(image), "repeater", board=Board.RAK_4631,
					label="zcommands-repeater", dialect="none")
				relay.set_firmware(build, apply=False)
				radio_profile.apply_engine(wb, 1, out)
				wb.sim.start(firmware_wait=timedelta(minutes=3))
				verify_flash(nodes / "Relay", image)
				relay_log = nodes / "Relay" / "console.log"
				expect(relay_log, "=== ZephCore Repeater ===")

				def cmd(line, expected):
					start = len(relay_log.read_text(errors="replace"))
					relay.console.send(line)
					reply = expect(relay_log, expected, start)
					transcript.append({"cmd": line, "expected": expected, "reply": reply})
					return reply

				cmd(radio_profile.tempradio(), "OK - temp params")
				for line, expected in [
					("help", "Commands:"),
					("help mt", "> mt:"),
					("help mc", "> mc:"),
					("help zc", "> zc:"),
					("zc.info", "> fw "),
					("zc.stats", "> mc: rx "),
					("zc.rescue", "-> "),
					("zc.tx.stalls", "-> "),
					("zc.ping.snr", "-> > "),
					("zc.ping.rssi", "-> > "),
					("zc.ping.ignore.direct", "-> > "),
					("zc.ping.ignore.remote", "-> > "),
					("zc.autoshutdown", "-> "),
					("mt.enable", "-> > "),
					("mt.role", "-> > "),
					("mt.relay", "-> > "),
					("mt.relay.opaque", "-> > "),
					("mt.hops", "-> > "),
					("mt.zerohop", "-> > "),
					("mt.zerohop.add 12345678", "-> OK"),
					("mt.zerohop.remove 12345678", "-> OK"),
					("mt.zerohop.clear", "-> OK"),
					("mt.nodeinfo.interval", "-> > "),
					("mt.telemetry", "-> > "),
					("mt.channel", "-> > "),
					(f"mt.channel ZtcMesh {AES256_KEY}", "-> OK"),
					("mt.channel", "ZtcMesh (custom key)"),
					("mt.channel.add Nope AQ==", "Error: not available here"),
					("mt.stats", "-> > "),
					("mt.neighbors", "-> "),
					("mt.trace", "-> "),
					("mt.ping", "-> "),
					("mt.ping.enable", "-> > "),
					("mt.ping.trigger", "-> > "),
					("mt.hopstats", "-> "),
					("mt.relays", "-> "),
					("mt.fw.drop", "-> "),
					("mt.fw.gap", "-> > "),
					("mt.fw.rate", "-> > "),
					("mt.fw.stats", "-> "),
					("mc.neighbors", "-> "),
					("mc.regions", "-> "),
					("mc.ping", "-> "),
					("mc.ping.enable", "-> > "),
					("mc.ping.trigger", "-> > "),
					("mc.hopstats", "-> "),
					("mc.relays", "-> "),
					("mc.fw.drop", "-> "),
					("mc.fw.gap", "-> > "),
					("mc.fw.rate", "-> > "),
					("mc.fw.stats", "-> "),
				]:
					cmd(line, expected)
				wb.events.dump(str(out / "events-all.jsonl"))
	finally:
		(out / "commands.json").write_text(json.dumps(transcript, indent=2))
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")
