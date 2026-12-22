"""One-to-one matching of simultaneous lr_pair_capture JSONL records."""
import json
import sys
from collections import Counter
from statistics import median

BOARDS = ('T1000-E', 'ThinkNode M1')


def compare(rows, tolerance=.25):
	"""Use the common stats interval, excluding partial tails and serial outages."""
	series = [[r for r in rows if r['node'] == name] for name in BOARDS]
	samples = [[r for r in side if 'recv' in r] for side in series]
	if min(map(len, samples)) < 2:
		raise ValueError('Need two complete samples on both boards')
	if any(abs(samples[0][j]['t'] - samples[1][j]['t']) > 3 for j in (0,-1)):
		raise ValueError('Unaligned endpoints')
	start = max(s[0]['t'] for s in samples)
	end = min(s[-1]['t'] for s in samples)
	if end <= start or any(b['t'] - a['t'] > 65 or b['t'] <= a['t'] or b['recv'] < a['recv']
			       for s in samples for a,b in zip(s,s[1:])):
		raise ValueError('Interrupted capture')
	frames = [[r.copy() for r in side if 'wire' in r and start <= r['t'] < end] for side in series]
	left, right = frames
	unmatched = list(right)
	pairs = []
	only = []
	for a in left:
		b = min((b for b in unmatched if b['wire'] == a['wire'] and abs(b['t']-a['t']) <= tolerance),
			key=lambda b: abs(b['t']-a['t']), default=None)
		if b is None:
			only.append(a)
		else:
			pairs.append((a,b))
			unmatched.remove(b)
	report = dict(seconds=round(end-start,2), paired=len(pairs), per_node={})
	if pairs:
		report['median_abs_ms'] = round(median(abs(a['t']-b['t']) for a,b in pairs)*1000,2)
		report['median_rssi_T_minus_M'] = median(a['rssi']-b['rssi'] for a,b in pairs)
	for i, missing in enumerate((only, unmatched)):
		first,last = samples[i][0],samples[i][-1]
		delta = {k:last[k]-first[k] for k in ('sent','recv','recv_errors','flood_rx','direct_rx')}
		for field in ('heard','dropped','uptime','restarts'):
			points = [r for r in series[i] if field in r]
			if len(points) != len(samples[i]):
				raise ValueError('Incomplete counters')
			if any(b[field] < a[field] for a,b in zip(points,points[1:])):
				raise ValueError('Counter regression')
			delta[field] = points[-1][field] - points[0][field]
		other = {r['payload'] for r in frames[1-i]}
		for frame in missing:
			frame['also_seen_by_payload'] = frame['payload'] in other
			for key in ('recv_errors', 'restarts', 'sent'):
				points = [r for r in series[1-i] if key in r]
				for a,b in zip(points,points[1:]):
					if a['t'] <= frame['t'] < b['t']:
						frame['peer_interval_'+key] = b[key] - a[key]
						break
		exclusive = {r['payload'] for r in missing} - other
		report['per_node'][BOARDS[i]] = dict(delta=delta, logged=len(frames[i]),
			mc_gap=delta["flood_rx"]+delta["direct_rx"]-len(frames[i]), only=len(missing), unique=len({r['payload'] for r in frames[i]}),
			exclusive=len(exclusive), exclusive_group_text=len({r['payload'] for r in missing
				if r['payload'] in exclusive and r['kind']==5}),
			only_by_type=dict(Counter(r['kind'] for r in missing)))
	return report, only, unmatched


if __name__ == '__main__':
	with open(sys.argv[1]) as f:
		report, a, b = compare([json.loads(line) for line in f])
	print(json.dumps(report,indent=2))
	for row in a + b:
		print(json.dumps(row))
