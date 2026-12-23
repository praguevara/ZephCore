"""Opt-in, real RAK4631 BBS and multi-node sync suites under MeshBench 0.5.0."""
from dataclasses import asdict
from datetime import timedelta
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import time

import pytest

import radio_profile
from test_relay import confirmation


def verify_flash(node, image):
	uf2 = image.read_bytes()
	flash = (node / "flash_00026000.bin").read_bytes()
	assert len(uf2) == 2 * len(flash) > 0
	for i in range(0, len(uf2), 512):
		addr, size = struct.unpack_from("<II", uf2, i + 12)
		assert (addr, size) == (0x26000 + i // 2, 256)
		assert uf2[i + 32:i + 288] == flash[i // 2:i // 2 + size]


def expect(log, text, start=0, timeout_s=120):
	deadline = time.monotonic() + timeout_s
	while time.monotonic() < deadline:
		if log.exists():
			output = log.read_text(errors="replace")[start:]
			idx = output.find(text)
			if idx >= 0 and "\n" in output[idx:]:
				return output
		time.sleep(0.25)
	pytest.fail(f"{log}: missing {text!r}")


def _setup_env(case, monkeypatch, tmp_path, images):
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
	out = lab / "results" / case
	out.mkdir(parents=True, exist_ok=True)
	for pattern in ("events*.json", "radio.json", "usb.json", "sizes.json", "*-console.log", "*-emulator.log"):
		for old in out.glob(pattern):
			old.unlink()
	nodes = cache / "nodefs"
	shutil.copytree(lab / "s140-6.1.1", cache / "softdevice/s140-6.1.1")
	monkeypatch.setenv("HOME", str(home))
	monkeypatch.setenv("RAK_RENODE", str(emulator))
	monkeypatch.setenv("MESHBENCH_RENODE", str(Path(__file__).with_name("renode")))
	monkeypatch.setenv("MESHBENCH_RENODE_SUPPORT", str(lab / "support"))
	monkeypatch.setenv("ZTC_ZEPHYR_NODES", ",".join(images.keys()))
	monkeypatch.setenv("ZTC_OFFICIAL_COMPANIONS", "")
	(out / "images.json").write_text(json.dumps({
		name: hashlib.sha256(path.read_bytes()).hexdigest() for name, path in images.items()
	}, indent=2))
	(out / "sizes.json").write_text(json.dumps({
		name: path.stat().st_size for name, path in images.items()
	}, indent=2))
	return binary, nodes, out


def _command(peers, nodes, name, line, reply, timeout_s=120):
	log = nodes / name / "console.log"
	start = len(log.read_text(errors="replace"))
	peers[name].console.send(line)
	return expect(log, reply, start, timeout_s=timeout_s)


def _post_count(peers, nodes, name):
	log = nodes / name / "console.log"
	start = len(log.read_text(errors="replace"))
	peers[name].console.send("mc.bbs.stats")
	deadline = time.monotonic() + 120
	while time.monotonic() < deadline:
		if log.exists():
			output = log.read_text(errors="replace")[start:]
			m = re.search(r"\bp=(\d+)\s+m=", output)
			if m:
				return int(m.group(1))
		time.sleep(0.25)
	pytest.fail(f"{log}: missing mc.bbs.stats p=<N> m=")


def _sim_advance(wb, seconds):
	wb.sim.wait_until(
		timedelta(milliseconds=wb.sim.state().now_ms, seconds=seconds),
		timeout=timedelta(seconds=max(180, int(seconds * 2))),
	)


# BBS sync waits 1000 x airtime between frames (RepeaterBbsSync.cpp AIRTIME_SCALE), about 5 minutes on
# a mesh preset. A convergence then outlasts Renode's 512 s RTC1 wrap, so those cases run on FAST.
# companions: name -> (node, image), started with the repeaters and left unconnected.
def _boot_zephyr_repeaters(wb, nodes, peers, images, links, out, radio=radio_profile.PRESET, companions=None):
	from meshbench import Board, Role

	companions = companions or {}
	radio_profile.apply_engine(wb, len(peers) + len(companions), out, radio)
	for name, (node, image) in companions.items():
		node.set_firmware(wb.firmware.import_(str(image), Role.COMPANION_RADIO_USB,
			board=Board.RAK_4631, label=f"bbs-{name}", dialect="none"), apply=False)
	builds = {}
	for name, image in images.items():
		key = str(image)
		if key not in builds:
			builds[key] = wb.firmware.import_(key, "repeater", board=Board.RAK_4631,
				label=f"bbs-{name}", dialect="none")
		peers[name].set_firmware(builds[key], apply=False)
	for a, b, loss in links:
		wb.call("link.pin", {"a": a, "b": b, "loss_db": loss})
	wb.sim.start(firmware_wait=timedelta(minutes=3))
	for name, image in images.items():
		verify_flash(nodes / name, image)
		expect(nodes / name / "console.log", "=== ZephCore Repeater ===")
	for name, (_, image) in companions.items():
		verify_flash(nodes / name, image)
		expect(nodes / name / "console.log", "*** Booting Zephyr")
	if wb.sim.state().now_ms < 52000:
		wb.sim.wait_until(timedelta(seconds=52), timeout=timedelta(minutes=2))
	for name in peers:
		_command(peers, nodes, name, radio_profile.tempradio(radio), "OK - temp params")
	_sim_advance(wb, 3)


def _parse_sync_key(output):
	for line in reversed(output.splitlines()):
		m = re.search(r"\b([0-9a-fA-F]{64})\b", line)
		if m:
			return m.group(1)
	pytest.fail(f"Could not parse 64-hex sync key from: {output!r}")


def _parse_board_add(output):
	m_id = re.search(r"\b([0-9a-fA-F]{32})\b", output)
	m_num = re.search(r"board #(\d+)", output)
	if not m_id or not m_num:
		pytest.fail(f"Could not parse board number/shared ID from: {output!r}")
	return m_num.group(1), m_id.group(1)


def _poll_until(wb, check_fn, step_s=15, max_sim_s=480, desc="condition"):
	elapsed = 0
	while elapsed < max_sim_s:
		if check_fn():
			return elapsed
		if wb is not None:
			_sim_advance(wb, step_s)
		else:
			time.sleep(0.5)
		elapsed += step_s
	pytest.fail(f"Timed out after {max_sim_s}s waiting for {desc}")


def _run_lifecycle_isolation(wb, nodes, out, bbs_image):
	from meshbench import Board

	wb.project.new()
	peers = {
		"Alice": wb.nodes.place("Alice", board=Board.RAK_4631, lat=56.19, lon=-3.18),
		"Relay": wb.nodes.place("Relay", board=Board.RAK_4631, lat=56.19, lon=-3.17),
		"Bob": wb.nodes.place("Bob", board=Board.RAK_4631, lat=56.19, lon=-3.16),
	}
	images = {name: bbs_image for name in peers}
	links = [("Alice", "Bob", 200), ("Alice", "Relay", 95), ("Relay", "Bob", 95)]
	_boot_zephyr_repeaters(wb, nodes, peers, images, links, out)

	try:
		_command(peers, nodes, "Relay", "set name BbsIso", "-> OK")
		_command(peers, nodes, "Relay", "mc.bbs.status", "cfg=0 state=off")
		_enable_bbs(peers, nodes, "Relay")
		_command(peers, nodes, "Relay", "mc.bbs.post 1 Persist one", "OK - post")
		_command(peers, nodes, "Relay", "mc.bbs.post 1 Persist two", "OK - post")
		_command(peers, nodes, "Relay", "mc.bbs.boards", "1:General(2)")

		relay_log = nodes / "Relay" / "console.log"
		reboot_pos = len(relay_log.read_text(errors="replace"))
		peers["Relay"].console.send("reboot")
		_sim_advance(wb, 6)
		expect(relay_log, "=== ZephCore Repeater ===", reboot_pos)
		if wb.sim.state().now_ms < reboot_pos + 52000:
			_sim_advance(wb, 52)

		_command(peers, nodes, "Relay", radio_profile.tempradio(), "OK - temp params")
		_sim_advance(wb, 3)
		_command(peers, nodes, "Relay", "mc.bbs.status", "cfg=1 state=online")
		_command(peers, nodes, "Relay", "mc.bbs.boards", "1:General(2)")
		_command(peers, nodes, "Relay", "mc.bbs.enable off", "OK - bbs OFF")
		_command(peers, nodes, "Relay", "mc.bbs.repair", "repair")
		_poll_until(None, lambda: (
			lambda st: "repaired" in st and "err=0" in st
		)(_command(peers, nodes, "Relay", "mc.bbs.status", "-> ")),
			step_s=1, max_sim_s=30, desc="Relay BBS repair complete")
		_command(peers, nodes, "Relay", "mc.bbs.reset confirm", "reset")
		_poll_until(wb, lambda: "state=reset-ok" in _command(peers, nodes, "Relay", "mc.bbs.status", "cfg=0"),
			step_s=2, max_sim_s=30, desc="Relay BBS reset-ok")
		_command(peers, nodes, "Relay", "get name", "> BbsIso")

		# Repeater forwarding must remain operational with BBS reset/off.
		t_adv = wb.sim.state().now_ms
		_command(peers, nodes, "Alice", "advert", "OK - Advert sent")
		_poll_until(wb, lambda: any(
			e.at_ms >= t_adv and e.kind == "rx" and e.to == "Bob" and e.from_ == "Relay"
			for e in wb.events.recent(200)
		), step_s=2, max_sim_s=30, desc="Bob RX relayed advert from Alice via Relay")
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(200)], indent=2))


# The shortest interval the CLI takes. A round starts at most SYNC_START_S after enabling, and the next one
# at most SYNC_WINDOW_S after the last ended (helpers/bbs/BbsSync.h). One round takes up to SYNC_ROUND_S here.
SYNC_INTERVAL_MIN = 15
SYNC_START_S = 300
SYNC_WINDOW_S = SYNC_INTERVAL_MIN * 66
SYNC_ROUND_S = 400


def _enable_sync(peers, nodes, name):
	_command(peers, nodes, name, f"mc.bbs.sync.interval {SYNC_INTERVAL_MIN}", f"OK - interval={SYNC_INTERVAL_MIN} min")
	_command(peers, nodes, name, "mc.bbs.sync.enable on", "OK - sync on")


def _enable_bbs(peers, nodes, name):
	log = nodes / name / "console.log"
	start = len(log.read_text(errors="replace"))
	peers[name].console.send("mc.bbs.enable on")
	out = expect(log, "-> ", start)
	if "mount-failed" in out:
		_command(peers, nodes, name, "mc.bbs.reset confirm", "reset")
		_poll_until(None, lambda: "state=reset-ok" in _command(peers, nodes, name, "mc.bbs.status", "cfg=0"),
			step_s=1, max_sim_s=30, desc=f"{name} BBS initial reset-ok")
		_command(peers, nodes, name, "mc.bbs.enable on", "OK - bbs ON")
	else:
		assert "OK - bbs ON" in out, f"{name} unexpected enable output: {out!r}"
	_command(peers, nodes, name, "mc.bbs.status", "state=online")
	return _parse_sync_key(_command(peers, nodes, name, "mc.bbs.sync.key", "-> "))


def _run_sync_pair(wb, nodes, out, bbs_image, test_reset_rejoin=False):
	from meshbench import Board

	wb.project.new()
	peers = {
		"NodeA": wb.nodes.place("NodeA", board=Board.RAK_4631, lat=56.19, lon=-3.18),
		"NodeB": wb.nodes.place("NodeB", board=Board.RAK_4631, lat=56.19, lon=-3.16),
	}
	images = {name: bbs_image for name in peers}
	_boot_zephyr_repeaters(wb, nodes, peers, images, [("NodeA", "NodeB", 95)], out, radio_profile.FAST)

	try:
		key_a = _enable_bbs(peers, nodes, "NodeA")
		key_b = _enable_bbs(peers, nodes, "NodeB")
		bid_a, shared_id = _parse_board_add(_command(peers, nodes, "NodeA", "mc.bbs.sync.board.add MeshLab", "OK - board"))
		bid_b, _ = _parse_board_add(_command(peers, nodes, "NodeB", f"mc.bbs.sync.board.join {shared_id} MeshLab", "OK - board"))

		_command(peers, nodes, "NodeA", f"mc.bbs.sync.peer.add {bid_a} {key_b}", "OK - peer added")
		_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.add {bid_b} {key_a}", "OK - peer added")
		if not test_reset_rejoin:
			# Publish both posts before enabling sync, so both directions converge in the first round.
			_command(peers, nodes, "NodeA", "mc.bbs.post " + bid_a + " From A1", "OK - post")
			_command(peers, nodes, "NodeB", f"mc.bbs.post {bid_b} From B2", "OK - post")
			_enable_sync(peers, nodes, "NodeA")
			_enable_sync(peers, nodes, "NodeB")

			_sim_advance(wb, 240)
			_poll_until(wb, lambda: _post_count(peers, nodes, "NodeB") == 2,
				step_s=45, max_sim_s=SYNC_START_S + SYNC_ROUND_S, desc="NodeB converges to 2 posts")
			_poll_until(wb, lambda: _post_count(peers, nodes, "NodeA") == 2,
				step_s=45, max_sim_s=SYNC_ROUND_S, desc="NodeA converges to 2 posts")
			_command(peers, nodes, "NodeA", "mc.bbs.sync.status", "error=-")
			_command(peers, nodes, "NodeB", "mc.bbs.sync.status", "error=-")
			return

		_enable_sync(peers, nodes, "NodeA")
		_enable_sync(peers, nodes, "NodeB")
		_command(peers, nodes, "NodeA", "mc.bbs.post " + bid_a + " From A1", "OK - post")

		_sim_advance(wb, 240)
		_poll_until(wb, lambda: _post_count(peers, nodes, "NodeB") == 1,
			step_s=60, max_sim_s=SYNC_START_S + SYNC_ROUND_S, desc="NodeB receives post 1 from NodeA")
		_command(peers, nodes, "NodeB", "mc.bbs.sync.status", "error=-")

		_command(peers, nodes, "NodeB", f"mc.bbs.post {bid_b} From B2", "OK - post")
		_sim_advance(wb, 300)
		_poll_until(wb, lambda: _post_count(peers, nodes, "NodeA") == 2,
			step_s=60, max_sim_s=SYNC_WINDOW_S + SYNC_ROUND_S, desc="NodeA converges to 2 posts")

		if test_reset_rejoin:
			_command(peers, nodes, "NodeB", "mc.bbs.reset confirm", "reset")
			_poll_until(None, lambda: "state=reset-ok" in _command(peers, nodes, "NodeB", "mc.bbs.status", "cfg=0"),
				step_s=1, max_sim_s=30, desc="NodeB BBS reset-ok")
			key_b2 = _enable_bbs(peers, nodes, "NodeB")
			assert key_b2 == key_b
			new_bid_b, _ = _parse_board_add(_command(peers, nodes, "NodeB", f"mc.bbs.sync.board.join {shared_id} MeshLab", "OK - board"))
			_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.add {new_bid_b} {key_a}", "OK - peer added")
			_enable_sync(peers, nodes, "NodeB")

			_sim_advance(wb, 300)
			_poll_until(wb, lambda: _post_count(peers, nodes, "NodeB") == 2,
				step_s=60, max_sim_s=SYNC_START_S + SYNC_ROUND_S, desc="NodeB recovers 2 posts after reset (R06)")

			_command(peers, nodes, "NodeB", f"mc.bbs.post {new_bid_b} Post after reset", "OK - post")
			_sim_advance(wb, 300)
			_poll_until(wb, lambda: _post_count(peers, nodes, "NodeA") == 3,
				step_s=60, max_sim_s=2 * SYNC_WINDOW_S + SYNC_ROUND_S, desc="NodeA receives 3rd post after NodeB reset (R06)")
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(400)], indent=2))


def _companion_state(wb, name, matches):
	deadline = time.monotonic() + 120
	info = {}
	while time.monotonic() < deadline:
		info = wb.call("companion.state", {"node": name})
		if matches(info):
			return info
		time.sleep(0.25)
	pytest.fail(f"{name} unexpected USB state: {info}")


def _connect_companion(wb, name):
	wb.call("companion.connect", {"node": name})
	_companion_state(wb, name, lambda s: s.get("name") and s.get("freq_khz") == 869618
		and (s["recent"] or []).count("frame 0") >= 3)


def _run_sync_chain_3nodes(wb, nodes, out, bbs_image, companion_image):
	from meshbench import Board, Kind

	wb.project.new()
	peers = {
		"NodeA": wb.nodes.place("NodeA", board=Board.RAK_4631, lat=56.19, lon=-3.18),
		"NodeB": wb.nodes.place("NodeB", board=Board.RAK_4631, lat=56.19, lon=-3.17),
		"NodeC": wb.nodes.place("NodeC", board=Board.RAK_4631, lat=56.19, lon=-3.16),
	}
	images = {name: bbs_image for name in peers}
	alice = wb.nodes.place("Alice", kind=Kind.COMPANION, board=Board.RAK_4631, lat=56.19, lon=-3.19)
	links = [("NodeA", "NodeB", 95), ("NodeB", "NodeC", 95), ("NodeA", "NodeC", 200),
		("Alice", "NodeA", 95), ("Alice", "NodeB", 200), ("Alice", "NodeC", 200)]
	_boot_zephyr_repeaters(wb, nodes, peers, images, links, out, radio_profile.FAST,
		companions={"Alice": (alice, companion_image)})

	late = {}

	def alice_sends(text):
		console = nodes / "Alice" / "console.log"
		mark = console.stat().st_size
		wb.call("console.cli", {"node": "Alice", "command": f"msg {keys['NodeA']} {text}"})

		record = {}
		_companion_state(wb, "Alice", confirmation(console, mark, text, record))
		if "late_ack" in record:
			late[text] = record["late_ack"]

	try:
		keys = {name: _enable_bbs(peers, nodes, name) for name in peers}
		# Alice, a chat client in range of NodeA only, and the BBS of NodeA learn each other.
		_connect_companion(wb, "Alice")
		wb.call("companion.raw", {"node": "Alice", "bytes": [7, 1]})
		_command(peers, nodes, "NodeA", "mc.bbs.advert", "OK")
		_sim_advance(wb, 4)
		wb.call("companion.refresh", {"node": "Alice"})
		_companion_state(wb, "Alice", lambda s: any("contact: " in line for line in s["recent"] or []))

		bid_a, shared_id = _parse_board_add(_command(peers, nodes, "NodeA", "mc.bbs.sync.board.add ChainNet", "OK - board"))
		bid_b, _ = _parse_board_add(_command(peers, nodes, "NodeB", f"mc.bbs.sync.board.join {shared_id} ChainNet", "OK - board"))
		bid_c, _ = _parse_board_add(_command(peers, nodes, "NodeC", f"mc.bbs.sync.board.join {shared_id} ChainNet", "OK - board"))

		_command(peers, nodes, "NodeA", f"mc.bbs.sync.peer.add {bid_a} {keys['NodeB']}", "OK - peer added")
		_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.add {bid_b} {keys['NodeA']}", "OK - peer added")
		_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.add {bid_b} {keys['NodeC']}", "OK - peer added")
		_command(peers, nodes, "NodeC", f"mc.bbs.sync.peer.add {bid_c} {keys['NodeB']}", "OK - peer added")

		_enable_sync(peers, nodes, "NodeA")
		_enable_sync(peers, nodes, "NodeB")
		# Pause sync on C while Alice posts on A, and C posts.
		alice_sends(f"/post {bid_a} From Alice")
		assert _post_count(peers, nodes, "NodeA") == 1
		_command(peers, nodes, "NodeC", f"mc.bbs.post {bid_c} From C", "OK - post")
		_enable_sync(peers, nodes, "NodeC")

		_poll_until(wb, lambda: (
			_post_count(peers, nodes, "NodeA") == 2
			and _post_count(peers, nodes, "NodeB") == 2
			and _post_count(peers, nodes, "NodeC") == 2
		), step_s=60, max_sim_s=3 * SYNC_WINDOW_S, desc="all 3 chain nodes converge to 2 posts")

		# Only the author withdraws a post everywhere; the sysop's mc.bbs.del hides it on one BBS.
		alice_sends(f"/del {bid_a} 1")
		assert _post_count(peers, nodes, "NodeA") == 1
		_poll_until(wb, lambda: (
			_post_count(peers, nodes, "NodeB") == 1
			and _post_count(peers, nodes, "NodeC") == 1
		), step_s=60, max_sim_s=3 * SYNC_WINDOW_S, desc="withdrawal propagates from A through B to C")
	finally:
		if late:
			(out / "late-acks.json").write_text(json.dumps(late, indent=2))
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(400)], indent=2))
		(out / "usb.json").write_text(json.dumps({"Alice": wb.call("companion.state", {"node": "Alice"})}, indent=2))


def _run_sync_route_recovery(wb, nodes, out, bbs_image):
	from meshbench import Board

	wb.project.new()
	peers = {
		"NodeA": wb.nodes.place("NodeA", board=Board.RAK_4631, lat=56.19, lon=-3.18),
		"Relay1": wb.nodes.place("Relay1", board=Board.RAK_4631, lat=56.19, lon=-3.17),
		"Relay2": wb.nodes.place("Relay2", board=Board.RAK_4631, lat=56.20, lon=-3.17),
		"NodeB": wb.nodes.place("NodeB", board=Board.RAK_4631, lat=56.19, lon=-3.16),
	}
	images = {name: bbs_image for name in peers}
	links = [
		("NodeA", "NodeB", 200),
		("NodeA", "Relay1", 95), ("Relay1", "NodeB", 95),
		("NodeA", "Relay2", 95), ("Relay2", "NodeB", 95),
		("Relay1", "Relay2", 200),
	]
	_boot_zephyr_repeaters(wb, nodes, peers, images, links, out, radio_profile.FAST)
	_command(peers, nodes, "Relay2", "set repeat off", "OK - repeat is now OFF")

	try:
		key_a = _enable_bbs(peers, nodes, "NodeA")
		key_b = _enable_bbs(peers, nodes, "NodeB")
		bid_a, shared_id = _parse_board_add(_command(peers, nodes, "NodeA", "mc.bbs.sync.board.add Diamond", "OK - board"))
		bid_b, _ = _parse_board_add(_command(peers, nodes, "NodeB", f"mc.bbs.sync.board.join {shared_id} Diamond", "OK - board"))
		_command(peers, nodes, "NodeA", f"mc.bbs.sync.peer.add {bid_a} {key_b}", "OK - peer added")
		_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.add {bid_b} {key_a}", "OK - peer added")
		_enable_sync(peers, nodes, "NodeA")
		_enable_sync(peers, nodes, "NodeB")

		_command(peers, nodes, "NodeA", f"mc.bbs.post {bid_a} Via Relay1", "OK - post")
		_poll_until(wb, lambda: _post_count(peers, nodes, "NodeB") == 1,
			step_s=60, max_sim_s=SYNC_START_S + SYNC_ROUND_S, desc="NodeB receives post 1 via Relay1")

		# Cut Relay1 and bring up Relay2, then post again from A. link.pin would rebuild
		# the engine and stop every node's firmware.
		_command(peers, nodes, "Relay1", "set repeat off", "OK - repeat is now OFF")
		_command(peers, nodes, "Relay2", "set repeat on", "OK - repeat is now ON")
		_command(peers, nodes, "NodeA", f"mc.bbs.post {bid_a} Via Relay2", "OK - post")

		_poll_until(wb, lambda: _post_count(peers, nodes, "NodeB") == 2,
			step_s=60, max_sim_s=3 * SYNC_WINDOW_S, desc="NodeB recovers route via Relay2 and receives post 2")
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(400)], indent=2))


def _run_sync_peer_revoke(wb, nodes, out, bbs_image):
	from meshbench import Board

	wb.project.new()
	peers = {
		"NodeA": wb.nodes.place("NodeA", board=Board.RAK_4631, lat=56.19, lon=-3.18),
		"NodeB": wb.nodes.place("NodeB", board=Board.RAK_4631, lat=56.19, lon=-3.17),
		"NodeC": wb.nodes.place("NodeC", board=Board.RAK_4631, lat=56.19, lon=-3.16),
	}
	images = {name: bbs_image for name in peers}
	links = [("NodeA", "NodeB", 95), ("NodeB", "NodeC", 95), ("NodeA", "NodeC", 200)]
	_boot_zephyr_repeaters(wb, nodes, peers, images, links, out, radio_profile.FAST)

	try:
		keys = {name: _enable_bbs(peers, nodes, name) for name in peers}
		bid_a, shared_id = _parse_board_add(_command(peers, nodes, "NodeA", "mc.bbs.sync.board.add RevokeNet", "OK - board"))
		bid_b, _ = _parse_board_add(_command(peers, nodes, "NodeB", f"mc.bbs.sync.board.join {shared_id} RevokeNet", "OK - board"))
		bid_c, _ = _parse_board_add(_command(peers, nodes, "NodeC", f"mc.bbs.sync.board.join {shared_id} RevokeNet", "OK - board"))

		_command(peers, nodes, "NodeA", f"mc.bbs.sync.peer.add {bid_a} {keys['NodeB']}", "OK - peer added")
		_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.add {bid_b} {keys['NodeA']}", "OK - peer added")
		_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.add {bid_b} {keys['NodeC']}", "OK - peer added")
		_command(peers, nodes, "NodeC", f"mc.bbs.sync.peer.add {bid_c} {keys['NodeB']}", "OK - peer added")
		for name in peers:
			_enable_sync(peers, nodes, name)

		_command(peers, nodes, "NodeA", f"mc.bbs.post {bid_a} Before revoke", "OK - post")
		_poll_until(wb, lambda: (
			_post_count(peers, nodes, "NodeB") == 1
			and _post_count(peers, nodes, "NodeC") == 1
		), step_s=60, max_sim_s=3 * SYNC_WINDOW_S, desc="all 3 nodes converge to 1 post before revoke")

		_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.remove {bid_b} {keys['NodeC']}", "OK")
		_command(peers, nodes, "NodeA", f"mc.bbs.post {bid_a} After revoke", "OK - post")
		_poll_until(wb, lambda: _post_count(peers, nodes, "NodeB") == 2,
			step_s=60, max_sim_s=SYNC_WINDOW_S + SYNC_ROUND_S, desc="NodeB converges to 2 posts after revoking NodeC")

		# Advance simulated time past one sync window and verify NodeC stays at 1 post.
		_sim_advance(wb, SYNC_WINDOW_S + SYNC_ROUND_S)
		assert _post_count(peers, nodes, "NodeC") == 1
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(400)], indent=2))


def _run_sync_window_32(wb, nodes, out, bbs_image):
	from meshbench import Board

	wb.project.new()
	peers = {
		"NodeA": wb.nodes.place("NodeA", board=Board.RAK_4631, lat=56.19, lon=-3.18),
		"NodeB": wb.nodes.place("NodeB", board=Board.RAK_4631, lat=56.19, lon=-3.16),
	}
	images = {name: bbs_image for name in peers}
	_boot_zephyr_repeaters(wb, nodes, peers, images, [("NodeA", "NodeB", 95)], out, radio_profile.FAST)

	try:
		key_a = _enable_bbs(peers, nodes, "NodeA")
		key_b = _enable_bbs(peers, nodes, "NodeB")
		bid_a, shared_id = _parse_board_add(_command(peers, nodes, "NodeA", "mc.bbs.sync.board.add Win32", "OK - board"))
		bid_b, _ = _parse_board_add(_command(peers, nodes, "NodeB", f"mc.bbs.sync.board.join {shared_id} Win32", "OK - board"))

		for i in range(1, 35):
			_command(peers, nodes, "NodeA", f"mc.bbs.post {bid_a} W{i:02d}", "OK - post")

		_command(peers, nodes, "NodeA", f"mc.bbs.sync.peer.add {bid_a} {key_b}", "OK - peer added")
		_command(peers, nodes, "NodeB", f"mc.bbs.sync.peer.add {bid_b} {key_a}", "OK - peer added")
		_enable_sync(peers, nodes, "NodeA")
		_enable_sync(peers, nodes, "NodeB")

		_poll_until(wb, lambda: _post_count(peers, nodes, "NodeB") == 32,
			step_s=60, max_sim_s=6600, desc="NodeB syncs 32-post window from NodeA")
		_command(peers, nodes, "NodeB", "mc.bbs.sync.status", "error=-")
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(400)], indent=2))


def _run_sync_mesh_4bbs(wb, nodes, out, bbs_image):
	from meshbench import Board

	wb.project.new()
	peers = {
		"NodeA": wb.nodes.place("NodeA", board=Board.RAK_4631, lat=56.19, lon=-3.18),
		"NodeB": wb.nodes.place("NodeB", board=Board.RAK_4631, lat=56.19, lon=-3.17),
		"NodeC": wb.nodes.place("NodeC", board=Board.RAK_4631, lat=56.20, lon=-3.17),
		"NodeD": wb.nodes.place("NodeD", board=Board.RAK_4631, lat=56.20, lon=-3.18),
	}
	images = {name: bbs_image for name in peers}
	links = [
		("NodeA", "NodeB", 95), ("NodeB", "NodeC", 95),
		("NodeC", "NodeD", 95), ("NodeD", "NodeA", 95),
		("NodeA", "NodeC", 200), ("NodeB", "NodeD", 200),
	]
	_boot_zephyr_repeaters(wb, nodes, peers, images, links, out, radio_profile.FAST)

	try:
		keys = {name: _enable_bbs(peers, nodes, name) for name in peers}
		bid_a, shared_id = _parse_board_add(_command(peers, nodes, "NodeA", "mc.bbs.sync.board.add Ring4", "OK - board"))
		bids = {"NodeA": bid_a}
		for name in ("NodeB", "NodeC", "NodeD"):
			bids[name], _ = _parse_board_add(_command(peers, nodes, name, f"mc.bbs.sync.board.join {shared_id} Ring4", "OK - board"))

		edges = [("NodeA", "NodeB"), ("NodeB", "NodeC"), ("NodeC", "NodeD"), ("NodeD", "NodeA")]
		for u, v in edges:
			_command(peers, nodes, u, f"mc.bbs.sync.peer.add {bids[u]} {keys[v]}", "OK - peer added")
			_command(peers, nodes, v, f"mc.bbs.sync.peer.add {bids[v]} {keys[u]}", "OK - peer added")
		for name in peers:
			_enable_sync(peers, nodes, name)

		_command(peers, nodes, "NodeA", f"mc.bbs.post {bids['NodeA']} Ring A", "OK - post")
		_command(peers, nodes, "NodeD", f"mc.bbs.post {bids['NodeD']} Ring D", "OK - post")

		_poll_until(wb, lambda: all(
			_post_count(peers, nodes, n) == 2
			for n in peers
		), step_s=60, max_sim_s=3 * SYNC_WINDOW_S, desc="all 4 ring nodes converge to 2 posts")
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(400)], indent=2))


def _run_private_no_public_leak(wb, nodes, out, bbs_image):
	from meshbench import Board

	wb.project.new()
	peers = {
		"BbsPriv": wb.nodes.place("BbsPriv", board=Board.RAK_4631, lat=56.19, lon=-3.18),
		"Observer": wb.nodes.place("Observer", board=Board.RAK_4631, lat=56.19, lon=-3.17),
	}
	images = {name: bbs_image for name in peers}
	_boot_zephyr_repeaters(wb, nodes, peers, images, [("BbsPriv", "Observer", 95)], out)

	try:
		_enable_bbs(peers, nodes, "BbsPriv")
		_command(peers, nodes, "BbsPriv", "mc.bbs.access private", "private")
		t0 = wb.sim.state().now_ms
		_command(peers, nodes, "BbsPriv", "mc.bbs.post 1 Secret private note", "OK - post")
		_sim_advance(wb, 30)
		obs_log = nodes / "Observer" / "console.log"
		assert "Secret private note" not in obs_log.read_text(errors="replace")
		leaked = [
			e for e in wb.events.recent(200)
			if e.at_ms >= t0 and e.kind == "tx" and e.from_ == "BbsPriv" and "Public" in e.detail
		]
		assert not leaked, f"Unexpected Public emission on private BBS: {leaked}"
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(200)], indent=2))


def _run_companion_dm(wb, nodes, out, bbs_image, companion_image):
	from meshbench import Board, Kind, Role

	wb.project.new()
	comp_build = wb.firmware.import_(str(companion_image), Role.COMPANION_RADIO_USB,
		board=Board.RAK_4631, label="bbs-comp-alice", dialect="none")
	alice = wb.nodes.place("Alice", kind=Kind.COMPANION, board=Board.RAK_4631, lat=56.19, lon=-3.18)
	alice.set_firmware(comp_build, apply=False)
	bbs = wb.nodes.place("BbsNode", board=Board.RAK_4631, lat=56.19, lon=-3.17)
	bbs_build = wb.firmware.import_(str(bbs_image), "repeater", board=Board.RAK_4631,
		label="bbs-node", dialect="none")
	bbs.set_firmware(bbs_build, apply=False)
	radio_profile.apply_engine(wb, 2, out)
	wb.call("link.pin", {"a": "Alice", "b": "BbsNode", "loss_db": 95})
	wb.sim.start(firmware_wait=timedelta(minutes=3))
	verify_flash(nodes / "Alice", companion_image)
	verify_flash(nodes / "BbsNode", bbs_image)
	expect(nodes / "Alice" / "console.log", "*** Booting Zephyr")
	expect(nodes / "BbsNode" / "console.log", "=== ZephCore Repeater ===")
	_sim_advance(wb, 3)
	if wb.sim.state().now_ms < 52000:
		wb.sim.wait_until(timedelta(seconds=52), timeout=timedelta(minutes=2))

	peers = {"BbsNode": bbs}
	_command(peers, nodes, "BbsNode", radio_profile.tempradio(), "OK - temp params")
	_command(peers, nodes, "BbsNode", "set name BbsLab", "-> OK")
	_enable_bbs(peers, nodes, "BbsNode")
	_sim_advance(wb, 3)

	try:
		_connect_companion(wb, "Alice")
		wb.call("companion.raw", {"node": "Alice", "bytes": [7, 1]})
		_command(peers, nodes, "BbsNode", "mc.bbs.advert", "OK")
		_sim_advance(wb, 4)
		wb.call("companion.refresh", {"node": "Alice"})
		_companion_state(wb, "Alice", lambda s: any("contact: " in line for line in s["recent"] or []))
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(200)], indent=2))
		(out / "usb.json").write_text(json.dumps({"Alice": wb.call("companion.state", {"node": "Alice"})}, indent=2))


needs_bbs_lite = pytest.mark.skipif(
	"ZTC_LAB" not in os.environ or "ZTC_BBS_LITE_UF2" not in os.environ,
	reason="requires prepared MeshBench lab (ZTC_LAB) and BBS-Lite RAK4631 UF2 (ZTC_BBS_LITE_UF2)",
)


def _run_bbs_lite_rotation(wb, nodes, out, lite_image):
	from meshbench import Board

	wb.project.new()
	peers = {"LiteNode": wb.nodes.place("LiteNode", board=Board.RAK_4631, lat=56.19, lon=-3.18)}
	_boot_zephyr_repeaters(wb, nodes, peers, {"LiteNode": lite_image}, [], out)

	try:
		st0 = _command(peers, nodes, "LiteNode", "mc.bbs.status", "-> ")
		assert "lite /bbs cfg=0 state=off" in st0

		logp = nodes / "LiteNode" / "console.log"
		start = len(logp.read_text(errors="replace"))
		peers["LiteNode"].console.send("mc.bbs.enable on")
		assert "mount-failed" in expect(logp, "-> ", start)

		_command(peers, nodes, "LiteNode", "mc.bbs.reset confirm", "reset")
		_poll_until(None, lambda: "state=reset-ok" in _command(peers, nodes, "LiteNode", "mc.bbs.status", "cfg=0"),
			step_s=1, max_sim_s=30, desc="LiteNode initial reset-ok")
		_command(peers, nodes, "LiteNode", "mc.bbs.enable on", "OK - bbs ON")
		_command(peers, nodes, "LiteNode", "mc.bbs.status", "state=online")
		assert "unknown command" in _command(peers, nodes, "LiteNode", "mc.bbs.sync.key", "-> ")

		for idx in range(1, 141):
			_command(peers, nodes, "LiteNode", f"mc.bbs.post 1 R{idx:03d}", "OK - post")

		assert "1:General(134)" in _command(peers, nodes, "LiteNode", "mc.bbs.boards", "-> ")
		assert "p=134 " in _command(peers, nodes, "LiteNode", "mc.bbs.stats", "-> ")

		reboot_pos = len(logp.read_text(errors="replace"))
		peers["LiteNode"].console.send("reboot")
		_sim_advance(wb, 6)
		expect(logp, "=== ZephCore Repeater ===", reboot_pos)
		_sim_advance(wb, 48)
		_command(peers, nodes, "LiteNode", "mc.bbs.status", "state=online")
		_command(peers, nodes, "LiteNode", "mc.bbs.boards", "1:General(134)")

		_command(peers, nodes, "LiteNode", "mc.bbs.enable off", "OK - bbs OFF")
		_command(peers, nodes, "LiteNode", "mc.bbs.repair", "repair")
		_poll_until(None, lambda: (
			lambda st: "repaired" in st and "err=0" in st and "checked=134" in st and "fixed=0" in st
		)(_command(peers, nodes, "LiteNode", "mc.bbs.status", "-> ")),
			step_s=1, max_sim_s=30, desc="LiteNode repair complete")

		_command(peers, nodes, "LiteNode", "mc.bbs.reset confirm", "reset")
		_poll_until(wb, lambda: "state=reset-ok" in _command(peers, nodes, "LiteNode", "mc.bbs.status", "cfg=0"),
			step_s=2, max_sim_s=30, desc="LiteNode final reset-ok")
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(200)], indent=2))


needs_bbs = pytest.mark.skipif(
	"ZTC_LAB" not in os.environ or "ZTC_BBS_UF2" not in os.environ,
	reason="requires prepared MeshBench lab (ZTC_LAB) and BBS-enabled RAK4631 UF2 (ZTC_BBS_UF2)",
)
needs_companion = pytest.mark.skipif("ZTC_COMPANION" not in os.environ, reason="requires ZTC_COMPANION")


@needs_bbs
@pytest.mark.parametrize("case", [
	"bbs_lifecycle_isolation",
	"bbs_sync_pair",
	"bbs_sync_reset_rejoin",
	pytest.param("bbs_sync_chain_3nodes", marks=needs_companion),
	"bbs_sync_route_recovery",
	"bbs_sync_peer_revoke",
	"bbs_sync_window_32",
	"bbs_sync_mesh_4bbs",
	"bbs_private_no_public_leak",
	pytest.param("bbs_companion_dm", marks=needs_companion),
])
def test_bbs(case, monkeypatch, tmp_path):
	from meshbench import Workbench

	bbs_image = Path(os.environ["ZTC_BBS_UF2"]).resolve()
	if case == "bbs_lifecycle_isolation":
		images = {"Alice": bbs_image, "Relay": bbs_image, "Bob": bbs_image}
	elif case in ("bbs_sync_pair", "bbs_sync_reset_rejoin", "bbs_sync_window_32"):
		images = {"NodeA": bbs_image, "NodeB": bbs_image}
	elif case == "bbs_sync_chain_3nodes":
		comp_image = Path(os.environ["ZTC_COMPANION"]).resolve()
		images = {"NodeA": bbs_image, "NodeB": bbs_image, "NodeC": bbs_image, "Alice": comp_image}
	elif case == "bbs_sync_peer_revoke":
		images = {"NodeA": bbs_image, "NodeB": bbs_image, "NodeC": bbs_image}
	elif case == "bbs_sync_route_recovery":
		images = {"NodeA": bbs_image, "Relay1": bbs_image, "Relay2": bbs_image, "NodeB": bbs_image}
	elif case == "bbs_sync_mesh_4bbs":
		images = {"NodeA": bbs_image, "NodeB": bbs_image, "NodeC": bbs_image, "NodeD": bbs_image}
	elif case == "bbs_private_no_public_leak":
		images = {"BbsPriv": bbs_image, "Observer": bbs_image}
	elif case == "bbs_companion_dm":
		comp_image = Path(os.environ["ZTC_COMPANION"]).resolve()
		images = {"Alice": comp_image, "BbsNode": bbs_image}
	else:
		pytest.fail(f"Unknown case: {case}")

	binary, nodes, out = _setup_env(case, monkeypatch, tmp_path, images)
	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sock, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary), socket=f"{sock}/mb.sock", stderr=log) as wb:
				if case == "bbs_lifecycle_isolation":
					_run_lifecycle_isolation(wb, nodes, out, bbs_image)
				elif case == "bbs_sync_pair":
					_run_sync_pair(wb, nodes, out, bbs_image, test_reset_rejoin=False)
				elif case == "bbs_sync_reset_rejoin":
					_run_sync_pair(wb, nodes, out, bbs_image, test_reset_rejoin=True)
				elif case == "bbs_sync_chain_3nodes":
					_run_sync_chain_3nodes(wb, nodes, out, bbs_image, comp_image)
				elif case == "bbs_sync_route_recovery":
					_run_sync_route_recovery(wb, nodes, out, bbs_image)
				elif case == "bbs_sync_peer_revoke":
					_run_sync_peer_revoke(wb, nodes, out, bbs_image)
				elif case == "bbs_sync_window_32":
					_run_sync_window_32(wb, nodes, out, bbs_image)
				elif case == "bbs_sync_mesh_4bbs":
					_run_sync_mesh_4bbs(wb, nodes, out, bbs_image)
				elif case == "bbs_private_no_public_leak":
					_run_private_no_public_leak(wb, nodes, out, bbs_image)
				elif case == "bbs_companion_dm":
					_run_companion_dm(wb, nodes, out, bbs_image, comp_image)
	finally:
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")


@needs_bbs_lite
def test_bbs_lite_rotation(monkeypatch, tmp_path):
	from meshbench import Workbench

	lite_image = Path(os.environ["ZTC_BBS_LITE_UF2"]).resolve()
	binary, nodes, out = _setup_env("bbs_lite_rotation", monkeypatch, tmp_path, {"LiteNode": lite_image})
	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sock, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary), socket=f"{sock}/mb.sock", stderr=log) as wb:
				_run_bbs_lite_rotation(wb, nodes, out, lite_image)
	finally:
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")
