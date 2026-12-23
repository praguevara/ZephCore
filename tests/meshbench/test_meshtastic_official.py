"""Opt-in: official Meshtastic RAK4631 firmware exchanging text under MeshBench 0.5.0."""
from dataclasses import asdict
from datetime import timedelta
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import sys
import tempfile
import time

import pytest

from test_relay import expect_json, verify_flash

# firmware-rak4631-2.7.26.54e0d8d.uf2 from prepare_mt_official.sh, and the
# addresses of setup() and the useSoftDevice flag in its published ELF.
UF2_SHA256 = "34fb3710683494aec9cf7b999a324ac9247beb649549fb7ac19cba9ddb3e8e1b"
NO_SOFTDEVICE = "0x4e960,0x2000687D"
# A 32-byte key keeps channel crypto in software (tiny-aes); the emulated CC310 does not decrypt it.
PSK = bytes(range(1, 33))
# The radio most users and a ZephtaCore repeater out of the box use: 869.618 MHz, BW 62.5 kHz, SF7,
# CR 4/6. The engine times every frame by its preset, not by the chip's settings, so the preset matches.
PRESET = "Portugal 868"
RADIO = {"use_preset": False, "bandwidth": 62, "spread_factor": 7, "coding_rate": 6,
	"override_frequency": 869.618}


def free_port():
	with socket.socket() as s:
		s.bind(("127.0.0.1", 0))
		return s.getsockname()[1]


def wait(what, check, seconds=240):
	deadline = time.monotonic() + seconds
	while not check():
		if time.monotonic() > deadline:
			pytest.fail(f"timed out waiting for {what}")
		time.sleep(0.5)


def check_relayed(events, source, dest):
	"""A frame of source reached dest only through Relay: heard, sent again, heard."""
	assert not [e for e in events if e.kind == "rx" and e.from_ == source and e.to == dest]
	for sent in (e for e in events if e.kind == "tx" and e.from_ == source):
		heard = [e for e in events if e.kind == "rx" and e.packet_id == sent.packet_id and e.to == "Relay"]
		size = sent.detail.split(",")[0]
		relayed = [e for e in events if e.kind == "tx" and e.from_ == "Relay" and e.detail.startswith(size + ",")
			and heard and e.at_ms >= heard[0].at_ms]
		delivered = [e for e in events if e.kind == "rx" and e.to == dest and relayed
			and e.packet_id == relayed[0].packet_id]
		if heard and delivered:
			assert sent.at_ms < heard[0].at_ms <= relayed[0].at_ms < delivered[0].at_ms
			return
	pytest.fail(f"no frame of {source} reached {dest} through Relay")


@pytest.mark.skipif("ZTC_LAB" not in os.environ or "ZTC_MT_OFFICIAL_UF2" not in os.environ,
	reason="requires prepared MeshBench lab and official Meshtastic UF2")
@pytest.mark.parametrize("case", [
	"pair",
	pytest.param("relay", marks=pytest.mark.skipif("ZTC_UF2" not in os.environ, reason="requires candidate repeater UF2")),
	pytest.param("hop_limit_zero", marks=pytest.mark.skipif("ZTC_UF2" not in os.environ, reason="requires candidate repeater UF2")),
	pytest.param("dual_protocol", marks=pytest.mark.skipif("ZTC_UF2" not in os.environ, reason="requires candidate repeater UF2")),
])
def test_meshtastic_official(case, monkeypatch, tmp_path):
	pytest.importorskip("meshtastic")
	from meshbench import Board, Workbench
	from meshtastic.protobuf import config_pb2
	from meshtastic.tcp_interface import TCPInterface
	from pubsub import pub

	lab = Path(os.environ["ZTC_LAB"]).resolve()
	image = Path(os.environ["ZTC_MT_OFFICIAL_UF2"]).resolve()
	assert hashlib.sha256(image.read_bytes()).hexdigest() == UF2_SHA256
	relay = case in ("relay", "hop_limit_zero", "dual_protocol")
	dual = case == "dual_protocol"
	if sys.platform == "linux":
		bin_dir = lab / "meshbench"
		binary = bin_dir / "meshbench"
		emulator, = bin_dir.glob("renode_*-portable/renode")
		monkeypatch.setenv("XDG_CACHE_HOME", str(tmp_path / "home/.cache"))
		cache = tmp_path / "home/.cache/meshbench"
	else:
		bin_dir = lab / "MeshBench.app/Contents/MacOS"
		binary = bin_dir / "meshbench-bin"
		emulator = bin_dir / "renode"
		cache = tmp_path / "home/Library/Caches/meshbench"
	out_name = {
		"pair": "mt_official",
		"relay": "mt_official_relay",
		"hop_limit_zero": "mt_official_hop_zero",
		"dual_protocol": "mt_official_dual_protocol",
	}[case]
	out = lab / "results" / out_name
	out.mkdir(parents=True, exist_ok=True)
	for old in out.glob("*"):
		old.unlink()
	nodes = cache / "nodefs"
	shutil.copytree(lab / "s140-6.1.1", cache / "softdevice/s140-6.1.1")
	ports = {"MtA": free_port(), "MtB": free_port()}
	monkeypatch.setenv("HOME", str(tmp_path / "home"))
	monkeypatch.setenv("RAK_RENODE", str(emulator))
	monkeypatch.setenv("MESHBENCH_RENODE", str(Path(__file__).with_name("renode")))
	monkeypatch.setenv("MESHBENCH_RENODE_SUPPORT", str(lab / "support" if relay else bin_dir / "renode-support"))
	monkeypatch.setenv("ZTC_ZEPHYR_NODES", "Relay" if relay else "")
	monkeypatch.setenv("ZTC_MT_NODES", ",".join(f"{n}={p}" for n, p in ports.items()))
	monkeypatch.setenv("ZTC_MT_NO_SOFTDEVICE", NO_SOFTDEVICE)

	def console(name):
		return (nodes / name / "console.log").read_bytes()

	texts = []

	def on_text(packet, interface):
		texts.append({"port": interface.portNumber, "from": packet["from"],
			"text": packet["decoded"].get("text"), "rx_rssi": packet.get("rxRssi")})

	pub.subscribe(on_text, "meshtastic.receive.text")
	api = {}
	try:
		with tempfile.TemporaryDirectory(dir="/tmp") as sock, (out / "engine.log").open("w") as log:
			with Workbench.headless(binary=str(binary), socket=f"{sock}/mb.sock", stderr=log) as wb:
				try:
					wb.project.new()
					build = wb.firmware.import_(str(image), "repeater", board=Board.RAK_4631,
						label="mt-official", dialect="none")
					for name, lon in (("MtA", -3.18), ("MtB", -3.16 if relay else -3.17)):
						wb.nodes.place(name, board=Board.RAK_4631, lat=56.19, lon=lon).set_firmware(build, apply=False)
					if relay:
						# A and B cannot hear each other; each hears the candidate repeater.
						candidate = Path(os.environ["ZTC_UF2"]).resolve()
						peer = wb.nodes.place("Relay", board=Board.RAK_4631, lat=56.19, lon=-3.17)
						peer.set_firmware(wb.firmware.import_(str(candidate), "repeater", board=Board.RAK_4631,
							label="candidate", dialect="none"), apply=False)
						links = [("MtA", "MtB", 200), ("MtA", "Relay", 95), ("MtB", "Relay", 95)]
						if dual:
							mc_image = lab / "official.uf2"
							mc_build = wb.firmware.import_(str(mc_image), "repeater", board=Board.RAK_4631,
								label="mc-official", dialect="none")
							mc_alice = wb.nodes.place("Alice", board=Board.RAK_4631, lat=56.20, lon=-3.18)
							mc_bob = wb.nodes.place("Bob", board=Board.RAK_4631, lat=56.20, lon=-3.16)
							mc_alice.set_firmware(mc_build, apply=False)
							mc_bob.set_firmware(mc_build, apply=False)
							links += [("Alice", "Bob", 200), ("Alice", "Relay", 95), ("Bob", "Relay", 95),
								("MtA", "Alice", 200), ("MtA", "Bob", 200), ("MtB", "Alice", 200), ("MtB", "Bob", 200)]
					else:
						links = (("MtA", "MtB", 95),)
					for a, b, loss in links:
						wb.call("link.pin", {"a": a, "b": b, "loss_db": loss})
					wb.call("radio.preset", {"preset": PRESET})
					wb.sim.start(firmware_wait=timedelta(minutes=3))
					if relay:
						verify_flash(nodes / "Relay", candidate)
						wait("Relay banner", lambda: b"=== ZephCore Repeater ===" in console("Relay"))
					if dual:
						for mc_name, mc_peer in (("Alice", mc_alice), ("Bob", mc_bob)):
							verify_flash(nodes / mc_name, mc_image)
							wait(f"{mc_name} banner", lambda n=mc_name: b"Repeater ID:" in console(n))
							for line, reply in (("set radio 869.618,62.5,7,6", b"OK - reboot to apply"),):
								mark = len(console(mc_name))
								mc_peer.console.send(line)
								wait(f"{mc_name} {line}", lambda n=mc_name, m=mark, r=reply: r in console(n)[m:], 60)
							mark = len(console(mc_name))
							mc_peer.console.send("reboot")
							wait(f"{mc_name} reboot", lambda n=mc_name, m=mark: b"Repeater ID:" in console(n)[m:], 120)
							for line, reply in ((f"set name {mc_name}", b"-> OK"), ("time 1788220800", b"OK - clock set")):
								mark = len(console(mc_name))
								mc_peer.console.send(line)
								wait(f"{mc_name} {line}", lambda n=mc_name, m=mark, r=reply: r in console(n)[m:], 60)
					for name in ports:
						verify_flash(nodes / name, image)
						wait(f"{name} radio", lambda: b"SX1262 init success" in console(name))
					if case == "relay":
						# Provision and reboot only after the repeater's startup NodeInfo leaves the air.
						def startup_complete():
							now = wb.sim.state().now_ms
							return any(e.kind == "tx" and e.from_ == "Relay" and e.detail.startswith("88 bytes,")
								and e.at_ms + int(e.detail.split(", ")[1].split()[0]) <= now for e in wb.events.recent(200))
						wait("Relay startup NodeInfo", startup_complete)
					# The region is UNSET on a fresh node: set it, with a fixed key so no key is generated.
					marks = {}
					for index, name in enumerate(ports):
						client = TCPInterface(hostname="127.0.0.1", portNumber=ports[name], timeout=120)
						node = client.localNode
						node.localConfig.security.private_key = bytes([index + 1]) * 32
						node.writeConfig("security")
						node.channels[0].settings.psk = PSK
						node.writeChannel(0)
						marks[name] = len(console(name))
						lora = node.localConfig.lora
						lora.region = config_pb2.Config.LoRaConfig.RegionCode.EU_868
						for field, value in RADIO.items():
							setattr(lora, field, value)
						node.writeConfig("lora")
						client.close()
					for name in ports:
						wait(f"{name} EU_868 reboot", lambda: b"S:B:9" in console(name)[marks[name]:]
							and b"region=EU_868" in console(name)[marks[name]:]
							and b"SX1262 init success" in console(name)[console(name).rfind(b"S:B:9"):])
					for name in ports:
						api[name] = TCPInterface(hostname="127.0.0.1", portNumber=ports[name], timeout=120)
						assert api[name].localNode.localConfig.lora.region == config_pb2.Config.LoRaConfig.RegionCode.EU_868
					num = {name: api[name].myInfo.my_node_num for name in ports}
					if case == "hop_limit_zero":
						start = wb.sim.state().now_ms
						api["MtA"].sendText("ztc-mt-hop0", wantAck=False, hopLimit=0)
						wait("MtA hop0 tx", lambda: any(e.at_ms >= start and e.kind == "tx" and e.from_ == "MtA"
							for e in wb.events.recent(200)), 60)
						tx_ev = next(e for e in wb.events.recent(200) if e.at_ms >= start and e.kind == "tx" and e.from_ == "MtA")
						size = tx_ev.detail.split(",")[0]
						wb.sim.wait_until(timedelta(milliseconds=tx_ev.at_ms + 15000), timeout=timedelta(minutes=2))
						ev = [e for e in wb.events.recent(200) if e.at_ms >= tx_ev.at_ms]
						assert not any(e.kind == "tx" and e.from_ == "Relay" and e.detail.startswith(size + ",") for e in ev), \
							f"Relay forwarded hop_limit=0 frame: {ev}"
						assert not any(t["port"] == ports["MtB"] and t["text"] == "ztc-mt-hop0" for t in texts), \
							f"MtB unexpectedly received hop_limit=0 text: {texts}"
					else:
						if dual:
							# Wait past autonomous startup NodeInfo so both protocols share a quiet channel.
							if wb.sim.state().now_ms < 52000:
								wb.sim.wait_until(timedelta(seconds=52), timeout=timedelta(minutes=2))
							mc_start = wb.sim.state().now_ms
							mark = len(console("Alice"))
							mc_alice.console.send("advert")
							wait("Alice advert", lambda: b"OK - Advert sent" in console("Alice")[mark:], 60)
							# CLI acceptance precedes Alice's actual TX. Start the second protocol at first-hop RX.
							def advert_received():
								ev = [e for e in wb.events.recent(400) if e.at_ms >= mc_start]
								ids = {e.packet_id for e in ev if e.kind == "tx" and e.from_ == "Alice" and e.detail.startswith("116 bytes,")}
								return any(e.kind == "rx" and e.to == "Relay" and e.packet_id in ids for e in ev)
							wait("Alice advert at shared Relay", advert_received, 120)
						mt_directions = (("MtA", "MtB", "ztc-mt-ping"),) if dual else (("MtA", "MtB", "ztc-mt-ping"), ("MtB", "MtA", "ztc-mt-pong"))
						for source, dest, text in mt_directions:
							if relay and source == "MtB":
								# First contact triggers a NodeInfo request and response on the same radio.
								for receiver, sender in (("MtA", "MtB"), ("MtB", "MtA")):
									token = f"Received nodeinfo from=0x{num[sender]:08x}".encode()
									wait(f"{sender} NodeInfo at {receiver}", lambda: token in console(receiver)[marks[receiver]:])
							start = wb.sim.state().now_ms
							# As the official apps send a channel text: with want_ack, so the sender repeats it
							# until it hears it relayed.
							api[source].sendText(text, wantAck=True)
							wait(f"{text} at {dest}", lambda: any(t["port"] == ports[dest] and t["text"] == text
								and t["from"] == num[source] for t in texts))
							if relay:
								check_relayed([e for e in wb.events.recent(200) if e.at_ms >= start], source, dest)
						if dual:
							def mc_relayed():
								ev = [e for e in wb.events.recent(400) if e.at_ms >= mc_start]
								origins = [e for e in ev if e.kind == "tx" and e.from_ == "Alice" and e.detail.startswith("116 bytes,")]
								if not origins:
									return False
								mid = origins[0].message_id
								r_tx = [e for e in ev if e.kind == "tx" and e.from_ == "Relay" and e.message_id == mid]
								b_rx = [e for e in ev if e.kind == "rx" and e.to == "Bob" and e.message_id == mid]
								return bool(r_tx and b_rx)
							wait("Alice->Bob MeshCore advert through shared Relay", mc_relayed, 120)
							ev = [e for e in wb.events.recent(400) if e.at_ms >= mc_start]
							assert not any(e.kind == "rx" and e.from_ == "Alice" and e.to == "Bob" for e in ev)
					if relay:
						relay_log = nodes / "Relay" / "console.log"
						mark = len(relay_log.read_text(errors="replace"))
						peer.console.send("stats-packets")
						stats = expect_json(relay_log, '"recv_errors"', mark, timeout=30)
						(out / "relay-stats.json").write_text(json.dumps(stats, indent=2))
						# The driver counts every completed transmit, the two relayed texts included.
						if case == "hop_limit_zero":
							assert stats["recv_errors"] == 0
						else:
							assert stats["sent"] >= 2
				finally:
					(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(500)], indent=2))
	finally:
		pub.unsubscribe(on_text, "meshtastic.receive.text")
		for client in api.values():
			client.close()
		(out / "texts.json").write_text(json.dumps(texts, indent=2))
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")
