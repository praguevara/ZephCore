"""One radio per run, set on every node's firmware and on the MeshBench engine."""
import json
import os
from pathlib import Path

# MHz, kHz, SF, CR denominator. Named as in MeshBench 0.5.0 (internal/world/scenario/presets.go),
# except FAST, which is not a mesh preset.
FAST = "Lab 500 kHz"
RADIOS = {
	"Portugal 868": (869.618, 62.5, 7, 6),
	"EU/UK (Narrow)": (869.618, 62.5, 8, 8),
	FAST: (869.618, 500, 7, 5),
}
PRESET = os.environ.get("ZTC_RADIO_PRESET") or "Portugal 868"
if PRESET not in RADIOS:
	raise ValueError(f"ZTC_RADIO_PRESET={PRESET!r}: one of {sorted(RADIOS)}")


def params(radio=PRESET):
	return "{},{},{},{}".format(*RADIOS[radio])


def tempradio(radio=PRESET):
	# Two hours of the firmware's own clock, longer than any case.
	return f"tempradio {params(radio)},120"


def apply_engine(wb, placed, out, radio=PRESET):
	"""Set the engine's radio, after placing every node and before pinning links.

	The engine takes airtime and TxDone from here, not from the modulation the firmware sets.
	"""
	if radio == FAST:
		# radio.preset has no such entry: the saved project is the only way to state one.
		mhz, khz, sf, cr = RADIOS[radio]
		path = wb.call("project.save", {"name": "radio"})["path"]
		project = json.loads(Path(path).read_text())
		for node in project["nodes"]:
			node["Radio"] = {"CentreHz": mhz * 1e6, "BandwidthHz": khz * 1e3, "SpreadFactor": sf, "CodingRate": cr - 4}
		Path(path).write_text(json.dumps(project))
		reply = wb.call("project.open", {"path": path})
	else:
		reply = wb.call("radio.preset", {"preset": radio})
	assert reply["nodes"] == placed, reply
	(out / "radio.json").write_text(json.dumps({"preset": radio, "engine_nodes": placed,
		"firmware": params(radio)}, indent=2))
