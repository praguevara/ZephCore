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

from test_relay import verify_flash

# firmware-rak4631-2.7.26.54e0d8d.uf2 from prepare_mt_official.sh, and the
# addresses of setup() and the useSoftDevice flag in its published ELF.
UF2_SHA256 = "34fb3710683494aec9cf7b999a324ac9247beb649549fb7ac19cba9ddb3e8e1b"
NO_SOFTDEVICE = "0x4e960,0x2000687D"
# A 32-byte key keeps channel crypto in software (tiny-aes); the emulated CC310 does not decrypt it.
PSK = bytes(range(1, 33))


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


@pytest.mark.skipif("ZTC_LAB" not in os.environ or "ZTC_MT_OFFICIAL_UF2" not in os.environ,
	reason="requires prepared MeshBench lab and official Meshtastic UF2")
def test_meshtastic_official(monkeypatch, tmp_path):
	pytest.importorskip("meshtastic")
	from meshbench import Board, Workbench
	from meshtastic.protobuf import config_pb2
	from meshtastic.tcp_interface import TCPInterface
	from pubsub import pub

	lab = Path(os.environ["ZTC_LAB"]).resolve()
	image = Path(os.environ["ZTC_MT_OFFICIAL_UF2"]).resolve()
	assert hashlib.sha256(image.read_bytes()).hexdigest() == UF2_SHA256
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
	out = lab / "results" / "mt_official"
	out.mkdir(parents=True, exist_ok=True)
	nodes = cache / "nodefs"
	shutil.copytree(lab / "s140-6.1.1", cache / "softdevice/s140-6.1.1")
	ports = {"MtA": free_port(), "MtB": free_port()}
	monkeypatch.setenv("HOME", str(tmp_path / "home"))
	monkeypatch.setenv("RAK_RENODE", str(emulator))
	monkeypatch.setenv("MESHBENCH_RENODE", str(Path(__file__).with_name("renode")))
	monkeypatch.setenv("MESHBENCH_RENODE_SUPPORT", str(bin_dir / "renode-support"))
	monkeypatch.setenv("ZTC_ZEPHYR_NODES", "")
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
				wb.project.new()
				build = wb.firmware.import_(str(image), "repeater", board=Board.RAK_4631,
					label="mt-official", dialect="none")
				for name, lon in (("MtA", -3.18), ("MtB", -3.17)):
					wb.nodes.place(name, board=Board.RAK_4631, lat=56.19, lon=lon).set_firmware(build, apply=False)
				wb.call("link.pin", {"a": "MtA", "b": "MtB", "loss_db": 95})
				wb.sim.start(firmware_wait=timedelta(minutes=3))
				for name in ports:
					verify_flash(nodes / name, image)
					wait(f"{name} radio", lambda: b"SX1262 init success" in console(name))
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
					node.localConfig.lora.region = config_pb2.Config.LoRaConfig.RegionCode.EU_868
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
				for source, dest, text in (("MtA", "MtB", "ztc-mt-ping"), ("MtB", "MtA", "ztc-mt-pong")):
					api[source].sendText(text)
					wait(f"{text} at {dest}", lambda: any(t["port"] == ports[dest] and t["text"] == text
						and t["from"] == num[source] for t in texts))
				(out / "events.json").write_text(json.dumps([asdict(e) for e in wb.events.recent(200)], indent=2))
	finally:
		pub.unsubscribe(on_text, "meshtastic.receive.text")
		for client in api.values():
			client.close()
		(out / "texts.json").write_text(json.dumps(texts, indent=2))
		for path in nodes.glob("*/*.log"):
			shutil.copyfile(path, out / f"{path.parent.name}-{path.name}")
