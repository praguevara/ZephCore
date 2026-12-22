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

import radio_profile


def late_ack(data):
	"""Correlate RESP_CODE_SENT and PUSH_CODE_SEND_CONFIRMED after a single send."""
	expected = None
	pos = 0
	while (pos := data.find(b">", pos)) >= 0 and pos + 3 <= len(data):
		size = int.from_bytes(data[pos + 1:pos + 3], "little")
		pos += 3
		frame = data[pos:pos + size]
		if len(frame) != size:
			break
		pos += size
		if size == 10 and frame[0] == 6:
			expected, estimate = struct.unpack_from("<4sI", frame, 2)
		elif size == 9 and frame[0] == 0x82 and frame[1:5] == expected:
			elapsed = int.from_bytes(frame[5:], "little")
			if elapsed > estimate:
				return {"estimate_ms": estimate, "confirmed_ms": elapsed}
	return None


def confirmation(console, mark, text, record, dest=""):
	def matches(state):
		for line in state["recent"] or []:
			if not line.endswith(f"ms: {text}"):
				continue
			if (f"delivered to {dest} after " if dest else "delivered to ") in line:
				return True
			if (f"no ack from {dest} within " if dest else "no ack from ") in line:
				timing = late_ack(console.read_bytes()[mark:])
				if timing:
					record["late_ack"] = timing
					return True
		return False

	return matches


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


def extract_json_object(output, key):
	"""Return the first complete JSON dict containing key from output, or None."""
	decoder = json.JSONDecoder()
	pos = 0
	while True:
		brace = output.find("{", pos)
		if brace < 0:
			return None
		try:
			data, end = decoder.raw_decode(output, brace)
		except json.JSONDecodeError:
			pos = brace + 1
			continue
		if isinstance(data, dict) and key in output[brace:end]:
			return data
		pos = end


def expect_json(log, key, start=0, timeout=120):
	deadline = time.monotonic() + timeout
	while time.monotonic() < deadline:
		if log.exists():
			data = extract_json_object(log.read_text(errors="replace")[start:], key)
			if data is not None:
				return data
		time.sleep(0.25)
	pytest.fail(f"{log}: missing complete JSON containing {key!r}")


def soak_flood(events, delta):
	# A periodic direct advert can have the same size as the commanded flood.
	assert delta["flood_tx"] == 1, delta
	origins = [e for e in events if e.kind == "tx" and e.from_ == "Alice" and e.detail.startswith("116 bytes,")]
	assert len(origins) <= 1 + delta["direct_tx"], delta
	forwarded = {e.message_id for e in events if e.kind == "tx" and e.from_ == "Relay"}
	floods = [e for e in origins if e.message_id in forwarded]
	assert len(floods) == 1, (origins, forwarded)
	return floods[0]


def channel_rx(events, source):
	# ztc-ping and ztc-pong are 37-byte channel frames. NodeInfo can arrive in the same window.
	packets = [e.packet_id for e in events if e.kind == "tx" and e.from_ == source
		and e.detail.startswith("37 bytes,")]
	assert len(packets) == 1, packets
	received = [e for e in events if e.kind == "rx" and e.to == "Relay" and e.packet_id == packets[0]]
	assert len(received) == 1, received
	return received[0]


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
	if case in ("off", "isolated", "region_deny"):
		assert not tx and not bob
		return
	if case == "diamond":
		rx2 = [e for e in group if e.kind == "rx" and e.to == "Relay2" and e.from_ == "Alice"]
		tx2 = [e for e in group if e.kind == "tx" and e.from_ == "Relay2"]
		assert len(rx2) == 1 and rx2[0].packet_id == origin.packet_id
		assert len(tx) <= 1 and len(tx2) <= 1 and len(tx) + len(tx2) >= 1
		assert len(bob) >= 1
		for delivery in bob:
			assert delivery.from_ in ("Relay", "Relay2")
			assert delivery.packet_id != origin.packet_id
			assert delivery.at_ms > origin.at_ms
		return origin.message_id
	if case == "route_recovery":
		rx2 = [e for e in group if e.kind == "rx" and e.to == "Relay2" and e.from_ == "Alice"]
		tx2 = [e for e in group if e.kind == "tx" and e.from_ == "Relay2"]
		assert len(rx2) == 1 and rx2[0].packet_id == origin.packet_id
		assert not tx and len(tx2) == 1 and len(bob) == 1
		assert bob[0].from_ == "Relay2" and bob[0].packet_id == tx2[0].packet_id != origin.packet_id
		assert origin.at_ms < rx2[0].at_ms <= tx2[0].at_ms < bob[0].at_ms
		return origin.message_id
	assert len(tx) == len(bob) == 1
	if case in ("chain", "mixed_chain"):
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
@pytest.mark.parametrize("case", ["candidate", "repeat", "off", "region_deny", "region_hot_toggle", "persistence", "collision_recovery", "isolated", "official", "stable", "upstream", "previous", "upstream_sync", "chain", "mixed_chain", "diamond", "route_recovery",
	pytest.param("channel_echo", marks=needs_usb), pytest.param("companion", marks=needs_usb), pytest.param("interop", marks=needs_usb),
	pytest.param("relayed_interop", marks=needs_usb), pytest.param("remote_admin", marks=needs_usb),
	pytest.param("soak", marks=pytest.mark.skipif(os.getenv("ZTC_SOAK") != "true", reason="extended run"))])
def test_relay(case, monkeypatch, tmp_path):
	from meshbench import Workbench

	lab = Path(os.environ["ZTC_LAB"]).resolve()
	usb = case in ("channel_echo", "companion", "interop", "relayed_interop", "remote_admin")
	candidate = Path(os.environ["ZTC_COMPANION" if usb else "ZTC_UF2"]).resolve()
	if case in ("stable", "upstream", "previous", "upstream_sync"):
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
	for pattern in ("events*.json", "events-all.jsonl", "radio.json", "usb.json", "sizes.json", "run.json", "config.json", "commands.json",
			"timing.json", "diagnosis.json", "messages.json", "*-console.log", "*-emulator.log"):
		for old in out.glob(pattern):
			old.unlink()
	nodes = cache / "nodefs"
	shutil.copytree(lab / "s140-6.1.1", cache / "softdevice/s140-6.1.1")
	monkeypatch.setenv("HOME", str(home))
	monkeypatch.setenv("RAK_RENODE", str(emulator))
	renode = Path(__file__).with_name("renode") if zephyr else emulator
	monkeypatch.setenv("MESHBENCH_RENODE", str(renode))
	monkeypatch.setenv("MESHBENCH_RENODE_SUPPORT", str(lab / "support" if zephyr else bin_dir / "renode-support"))
	if case == "channel_echo":
		images = {"Alice": candidate, "Relay": Path(os.environ["ZTC_UF2"]).resolve(), "Bob": candidate}
		zephyr_nodes = "Alice,Relay,Bob"
	elif case == "relayed_interop":
		images = {"Alice": candidate, "Relay": Path(os.environ["ZTC_UF2"]).resolve(), "Bob": lab / "peer.uf2"}
		zephyr_nodes = "Alice,Relay"
	elif case == "remote_admin":
		images = {"Alice": candidate, "Relay": Path(os.environ["ZTC_UF2"]).resolve()}
		zephyr_nodes = "Alice,Relay"
	elif usb:
		images = {"Alice": candidate, "Bob": candidate if case == "companion" else lab / "peer.uf2"}
		zephyr_nodes = ",".join(n for n, image in images.items() if image == candidate)
	elif case == "mixed_chain":
		images = {"Alice": official, "Relay": candidate, "Relay2": official, "Bob": candidate}
		zephyr_nodes = "Relay,Bob"
	elif case == "collision_recovery":
		images = {"Alice": official, "Alice2": official, "Relay": candidate, "Bob": official}
		zephyr_nodes = "Relay"
	else:
		images = {"Alice": official, "Bob": candidate if case in ("diamond", "route_recovery") else official,
			"Relay": candidate if zephyr else official}
		if case in ("chain", "diamond", "route_recovery"):
			images["Relay2"] = candidate
		zephyr_nodes = ",".join(n for n, image in images.items() if image == candidate)
	monkeypatch.setenv("ZTC_ZEPHYR_NODES", zephyr_nodes)
	monkeypatch.setenv("ZTC_OFFICIAL_COMPANIONS", "Bob" if case in ("interop", "relayed_interop") else "")
	(out / "images.json").write_text(json.dumps({
		name: hashlib.sha256(path.read_bytes()).hexdigest() for name, path in images.items()
	}, indent=2))
	(out / "sizes.json").write_text(json.dumps({
		name: path.stat().st_size for name, path in images.items()
	}, indent=2))
	record = {}
	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sock, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary),
					socket=f"{sock}/mb.sock", stderr=log) as wb:
				try:
					if case == "remote_admin":
						run_remote_admin(wb, nodes, images, out)
					elif usb:
						run_companions(wb, nodes, images, out, record)
					else:
						run_mesh(wb, nodes, images, case, zephyr, out, record)
				finally:
					wb.events.dump(str(out / "events-all.jsonl"))
					write_run(out, wb, case, images)
	finally:
		for name, value in record.items():
			(out / f"{name}.json").write_text(json.dumps(value, indent=2))
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")


def write_run(out, wb, case, images):
	from importlib.metadata import version

	harness = Path(__file__).parent
	(out / "run.json").write_text(json.dumps({
		"case": case,
		"sim": asdict(wb.sim.state()),
		"workbench": asdict(wb.hello),
		"client": version("meshbench"),
		"python": sys.version,
		"platform": sys.platform,
		"images": {name: str(path) for name, path in images.items()},
		"env": {name: os.environ.get(name, "") for name in ("MESHBENCH_RENODE", "MESHBENCH_RENODE_SUPPORT",
			"RAK_RENODE", "ZTC_ZEPHYR_NODES", "ZTC_OFFICIAL_COMPANIONS")},
		"harness": {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
			for path in (harness / "test_relay.py", harness / "renode", harness / "saadc.patch")},
	}, indent=2))


def run_mesh(wb, nodes, images, case, zephyr, out, record):
	from meshbench import Board

	wb.project.new()
	peers = {}
	locations = {"Alice": -3.18, "Bob": -3.16, "Relay": -3.17}
	if case in ("chain", "mixed_chain"):
		locations["Relay2"] = -3.165
	elif case in ("diamond", "route_recovery"):
		locations["Relay2"] = -3.17
	elif case == "collision_recovery":
		locations["Alice2"] = -3.18
	for name, lon in locations.items():
		if case in ("diamond", "route_recovery") and name == "Relay2":
			lat = 56.20
		elif case == "collision_recovery" and name == "Alice2":
			lat = 56.20
		else:
			lat = 56.19
		peers[name] = wb.nodes.place(name, board=Board.RAK_4631, lat=lat, lon=lon)
	radio_profile.apply_engine(wb, len(peers), out)
	official = wb.firmware.import_(str(images["Alice"]), "repeater", board=Board.RAK_4631,
		label="official", dialect="none")
	def is_zephyr(name):
		if case == "mixed_chain":
			return name in ("Relay", "Bob")
		if case in ("diamond", "route_recovery"):
			return name in ("Relay", "Relay2", "Bob")
		return zephyr and name.startswith("Relay")

	for name, peer in peers.items():
		build = official
		if is_zephyr(name):
			build = wb.firmware.import_(str(images[name]), "repeater", board=Board.RAK_4631,
				label=case + name, dialect="none")
		peer.set_firmware(build, apply=False)
	links = [("Alice", "Bob", 200), ("Alice", "Relay", 200 if case == "isolated" else 95),
		("Bob", "Relay", 200 if case in ("chain", "mixed_chain") else 95)]
	if case in ("chain", "mixed_chain"):
		links.extend([("Alice", "Relay2", 200), ("Relay", "Relay2", 95), ("Relay2", "Bob", 95)])
	elif case in ("diamond", "route_recovery"):
		links.extend([("Alice", "Relay2", 95), ("Relay", "Relay2", 95), ("Relay2", "Bob", 95)])
	elif case == "collision_recovery":
		links.extend([("Alice", "Alice2", 200), ("Alice2", "Relay", 95), ("Alice2", "Bob", 200)])
	for a, b, loss in links:
		wb.call("link.pin", {"a": a, "b": b, "loss_db": loss})
	record["config"] = {"locations": locations, "links": links,
		"zephyr": [name for name in peers if is_zephyr(name)]}
	wb.sim.start(firmware_wait=timedelta(minutes=3))
	for name, image in images.items():
		verify_flash(nodes / name, image)
		banner = "=== ZephCore Repeater ===" if is_zephyr(name) else "Repeater ID:"
		boot = {"node": name, "line": None, "reply": banner, "sent_ms": wb.sim.state().now_ms}
		record.setdefault("commands", []).append(boot)
		expect(nodes / name / "console.log", banner)
		boot["accepted_ms"] = wb.sim.state().now_ms

	commands = record.setdefault("commands", [])

	def command(name, line, reply):
		log = nodes / name / "console.log"
		start = len(log.read_text(errors="replace"))
		entry = {"node": name, "line": line, "reply": reply, "sent_ms": wb.sim.state().now_ms}
		commands.append(entry)
		peers[name].console.send(line)
		response = expect(log, reply, start)
		entry["accepted_ms"] = wb.sim.state().now_ms
		return response

	def sample(name, line, key):
		# Firmware counters bracketed by the engine clock before the command and at its reply.
		log = nodes / name / "console.log"
		start = len(log.read_text(errors="replace"))
		sent = wb.sim.state().now_ms
		entry = {"node": name, "line": line, "reply": key, "sent_ms": sent}
		commands.append(entry)
		peers[name].console.send(line)
		data = expect_json(log, key, start)
		accepted = wb.sim.state().now_ms
		entry["accepted_ms"] = accepted
		return {"engine_sent_ms": sent, "engine_reply_ms": accepted, **data}

	# Provision after each board has booted. The automatic script can precede USB readiness.
	# Official images save the run's radio and reboot: after tempradio some stayed deaf until their next TX.
	booting = {}
	for name in peers:
		if not is_zephyr(name):
			command(name, f"set radio {radio_profile.params()}", "OK - reboot to apply")
			log = nodes / name / "console.log"
			booting[name] = len(log.read_text(errors="replace"))
			peers[name].console.send("reboot")
	for name, start in booting.items():
		expect(nodes / name / "console.log", "Repeater ID:", start)
		# Named after the reboot: the startup advert then keeps the default name and not the 116 bytes of the test's.
		command(name, f"set name {name}", "-> OK")
		command(name, "time 1788220800", "OK - clock set")
		command(name, "get radio", radio_profile.params().split(",", 1)[1])
	settle_target_ms = 52000
	if case == "persistence":
		command("Relay", "set name PersistNode", "-> OK")
		command("Relay", "set repeat off", "repeat is now OFF")
		command("Relay", "password ztcadmin", "password now: ztcadmin")
		command("Relay", "region denyf *", "-> OK")
		command("Relay", "region save", "-> OK")
		relay_log = nodes / "Relay" / "console.log"
		reboot_pos = len(relay_log.read_text(errors="replace"))
		peers["Relay"].console.send("reboot")
		wb.sim.wait_until(timedelta(milliseconds=wb.sim.state().now_ms, seconds=6),
			timeout=timedelta(minutes=1))
		expect(relay_log, "=== ZephCore Repeater ===", reboot_pos)
		settle_target_ms = wb.sim.state().now_ms + 52000
		command("Relay", "get name", "> PersistNode")
		command("Relay", "get repeat", "> off")
		command("Relay", "get password", "> ztcadmin")
		command("Relay", "region", "-> *^")
		command("Relay", "set repeat on", "-> OK")
		command("Relay", "region allowf *", "-> OK")
	if zephyr:
		for name in peers:
			if is_zephyr(name):
				command(name, radio_profile.tempradio(), "OK - temp params")
		if case == "off":
			command("Relay", "set repeat off", "repeat is now OFF")
			command("Relay", "get repeat", "-> > off")
		elif case == "region_deny":
			command("Relay", "region denyf *", "-> OK")
		elif case == "mixed_chain":
			for line in ("set repeat on", "region allowf *", "region save"):
				command("Relay2", line, "-> OK")
		# tempradio schedules set_radio_at = futureMillis(2000).
		wb.sim.wait_until(timedelta(milliseconds=wb.sim.state().now_ms, seconds=3),
			timeout=timedelta(minutes=1))
		if zephyr and wb.sim.state().now_ms < settle_target_ms:
			# Let autonomous 30 s Zephyr startup NodeInfo traffic clear before Alice advertises.
			wb.sim.wait_until(timedelta(milliseconds=settle_target_ms), timeout=timedelta(minutes=2))
	else:
		for line in ("set repeat on", "region allowf *", "region save"):
			command("Relay", line, "-> OK")
	if case == "collision_recovery":
		# All official nodes start with a local advert under their pre-provisioning name.
		pending = {"Alice", "Alice2", "Bob"}
		deadline = time.monotonic() + 240
		while pending:
			now = wb.sim.state().now_ms
			for event in wb.events.recent(200):
				if event.kind != "tx" or not event.detail.startswith("127 bytes,"):
					continue
				if event.at_ms + int(event.detail.split(", ")[1].split()[0]) <= now:
					pending.discard(event.from_)
			if pending and time.monotonic() >= deadline:
				pytest.fail(f"Missing startup adverts from {sorted(pending)}")
			if pending:
				time.sleep(0.25)
	rounds = 10 if case == "soak" else 3 if case == "region_hot_toggle" else 2 if case in ("route_recovery", "collision_recovery") else 1
	clock_node = "Relay" if case == "official" else "Relay2" if case == "mixed_chain" else None
	seen = set()
	for index in range(rounds):
		if case == "route_recovery" and index == 1:
			command("Relay", "set repeat off", "repeat is now OFF")
			command("Relay", "get repeat", "-> > off")
		elif case == "region_hot_toggle" and index == 1:
			command("Relay", "region denyf *", "-> OK")
		elif case == "region_hot_toggle" and index == 2:
			command("Relay", "region allowf *", "-> OK")
		before = {name: sample(name, "stats-packets", '"flood_rx"') for name in peers}
		reference = sample(clock_node, "stats-core", '"uptime_secs"') if clock_node else None
		start = wb.sim.state().now_ms
		if case == "collision_recovery" and index == 0:
			a1_start = len((nodes / "Alice" / "console.log").read_text(errors="replace"))
			a2_start = len((nodes / "Alice2" / "console.log").read_text(errors="replace"))
			peers["Alice"].console.send("advert")
			peers["Alice2"].console.send("advert")
			expect(nodes / "Alice" / "console.log", "OK - Advert sent", a1_start)
			expect(nodes / "Alice2" / "console.log", "OK - Advert sent", a2_start)
		else:
			command("Alice", "advert", "OK - Advert sent")
		timing = {"round": index, "start_ms": start, "advert_ms": wb.sim.state().now_ms,
			"clock_node": clock_node, "reference_before_advert": reference, "clock_checks": [],
			"relays": {name: {} for name in peers if name.startswith("Relay")}}
		record.setdefault("timing", []).append(timing)
		# Official Alice lags the engine like an official relay: wait for her TX by her own clock.
		timing["origin_reference"] = sample("Alice", "stats-core", '"uptime_secs"')
		timing["origin_checks"] = []
		origin_check_ms = timing["advert_ms"] + 10000
		check_ms = None
		deadline = time.monotonic() + 480
		while True:
			now = wb.sim.state().now_ms
			events = [e for e in wb.events.recent(200) if e.at_ms >= start]
			origin = next((e for e in events if e.kind == "tx" and e.from_ == "Alice"
				and e.detail.startswith("116 bytes,")), None)
			if origin:
				timing["origin"] = asdict(origin)
				group = [e for e in events if e.message_id == origin.message_id]
				# Include late duplicates in each observation window.
				check_ms = check_ms or origin.at_ms + 35000
			elif now >= origin_check_ms:
				check = sample("Alice", "stats-core", '"uptime_secs"')
				timing["origin_checks"].append(check)
				if check["uptime_secs"] - timing["origin_reference"]["uptime_secs"] >= 6:
					break
				origin_check_ms = wb.sim.state().now_ms + 10000
			for name, marks in timing["relays"].items() if origin else ():
				heard = next((e for e in group if e.kind == "rx" and e.to == name), None)
				sent = next((e for e in group if e.kind == "tx" and e.from_ == name), None)
				if heard and "rx" not in marks:
					marks["rx"] = {"event": asdict(heard), **sample(name, "stats-core", '"uptime_secs"')}
				if sent and "tx" not in marks:
					marks["tx"] = {"event": asdict(sent), **sample(name, "stats-core", '"uptime_secs"')}
				if sent and "tx_done" not in marks:
					done_ms = sent.at_ms + int(sent.detail.split(", ")[1].split()[0])
					if now >= done_ms:
						marks["tx_done"] = {"engine_ms": done_ms, **sample(name, "stats-core", '"uptime_secs"')}
			if check_ms and now >= check_ms:
				# Free-running Renode stretches Arduino firmware timers behind engine time.
				# Hold the window until the clock node's own clock has run 6 s past its RX.
				received = timing["relays"].get(clock_node, {}).get("rx")
				if not received:
					break
				check = sample(clock_node, "stats-core", '"uptime_secs"')
				timing["clock_checks"].append(check)
				if check["uptime_secs"] - received["uptime_secs"] >= 6:
					break
				check_ms = wb.sim.state().now_ms + 10000
			if time.monotonic() >= deadline:
				pytest.fail(f"observation window did not close, clock node {clock_node}")
			time.sleep(0.25)
		timing["end_ms"] = wb.sim.state().now_ms
		events = [e for e in wb.events.recent(200) if e.at_ms >= start]
		path = out / ("events.json" if not index else f"events-{index}.json")
		path.write_text(json.dumps([asdict(e) for e in events], indent=2))
		after = {name: sample(name, "stats-packets", '"flood_rx"') for name in peers}
		record.setdefault("diagnosis", []).append(diagnose(index, events, before, after, timing.get("origin")))
		replies = {name: stats for name, stats in after.items() if name != "Alice"}
		if case == "collision_recovery" and index == 0:
			for sender, prefix in (("Alice", "116 bytes,"), ("Alice2", "117 bytes,")):
				assert any(e.kind == "tx" and e.from_ == sender and e.detail.startswith(prefix)
					for e in events)
			continue
		round_case = (
			"diamond" if (case == "route_recovery" and index == 0)
			else "region_deny" if (case == "region_hot_toggle" and index == 1)
			else "candidate" if (case in ("collision_recovery", "region_hot_toggle"))
			else case
		)
		if case == "soak":
			diagnosis = record["diagnosis"][-1]
			flood = soak_flood(events, diagnosis["nodes"]["Alice"]["delta"])
			diagnosis["flood_packet"] = flood.packet_id
			events = [e for e in events if e.message_id == flood.message_id]
		message = check_route(events, round_case)
		assert message not in seen
		seen.add(message)
	for name, stats in replies.items():
		if case == "collision_recovery":
			assert stats["flood_rx"] >= 1
			if name == "Relay":
				assert stats["flood_tx"] >= 1
			continue
		if case == "region_hot_toggle":
			if name == "Relay":
				assert stats["flood_rx"] >= 3
				assert stats["flood_tx"] == 2
			else:
				assert stats["flood_rx"] == 2
			continue
		if case == "route_recovery":
			assert stats["flood_rx"] >= 2
			if name == "Relay":
				assert stats["flood_tx"] <= 1
			elif name == "Relay2":
				assert 1 <= stats["flood_tx"] <= 2
			continue
		received = case != "isolated" and (name in ("Relay", "Relay2") or case not in ("off", "region_deny"))
		assert (stats["flood_rx"] > 0) == received
		if name.startswith("Relay"):
			if case == "soak":
				assert stats["flood_tx"] == rounds
			elif case == "diamond":
				assert stats["flood_tx"] <= 1
			else:
				assert stats["flood_tx"] == int(case not in ("off", "isolated", "region_deny"))
	if case == "diamond":
		total_tx = sum(replies[n]["flood_tx"] for n in ("Relay", "Relay2"))
		assert total_tx >= 1


def diagnose(index, events, before, after, origin):
	# Per node: counter deltas over the round next to the engine's view of that node.
	message = origin and origin["message_id"]
	result = {"round": index, "origin": origin, "nodes": {}}
	for name, counters in after.items():
		heard = [asdict(e) for e in events if e.to == name]
		sent = [asdict(e) for e in events if e.kind == "tx" and e.from_ == name]
		result["nodes"][name] = {
			"delta": {key: value - before[name][key] for key, value in counters.items()
				if key in before[name] and not key.startswith("engine_")},
			"before": before[name], "after": counters, "heard": heard, "sent": sent,
			"origin_heard": [e["packet_id"] for e in heard if e["message_id"] == message],
			"origin_sent": [e["packet_id"] for e in sent if e["message_id"] == message],
		}
	return result


def run_companions(wb, nodes, images, out, record):
	from meshbench import Board, Kind, Role

	wb.project.new()
	has_relay = "Relay" in images
	companions = [n for n in images if n != "Relay"]
	for name, lon in (("Alice", -3.18), ("Bob", -3.16 if has_relay else -3.17)):
		build = wb.firmware.import_(str(images[name]), Role.COMPANION_RADIO_USB,
			board=Board.RAK_4631, label=name + "-usb", dialect="none")
		peer = wb.nodes.place(name, kind=Kind.COMPANION, board=Board.RAK_4631, lat=56.19, lon=lon)
		peer.set_firmware(build, apply=False)
	if has_relay:
		relay_peer = wb.nodes.place("Relay", board=Board.RAK_4631, lat=56.19, lon=-3.17)
		relay_build = wb.firmware.import_(str(images["Relay"]), "repeater", board=Board.RAK_4631,
			label="relayed-interop", dialect="none")
		relay_peer.set_firmware(relay_build, apply=False)
		links = [("Alice", "Bob", 200), ("Alice", "Relay", 95), ("Bob", "Relay", 95)]
	else:
		links = [("Alice", "Bob", 95)]
	# companion.connect sends each companion the engine's radio.
	radio_profile.apply_engine(wb, len(images), out)
	for a, b, loss in links:
		wb.call("link.pin", {"a": a, "b": b, "loss_db": loss})
	wb.sim.start(firmware_wait=timedelta(minutes=3))
	for name, image in images.items():
		verify_flash(nodes / name, image)
		if image == images["Alice"]:
			expect(nodes / name / "console.log", "*** Booting Zephyr")
		elif name == "Relay":
			expect(nodes / name / "console.log", "=== ZephCore Repeater ===")
	if has_relay:
		relay_log = nodes / "Relay" / "console.log"
		start_pos = len(relay_log.read_text(errors="replace"))
		relay_peer.console.send(radio_profile.tempradio())
		expect(relay_log, "OK - temp params", start_pos)
	steps = record.setdefault("messages", [])

	def step(name, **fields):
		steps.append({"step": name, "engine_ms": wb.sim.state().now_ms, **fields})
		return steps[-1]

	for name in companions:
		# MeshBench 0.5.0 types AppStart, clock, radio, power, name, AppStart, device query, scope and
		# channel queries in one burst (internal/app/session/companion.go).
		step("connect", node=name)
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
	directions = (("Alice", "Bob", "ztc-ping"), ("Bob", "Alice", "ztc-pong"))
	try:
		for name in companions:
			info = wait_state(name, lambda s: s.get("name") and s.get("freq_khz") == 869618
				and (s["recent"] or []).count("frame 0") >= 3
				and (images[name] == images["Alice"] or s["name"] == name))
			names[name] = info["name"]
			step("session", node=name)
		assert names["Alice"] != names["Bob"]
		if images["Alice"] != images["Bob"]:
			# Start the advert/ACK exchange after Alice's autonomous startup broadcast leaves the air.
			rx_target = "Relay" if has_relay else "Bob"
			def broadcast_complete():
				events = wb.events.recent(200)
				packets = {e.packet_id for e in events if e.kind == "tx" and e.from_ == "Alice"
					and e.detail.startswith("88 bytes,")}
				return any(e.packet_id in packets and e.kind == "rx" and e.to == rx_target for e in events)

			deadline = time.monotonic() + 120
			while not broadcast_complete():
				if time.monotonic() >= deadline:
					pytest.fail(f"Missing startup broadcast from Alice to {rx_target}")
				time.sleep(0.25)
			step("startup broadcast", to=rx_target)
			if has_relay:
				wb.sim.wait_until(timedelta(milliseconds=wb.sim.state().now_ms, seconds=5),
					timeout=timedelta(minutes=2))
			for source, dest, _ in directions:
				if has_relay:
					t_adv = wb.sim.state().now_ms
					wb.call("companion.raw", {"node": source, "bytes": [7, 1]})
					def relayed_advert():
						ev = wb.events.recent(200)
						relayed = {e.packet_id for e in ev if e.at_ms >= t_adv
							and e.kind == "tx" and e.from_ == "Relay"
							and int(e.detail.split()[0]) >= 105}
						return any(e.packet_id in relayed and e.kind == "rx" and e.to == dest for e in ev)
					deadline = time.monotonic() + 60
					while not relayed_advert():
						if time.monotonic() >= deadline:
							pytest.fail(f"Missing relayed advert from {source} to {dest}")
						time.sleep(0.25)
					wb.sim.wait_until(timedelta(milliseconds=wb.sim.state().now_ms, seconds=2),
						timeout=timedelta(minutes=1))
				else:
					wb.call("companion.advert", {"node": source, "flood": False})
					transcript(dest, "frame 128")
				step("advert", source=source, dest=dest)
			for source, dest, _ in directions:
				wb.call("companion.refresh", {"node": source})
				transcript(source, f"contact: {names[dest]}")
				step("contact", source=source, dest=dest)
			updates = wb.call("companion.state", {"node": "Bob"})["recent"].count("frame 129")
			for index, (source, dest, text) in enumerate(directions):
				if index:
					# Bob must learn Alice's reciprocal path before sending pong over it.
					wait_state("Bob", lambda state: state["recent"].count("frame 129") > updates)
					step("path updated", node="Bob")
				console = nodes / source / "console.log"
				mark = console.stat().st_size
				sent = step("message", source=source, dest=dest, text=text)
				wb.call("console.cli", {"node": source, "command": f"msg {names[dest]} {text}"})
				transcript(dest, f"message: {text}")
				sent["received_ms"] = wb.sim.state().now_ms
				wait_state(source, confirmation(console, mark, text, sent, names[dest]))
				sent["ack_ms"] = wb.sim.state().now_ms
			events = wb.events.recent(200)
			if has_relay:
				assert not any(e.kind == "rx" and {e.from_, e.to} == {"Alice", "Bob"} for e in events)
				start_pos = len(relay_log.read_text(errors="replace"))
				relay_peer.console.send("stats-packets")
				stats = expect_json(relay_log, '"flood_rx"', start_pos)
				assert stats["sent"] >= 2
		else:
			if has_relay:
				# A valid first transmission can go unheard by the sender even when the relay decoded it.
				pos = len(relay_log.read_text(errors="replace"))
				relay_peer.console.send("set repeat off")
				expect(relay_log, "repeat is now OFF", pos)
				start = wb.sim.state().now_ms
				wb.call("companion.send", {"node": "Alice", "channel": 0, "text": directions[0][2]})
				wb.sim.wait_until(timedelta(milliseconds=start, seconds=4), timeout=timedelta(minutes=1))
				events = [e for e in wb.events.recent(200) if e.at_ms >= start]
				first = channel_rx(events, "Alice")
				assert not any(e.kind == "tx" and e.from_ == "Relay" and e.message_id == first.message_id
					for e in events)
				step("no_echo", packet=first.packet_id)
				pos = len(relay_log.read_text(errors="replace"))
				relay_peer.console.send("set repeat on")
				expect(relay_log, "-> OK", pos)
			for source, dest, text in directions:
				start = wb.sim.state().now_ms
				if has_relay:
					recent = wb.call("companion.state", {"node": source})["recent"]
					raw_count = recent.count("frame 136")
				wb.call("companion.send", {"node": source, "channel": 0, "text": text})
				expect(nodes / dest / "console.log", f"{names[source]}: {text}")
				if has_relay:
					events = [e for e in wb.events.recent(200) if e.at_ms >= start]
					origin = channel_rx(events, source)
					relay, = [e for e in events if e.kind == "tx" and e.from_ == "Relay"
						and e.message_id == origin.message_id]
					assert {e.to for e in events if e.kind == "rx" and e.packet_id == relay.packet_id} == {source, dest}
					wait_state(source, lambda info: info["recent"].count("frame 136") > raw_count)
					step("echo", source=source, dest=dest, packet=relay.packet_id)
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(200)], indent=2))
		usb = {name: wb.call("companion.state", {"node": name}) for name in companions}
		(out / "usb.json").write_text(json.dumps(usb, indent=2))
		# Each text's lines at both ends: the reply message and the ACK of the first one are separate lines.
		for sent in steps:
			if "text" in sent:
				for end in ("source", "dest"):
					sent[end + "_lines"] = [line for line in usb[sent[end]]["recent"] or [] if sent["text"] in line]


def run_remote_admin(wb, nodes, images, out):
	from meshbench import Board, Kind, Role

	wb.project.new()
	comp_build = wb.firmware.import_(str(images["Alice"]), Role.COMPANION_RADIO_USB,
		board=Board.RAK_4631, label="Alice-usb", dialect="none")
	alice = wb.nodes.place("Alice", kind=Kind.COMPANION, board=Board.RAK_4631, lat=56.19, lon=-3.18)
	alice.set_firmware(comp_build, apply=False)
	relay = wb.nodes.place("Relay", board=Board.RAK_4631, lat=56.19, lon=-3.17)
	rep_build = wb.firmware.import_(str(images["Relay"]), "repeater", board=Board.RAK_4631,
		label="remote-admin-relay", dialect="none")
	relay.set_firmware(rep_build, apply=False)
	radio_profile.apply_engine(wb, 2, out)
	wb.call("link.pin", {"a": "Alice", "b": "Relay", "loss_db": 95})
	wb.sim.start(firmware_wait=timedelta(minutes=3))
	verify_flash(nodes / "Alice", images["Alice"])
	verify_flash(nodes / "Relay", images["Relay"])
	expect(nodes / "Alice" / "console.log", "*** Booting Zephyr")
	expect(nodes / "Relay" / "console.log", "=== ZephCore Repeater ===")
	wb.sim.wait_until(timedelta(milliseconds=wb.sim.state().now_ms, seconds=3),
		timeout=timedelta(minutes=1))
	if wb.sim.state().now_ms < 52000:
		wb.sim.wait_until(timedelta(seconds=52), timeout=timedelta(minutes=2))

	relay_log = nodes / "Relay" / "console.log"
	def relay_cmd(line, reply):
		start = len(relay_log.read_text(errors="replace"))
		relay.console.send(line)
		return expect(relay_log, reply, start)

	relay_cmd(radio_profile.tempradio(), "OK - temp params")
	relay_cmd("password ztcadmin", "password now: ztcadmin")
	relay_cmd("set name ZtcRelay", "-> OK")
	wb.sim.wait_until(timedelta(milliseconds=wb.sim.state().now_ms, seconds=3),
		timeout=timedelta(minutes=1))

	wb.call("companion.connect", {"node": "Alice"})

	def wait_state(matches):
		deadline = time.monotonic() + 120
		while time.monotonic() < deadline:
			info = wb.call("companion.state", {"node": "Alice"})
			if matches(info):
				return info
			time.sleep(0.25)
		pytest.fail(f"Alice unexpected USB state: {info}")

	try:
		wait_state(lambda s: s.get("name") and s.get("freq_khz") == 869618
			and (s["recent"] or []).count("frame 0") >= 3)
		wb.call("companion.raw", {"node": "Alice", "bytes": [7, 1]})
		relay_cmd("advert", "OK - Advert sent")
		wb.sim.wait_until(timedelta(milliseconds=wb.sim.state().now_ms, seconds=4),
			timeout=timedelta(minutes=1))
		wb.call("companion.refresh", {"node": "Alice"})
		wait_state(lambda s: any("contact: ZtcRelay" in line for line in s["recent"] or []))

		wb.call("console.cli", {"node": "Alice", "command": "login ZtcRelay wrongpw"})
		wb.sim.wait_until(timedelta(milliseconds=wb.sim.state().now_ms, seconds=5),
			timeout=timedelta(minutes=1))
		bad_state = wb.call("companion.state", {"node": "Alice"})
		assert not any("login ok" in line for line in bad_state["recent"] or [])

		wb.call("console.cli", {"node": "Alice", "command": "login ZtcRelay ztcadmin"})
		wait_state(lambda s: any("login ok from " in line for line in s["recent"] or []))

		wb.call("console.cli", {"node": "Alice", "command": "req_status ZtcRelay"})
		wait_state(lambda s: any("status from " in line and " bytes" in line for line in s["recent"] or []))

		wb.call("console.cli", {"node": "Alice", "command": "cmd ZtcRelay get name"})
		wait_state(lambda s: any(r.get("text") == "> ZtcRelay" for r in s.get("cli_replies") or []))
	finally:
		(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(200)], indent=2))
		(out / "usb.json").write_text(json.dumps({"Alice": wb.call("companion.state", {"node": "Alice"})}, indent=2))
