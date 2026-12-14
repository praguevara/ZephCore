"""Opt-in, real RAK4631 images under MeshBench 0.5.0."""
from dataclasses import asdict
from datetime import timedelta
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import time

import pytest


def verify_flash(node, image):
	uf2 = image.read_bytes()
	flash = (node / "flash_00026000.bin").read_bytes()
	assert len(uf2) == 2 * len(flash) > 0
	for i in range(0, len(uf2), 512):
		addr, size = struct.unpack_from("<II", uf2, i + 12)
		assert (addr, size) == (0x26000 + i // 2, 256)
		assert uf2[i + 32:i + 288] == flash[i // 2:i // 2 + size]


def expect(log, text, start=0):
	deadline = time.monotonic() + 120
	while time.monotonic() < deadline:
		if log.exists():
			output = log.read_text(errors="replace")[start:]
			if text in output:
				return output
		time.sleep(0.25)
	pytest.fail(f"{log}: missing {text!r}")


def check_route(events, case):
	# The pinned Alice advert is 116 bytes. Background traffic can also originate here.
	origin, = [e for e in events if e.kind == "tx" and e.from_ == "Alice"
		and e.detail.startswith("116 bytes,")]
	group = [e for e in events if e.message_id == origin.message_id]
	rx = [e for e in group if e.kind == "rx" and e.to == "Relay" and e.from_ == "Alice"]
	tx = [e for e in group if e.kind == "tx" and e.from_ == "Relay"]
	bob = [e for e in group if e.kind == "rx" and e.to == "Bob"]
	assert len(rx) == int(case != "isolated")
	if rx:
		assert rx[0].packet_id == origin.packet_id
	if case in ("off", "isolated"):
		assert not tx and not bob
		return
	assert len(tx) == len(bob) == 1
	if case == "chain":
		hop, = [e for e in group if e.kind == "rx" and e.to == "Relay2" and e.from_ == "Relay"]
		last, = [e for e in group if e.kind == "tx" and e.from_ == "Relay2"]
		assert origin.at_ms < rx[0].at_ms <= tx[0].at_ms < hop.at_ms <= last.at_ms < bob[0].at_ms
		assert hop.packet_id == tx[0].packet_id
		assert bob[0].from_ == "Relay2" and bob[0].packet_id == last.packet_id
		assert len({origin.packet_id, hop.packet_id, last.packet_id}) == 3
		return origin.message_id
	assert bob[0].from_ == "Relay"
	assert bob[0].packet_id == tx[0].packet_id != origin.packet_id
	assert origin.at_ms < rx[0].at_ms <= tx[0].at_ms < bob[0].at_ms
	return origin.message_id


needs_usb = pytest.mark.skipif("ZTC_COMPANION" not in os.environ, reason="requires companion UF2")


@pytest.mark.skipif("ZTC_LAB" not in os.environ, reason="requires prepared MeshBench lab")
@pytest.mark.parametrize("case", ["candidate", "repeat", "off", "isolated", "official", "stable", "upstream", "chain",
	pytest.param("companion", marks=needs_usb), pytest.param("interop", marks=needs_usb),
	pytest.param("soak", marks=pytest.mark.skipif(os.getenv("ZTC_SOAK") != "true", reason="extended run"))])
def test_relay(case, monkeypatch, tmp_path):
	from meshbench import Workbench

	lab = Path(os.environ["ZTC_LAB"]).resolve()
	usb = case in ("companion", "interop")
	candidate = Path(os.environ["ZTC_COMPANION" if usb else "ZTC_UF2"]).resolve()
	if case in ("stable", "upstream"):
		candidate = lab / f"{case}.uf2"
	official = lab / "official.uf2"
	zephyr = case not in ("official", "isolated")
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
	out = lab / "results" / case
	out.mkdir(parents=True, exist_ok=True)
	for pattern in ("events*.json", "usb.json", "*-console.log", "*-emulator.log"):
		for old in out.glob(pattern):
			old.unlink()
	nodes = cache / "nodefs"
	shutil.copytree(lab / "s140-6.1.1", cache / "softdevice/s140-6.1.1")
	monkeypatch.setenv("HOME", str(home))
	monkeypatch.setenv("RAK_RENODE", str(emulator))
	renode = Path(__file__).with_name("renode") if zephyr else emulator
	monkeypatch.setenv("MESHBENCH_RENODE", str(renode))
	monkeypatch.setenv("MESHBENCH_RENODE_SUPPORT", str(lab / "support" if zephyr else bin_dir / "renode-support"))
	images = {"Alice": official, "Bob": official, "Relay": candidate if zephyr else official}
	if case == "chain":
		images["Relay2"] = candidate
	if usb:
		images = {"Alice": candidate, "Bob": candidate if case == "companion" else lab / "peer.uf2"}
	monkeypatch.setenv("ZTC_ZEPHYR_NODES", ",".join(n for n, image in images.items() if image == candidate))
	(out / "images.json").write_text(json.dumps({
		name: hashlib.sha256(path.read_bytes()).hexdigest() for name, path in images.items()
	}, indent=2))
	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sock, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary),
					socket=f"{sock}/mb.sock", stderr=log) as wb:
				if usb:
					run_companions(wb, nodes, images, out)
				else:
					run_mesh(wb, nodes, images, case, zephyr, out)
	finally:
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")


def run_mesh(wb, nodes, images, case, zephyr, out):
	from meshbench import Board

	wb.project.new()
	peers = {}
	locations = {"Alice": -3.18, "Bob": -3.16, "Relay": -3.17}
	if case == "chain":
		locations["Relay2"] = -3.165
	for name, lon in locations.items():
		peers[name] = wb.nodes.place(name, board=Board.RAK_4631, lat=56.19, lon=lon)
	official = wb.firmware.import_(str(images["Alice"]), "repeater", board=Board.RAK_4631,
		label="official", dialect="none")
	for name, peer in peers.items():
		build = official
		if name.startswith("Relay") and zephyr:
			build = wb.firmware.import_(str(images[name]), "repeater", board=Board.RAK_4631,
				label=case + name, dialect="none")
		peer.set_firmware(build, apply=False)
	links = [("Alice", "Bob", 200), ("Alice", "Relay", 200 if case == "isolated" else 95),
		("Bob", "Relay", 200 if case == "chain" else 95)]
	if case == "chain":
		links.extend([("Alice", "Relay2", 200), ("Relay", "Relay2", 95), ("Relay2", "Bob", 95)])
	for a, b, loss in links:
		wb.call("link.pin", {"a": a, "b": b, "loss_db": loss})
	wb.sim.start(firmware_wait=timedelta(minutes=3))
	for name, image in images.items():
		verify_flash(nodes / name, image)
		banner = "=== ZephCore Repeater ===" if name.startswith("Relay") and zephyr else "Repeater ID:"
		expect(nodes / name / "console.log", banner)

	def command(name, line, reply):
		log = nodes / name / "console.log"
		start = len(log.read_text(errors="replace"))
		peers[name].console.send(line)
		return expect(log, reply, start)

	def firmware_uptime(name):
		response = command(name, "stats-core", '"uptime_secs"')
		return json.loads(response[response.index("{"):].splitlines()[0])["uptime_secs"]

	# Provision after each board has booted. The automatic script can precede USB readiness.
	for name in peers:
		if not name.startswith("Relay") or not zephyr:
			command(name, f"set name {name}", "-> OK")
			command(name, "time 1788220800", "OK - clock set")
	if zephyr:
		for name in peers:
			if name.startswith("Relay"):
				command(name, "tempradio 869.618,62.5,8,5,10", "OK - temp params")
		if case == "off":
			command("Relay", "set repeat off", "repeat is now OFF")
			command("Relay", "get repeat", "-> > off")
	else:
		for line in ("set repeat on", "region allowf *", "region save"):
			command("Relay", line, "-> OK")
	for name in ("Alice", "Bob"):
		command(name, "get radio", "62.5,8,5")
	rounds = 10 if case == "soak" else 1
	seen = set()
	for index in range(rounds):
		relay_uptime = firmware_uptime("Relay") if case == "official" else None
		start = wb.sim.state().now_ms
		command("Alice", "advert", "OK - Advert sent")
		# Include late duplicates in each observation window.
		end = timedelta(milliseconds=wb.sim.state().now_ms, seconds=35)
		wb.sim.wait_until(end, timeout=timedelta(minutes=4))
		if case == "official":
			# Free-running Renode stretches Arduino firmware timers behind engine time.
			# Bound the window by Relay's own clock so the 0-2.91 s random delay + 1.16 s TX complete.
			deadline = time.monotonic() + 240
			while firmware_uptime("Relay") - relay_uptime < 6:
				if time.monotonic() >= deadline:
					pytest.fail("Relay firmware clock did not advance 6 s during observation")
				step = timedelta(milliseconds=wb.sim.state().now_ms, seconds=10)
				wb.sim.wait_until(step, timeout=timedelta(minutes=2))
		events = [e for e in wb.events.recent(200) if e.at_ms >= start]
		path = out / ("events.json" if not index else f"events-{index}.json")
		path.write_text(json.dumps([asdict(e) for e in events], indent=2))
		if index == rounds - 1:
			replies = {name: command(name, "stats-packets", '"flood_rx"') for name in peers if name != "Alice"}
		message = check_route(events, case)
		assert message not in seen
		seen.add(message)
	for name, response in replies.items():
		stats = json.loads(response[response.index("{"):].splitlines()[0])
		received = case != "isolated" and (name == "Relay" or case != "off")
		assert (stats["flood_rx"] > 0) == received
		if name.startswith("Relay"):
			if case == "soak":
				assert stats["flood_tx"] >= rounds
			else:
				assert stats["flood_tx"] == int(case not in ("off", "isolated"))


def run_companions(wb, nodes, images, out):
	from meshbench import Board, Kind, Role

	wb.project.new()
	for name, lon in (("Alice", -3.18), ("Bob", -3.17)):
		build = wb.firmware.import_(str(images[name]), Role.COMPANION_RADIO_USB,
			board=Board.RAK_4631, label=name + "-usb", dialect="none")
		peer = wb.nodes.place(name, kind=Kind.COMPANION, board=Board.RAK_4631, lat=56.19, lon=lon)
		peer.set_firmware(build, apply=False)
	wb.call("link.pin", {"a": "Alice", "b": "Bob", "loss_db": 95})
	wb.sim.start(firmware_wait=timedelta(minutes=3))
	for name, image in images.items():
		verify_flash(nodes / name, image)
		if image == images["Alice"]:
			expect(nodes / name / "console.log", "[RNG] === end")
	for name in images:
		wb.call("companion.connect", {"node": name})

	def wait_state(name, matches):
		deadline = time.monotonic() + 120
		while time.monotonic() < deadline:
			info = wb.call("companion.state", {"node": name})
			if matches(info):
				return info
			time.sleep(0.25)
		pytest.fail(f"{name} unexpected USB state: {info}")

	def transcript(name, fragment):
		wait_state(name, lambda info: any(fragment in line for line in info["recent"] or []))

	names = {}
	for name in images:
		info = wait_state(name, lambda s: s.get("name") and s.get("freq_khz") == 869618
			and (s["recent"] or []).count("frame 0") >= 3
			and (images[name] == images["Alice"] or s["name"] == name))
		names[name] = info["name"]
	assert names["Alice"] != names["Bob"]
	directions = (("Alice", "Bob", "ztc-ping"), ("Bob", "Alice", "ztc-pong"))
	try:
		if images["Alice"] != images["Bob"]:
			for source, dest, _ in directions:
				wb.call("companion.advert", {"node": source, "flood": False})
				transcript(dest, "frame 128")
			for source, dest, _ in directions:
				wb.call("companion.refresh", {"node": source})
				transcript(source, f"contact: {names[dest]}")
			# Start the ACK exchange after Alice's autonomous startup broadcast leaves the air.
			def broadcast_complete():
				events = wb.events.recent(200)
				packets = {e.packet_id for e in events if e.kind == "tx" and e.from_ == "Alice"
					and e.detail.startswith("88 bytes,")}
				return any(e.packet_id in packets and e.kind == "rx" and e.to == "Bob" for e in events)

			deadline = time.monotonic() + 120
			while not broadcast_complete():
				if time.monotonic() >= deadline:
					pytest.fail("Missing startup broadcast from Alice to Bob")
				time.sleep(0.25)
			for source, dest, text in directions:
				wb.call("console.cli", {"node": source, "command": f"msg {names[dest]} {text}"})
				transcript(dest, f"message: {text}")
				wait_state(source, lambda s: any(f"delivered to {names[dest]} after " in line
					and line.endswith(f"ms: {text}") for line in s["recent"]))
		else:
			for source, dest, text in directions:
				wb.call("companion.send", {"node": source, "channel": 0, "text": text})
				expect(nodes / dest / "console.log", f"{names[source]}: {text}")
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(200)], indent=2))
		(out / "usb.json").write_text(json.dumps({
			name: wb.call("companion.state", {"node": name}) for name in images
		}, indent=2))
