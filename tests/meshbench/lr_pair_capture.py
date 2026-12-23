"""Passive USB Companion comparison. No message reads, channel changes or RF sends."""
import hashlib
import json
import struct
import secrets
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed


# Compare final flood hops within this session without storing the relay's identifier.
SESSION = secrets.token_bytes(16)


def digest(data):
	return hashlib.sha256(data).hexdigest()[:16]


def event(frame):
	if len(frame) < 5 or frame[0] != 0x88:
		return None
	raw = frame[3:]
	path = 5 if raw[0] & 3 in (0, 3) else 1
	if len(raw) <= path or raw[0] >> 6 > 1 or raw[path] >> 6 == 3:
		return None
	hops = raw[path] & 63
	width = 1 + (raw[path] >> 6)
	start = path + 1 + hops * width
	if start >= len(raw) or start - path - 1 > 64:
		return None
	kind = (raw[0] >> 2) & 15
	snr, rssi = struct.unpack('bb', frame[1:3])
	relay = digest(SESSION + raw[start-width:start]) if hops and raw[0] & 3 in (0,1) else None
	return dict(relay=relay, wire=digest(raw), payload=digest(bytes([kind]) + raw[start:]), kind=kind,
		    hops=hops, route=raw[0] & 3, size=len(raw), snr=snr/4, rssi=rssi)


def listen(port, name, start, end, stop):
	from test_channel_echo_hil import Companion
	node = Companion(port)
	def log(**data):
		print(json.dumps(dict(t=time.time(), node=name, **data)), flush=True)
	try:
		if node.cli('board') != name or node.cli('get radio') != '> 869.618,62.5,7,6':
			raise ValueError('Unexpected board or profile')
		if name == 'T1000-E' and node.cli('get rxduty') != '> 1':
			raise ValueError('Duty cycle preference disabled')
		if node.cli('mt.enable') != '> on':
			raise ValueError('Dual radio disabled')
		next_sample = start
		while not stop.is_set() and time.monotonic() < end:
			if time.monotonic() >= next_sample:
				next_sample += 60
				for key in ('stats-packets', 'mt.stats', 'stats-core', 'get dc.restarts'):
					cmd = b'B' + key.encode()
					node.port.write(b'<' + struct.pack('<H', len(cmd)) + cmd)
					for frame in node.frames(3):
						if frame[0] == 29:
							value = frame[1:].decode()
							if key == 'stats-packets':
								stats = json.loads(value)
								log(**{k: stats[k] for k in ('sent','recv','recv_errors','flood_rx','direct_rx')})
							elif key == 'mt.stats':
								fields = dict(x.split('=') for x in value.removeprefix('> ').split())
								log(heard=int(fields['heard']), dropped=int(fields['dropped']))
							elif key == 'stats-core':
								log(uptime=json.loads(value)['uptime_secs'])
							else:
								log(restarts=int(value.split()[-1]))
							break
						if (item := event(frame)):
							log(**item)
					else:
						raise TimeoutError(key)
			for frame in node.frames(min(1, min(next_sample, end)-time.monotonic())):
				if (item := event(frame)):
					log(**item)
	finally:
		stop.set()
		node.close()


if __name__ == '__main__':
	start = time.monotonic() + 2
	end = start + int(sys.argv[3])
	stop = threading.Event()
	with ThreadPoolExecutor(2) as pool:
		jobs = [pool.submit(listen, port, name, start, end, stop)
			for port,name in zip(sys.argv[1:3], ('T1000-E','ThinkNode M1'))]
		try:
			for job in as_completed(jobs):
				job.result()
		finally:
			stop.set()
