"""Offline regression cases for the LR paired USB capture."""
import pytest

from lr_pair_capture import event
from lr_pair_report import BOARDS, compare


def packet(side, t, path=b'', text=b'example'):
	raw = bytes([0x88, 252, 150, 0x15, len(path)]) + path + text
	return dict(node=BOARDS[side], t=t, **event(raw))


def bounds():
	return [dict(node=n, t=t, sent=0, recv=0, recv_errors=0, flood_rx=0, direct_rx=0,
		     heard=0, dropped=0, uptime=t, restarts=0) for n in BOARDS for t in (0,60)]


def test_repeated_payload_is_not_an_absent_message():
	rows = bounds() + [packet(0, 3), packet(1, 3.005), packet(1, 5, b'xx'), packet(1, 6, text=b'other')]
	report, left, right = compare(rows)
	assert report['paired'] == 1 and not left and len(right) == 2
	assert report['per_node'][BOARDS[1]]['exclusive_group_text'] == 1
	assert right[0]['also_seen_by_payload'] and not right[1]['also_seen_by_payload']
	assert right[1]['peer_interval_sent'] == 0
	assert right[0]['snr'] == -1 and right[0]['rssi'] == -106


def test_one_to_one_and_time_bound():
	report, left, right = compare(bounds() + [packet(0, 1), packet(0, 1.1), packet(1, 1), packet(1, 2)])
	assert report['paired'] == 1 and len(left) == len(right) == 1


def test_transport_path_and_invalid_frames():
	frame = b'\x88\x00\x00\x14abcd\x41xyexample'
	assert event(frame)['payload'] == packet(0,1)['payload']
	assert event(frame[:10]) is None
	assert event(b'\x88\x00\x00\x15\xc0abc') is None
	assert event(b'\x81\x00\x00\x15\x00abc') is None


def test_gap_and_reboot_rejected():
	for key, val in [('uptime', -1), ('t', 200)]:
		rows = bounds()
		rows[1][key] = val
		with pytest.raises(ValueError):
			compare(rows)
