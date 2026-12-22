"""Clean Companion liveness test. Synthetic probes only with --send M1_PORT."""
import argparse
import csv
import json
import secrets
import sys
import time

import serial

from probe import ask, expect


def snapshot(rx):
    core = json.loads(ask(rx, "stats-core"))
    packet = json.loads(ask(rx, "stats-packets"))
    mt = dict(pair.split("=") for pair in ask(rx, "mt.stats").removeprefix("> ").split())
    dc = int(ask(rx, "get dc.restarts").split()[-1])
    return dict(uptime=core["uptime_secs"], recv=packet["recv"], sent=packet["sent"],
                errors=packet["recv_errors"], heard=int(mt["heard"]),
                dropped=int(mt["dropped"]), restarts=dc, flood_rx=packet["flood_rx"],
                direct_rx=packet["direct_rx"], flood_tx=packet["flood_tx"])


def progress(before, after):
    if any(after[k] < before[k] for k in ("uptime", "recv", "sent", "dropped")):
        raise RuntimeError("Counter regression or node restart")
    return after["dropped"] - before["dropped"]


def block(rx, tx, record):
    expect(tx, "board", "ThinkNode M1")
    expect(tx, "get radio", "> 869.618,62.5,7,6")
    status = ask(tx, "lab")
    if not status.startswith("LAB TX "):
        raise RuntimeError("Expected lab transmitter")
    n = int(status.split()[-1])
    hits = 0
    for kind in "MTTM":
        n = n % 255 + 1
        time.sleep(3 + secrets.randbelow(101) / 1000)
        before = record()
        expect(tx, f"lab {kind}{n:03}", "QUEUED")
        deadline = time.monotonic() + 35
        while ask(tx, "lab") != f"LAB TX {n}":
            if time.monotonic() > deadline:
                raise TimeoutError(n)
            time.sleep(.1)
        time.sleep(.4)
        after = record(kind, n, before)
        hits += progress(before, after) > 0
    if not hits:
        raise RuntimeError("Silent MTTM block. Preserve receiver state before TX or reboot.")


def run(args):
    with serial.Serial(args.rx, 115200, timeout=.3, exclusive=True) as rx:
        time.sleep(.5)
        expect(rx, "board", "T1000-E")
        expect(rx, "get radio", "> 869.618,62.5,7,6")
        expect(rx, "get rxduty", "> 1")
        expect(rx, "mt.enable", "> on")
        previous = None
        writer = csv.writer(sys.stdout, lineterminator="\n")

        def record(kind="", n="", before=None, peer=None):
            nonlocal previous
            current = snapshot(rx)
            if args.send:
                current.update({"peer_" + k: peer[k] if peer else "" for k in current.copy()})
            if previous is None:
                writer.writerow(["utc", *current, "probe", "id", "drop_delta"])
            writer.writerow([time.strftime("%FT%TZ", time.gmtime()), *current.values(),
                             kind, n, current["dropped"] - before["dropped"] if before else ""])
            sys.stdout.flush()
            if previous:
                progress(previous, current)
            previous = current
            return current

        start = next_block = time.monotonic()
        while True:
            peer = None
            if args.send:
                with serial.Serial(args.send, 115200, timeout=.3, exclusive=True) as ref:
                    time.sleep(.5)
                    expect(ref, "board", "ThinkNode M1")
                    peer = snapshot(ref)
            record(peer=peer)
            now = time.monotonic()
            if args.send and now >= next_block:
                expect(rx, "mt.enable", "> on")
                expect(rx, "get radio", "> 869.618,62.5,7,6")
                with serial.Serial(args.send, 115200, timeout=.3, exclusive=True) as tx:
                    time.sleep(.5)
                    block(rx, tx, record)
                next_block = now + 1800
            remaining = start + args.seconds - time.monotonic()
            if remaining <= 0:
                return
            time.sleep(min(60, remaining))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rx")
    parser.add_argument("--send", metavar="M1_PORT")
    parser.add_argument("--seconds", type=int, default=0)
    args = parser.parse_args()
    if not 0 <= args.seconds <= 172800:
        parser.error("Use 0 to 172800 seconds")
    run(args)
