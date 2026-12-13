"""Opt-in, three real RAK4631 images under MeshBench 0.5.0."""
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
	origin, = [e for e in events if e.kind == "tx" and e.from_ == "Alice"]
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
	assert bob[0].from_ == "Relay"
	assert bob[0].packet_id == tx[0].packet_id != origin.packet_id
	assert origin.at_ms < rx[0].at_ms <= tx[0].at_ms < bob[0].at_ms


@pytest.mark.skipif("ZTC_LAB" not in os.environ, reason="requires prepared MeshBench lab")
@pytest.mark.parametrize("case", ["candidate", "repeat", "off", "isolated", "official"])
def test_relay(case, monkeypatch, tmp_path):
	from meshbench import Workbench

	lab = Path(os.environ["ZTC_LAB"]).resolve()
	candidate = Path(os.environ["ZTC_UF2"]).resolve()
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
	(out / "events.json").unlink(missing_ok=True)
	nodes = cache / "nodefs"
	shutil.copytree(lab / "s140-6.1.1", cache / "softdevice/s140-6.1.1")
	monkeypatch.setenv("HOME", str(home))
	monkeypatch.setenv("RAK_RENODE", str(emulator))
	renode = Path(__file__).with_name("renode") if zephyr else emulator
	monkeypatch.setenv("MESHBENCH_RENODE", str(renode))
	monkeypatch.setenv("MESHBENCH_RENODE_SUPPORT", str(lab / "support" if zephyr else bin_dir / "renode-support"))
	images = {"Alice": official, "Bob": official, "Relay": candidate if zephyr else official}
	(out / "images.json").write_text(json.dumps({
		name: hashlib.sha256(path.read_bytes()).hexdigest() for name, path in images.items()
	}, indent=2))
	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sock, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary),
					socket=f"{sock}/mb.sock", stderr=log) as wb:
				run_mesh(wb, nodes, images, case, zephyr, out)
	finally:
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")


def run_mesh(wb, nodes, images, case, zephyr, out):
	from meshbench import Board

	wb.project.new()
	peers = {}
	for name, lon in (("Alice", -3.18), ("Bob", -3.16), ("Relay", -3.17)):
		peers[name] = wb.nodes.place(name, board=Board.RAK_4631, lat=56.19, lon=lon)
	official = wb.firmware.import_(str(images["Alice"]), "repeater", board=Board.RAK_4631,
		label="official", dialect="none")
	for name, peer in peers.items():
		build = official
		if name == "Relay" and zephyr:
			build = wb.firmware.import_(str(images[name]), "repeater", board=Board.RAK_4631,
				label="candidate", dialect="none")
		peer.set_firmware(build, apply=False)
	for a, b, loss in (("Alice", "Bob", 200), ("Alice", "Relay", 200 if case == "isolated" else 95),
			("Bob", "Relay", 95)):
		wb.call("link.pin", {"a": a, "b": b, "loss_db": loss})
	wb.sim.start(firmware_wait=timedelta(minutes=3))
	for name, image in images.items():
		verify_flash(nodes / name, image)
		banner = "=== ZephCore Repeater ===" if name == "Relay" and zephyr else "Repeater ID:"
		expect(nodes / name / "console.log", banner)

	def command(name, line, reply):
		log = nodes / name / "console.log"
		start = len(log.read_text(errors="replace"))
		peers[name].console.send(line)
		return expect(log, reply, start)

	# Provision after each board has booted. The automatic script can precede USB readiness.
	for name in peers:
		if name != "Relay" or not zephyr:
			command(name, f"set name {name}", "-> OK")
			command(name, "time 1788220800", "OK - clock set")
	if zephyr:
		command("Relay", "tempradio 869.618,62.5,8,5,10", "OK - temp params")
		if case == "off":
			command("Relay", "set repeat off", "repeat is now OFF")
			command("Relay", "get repeat", "-> > off")
	else:
		for line in ("set repeat on", "region allowf *", "region save"):
			command("Relay", line, "-> OK")
	for name in ("Alice", "Bob"):
		command(name, "get radio", "62.5,8,5")
	command("Alice", "advert", "OK - Advert sent")
	# Observe a full interval even on success to catch late duplicate deliveries.
	end = timedelta(milliseconds=wb.sim.state().now_ms, seconds=35)
	wb.sim.wait_until(end, timeout=timedelta(minutes=4))
	events = wb.events.recent(200)
	(out / "events.json").write_text(json.dumps([asdict(e) for e in events], indent=2))
	check_route(events, case)
	for name in ("Relay", "Bob"):
		response = command(name, "stats-packets", '"flood_rx"')
		stats = json.loads(response[response.index("{"):].splitlines()[0])
		received = case != "isolated" and (name == "Relay" or case != "off")
		assert (stats["flood_rx"] > 0) == received
		if name == "Relay":
			assert stats["flood_tx"] == int(case not in ("off", "isolated"))
