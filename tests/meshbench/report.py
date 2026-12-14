"""Summarize observed relay traffic alongside the pytest verdict."""
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET


def summarize(lab):
	print("## RAK4631 · MeshBench")
	print("| Case | pytest | Alice TX | Relays TX | Bob RX | First delivery (engine ms) | Test image SHA-256 |")
	print("|---|---|---:|---:|---:|---:|---|")
	for test in ET.parse(lab / "report.xml").iter("testcase"):
		case = test.attrib["name"].split("[")[-1].rstrip("]")
		result = next((e.tag for e in test if e.tag in ("failure", "error", "skipped")), "passed")
		out = lab / "results" / case
		if result == "skipped" or not (out / "images.json").exists():
			print(f"| {case} | {result} | — | — | — | — | — |")
			continue
		images = json.loads((out / "images.json").read_text())
		if case in ("companion", "interop"):
			print(f"| {case} | {result} | — | — | — | — | `{images['Alice']}` |")
			continue
		digest = images["Relay"]
		sent = forwarded = received = 0
		delay = "—"
		for path in sorted(out.glob("events*.json"), key=lambda p: (len(p.name), p.name)):
			events = json.loads(path.read_text())
			for tx in events:
				if tx["kind"] != "tx" or tx["from_"] != "Alice" or not tx["detail"].startswith("116 bytes,"):
					continue
				sent += 1
				for e in events:
					if e["message_id"] != tx["message_id"]:
						continue
					if e["kind"] == "tx" and e["from_"] in ("Relay", "Relay2"):
						forwarded += 1
					if e["kind"] == "rx" and e["to"] == "Bob":
						received += 1
						if received == 1:
							delay = e["at_ms"] - tx["at_ms"]
		print(f"| {case} | {result} | {sent} | {forwarded} | {received} | {delay} | `{digest}` |")


if __name__ == "__main__":
	summarize(Path(sys.argv[1]))
