"""Private LR1110 lab. Install pyserial. No RF without explicit --send."""
import argparse
import csv
import secrets
import sys
import time

import serial


def ask(port, command, timeout=4):
    port.write((command + "\r").encode())
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        line = port.readline()
        if b"  -> " in line:
            return line.split(b"  -> ", 1)[1].strip().decode()
    raise TimeoutError(command)


def expect(port, command, expected):
    result = ask(port, command)
    if result != expected:
        raise RuntimeError((command, result, expected))


def sample(rx):
    tag, *values = ask(rx, "bank").split()
    if tag != "RX" or len(values) != 7:
        raise ValueError(values)
    return list(map(int, values))


def run(rx, tx, args):
    time.sleep(0.5)
    expect(rx, "board", "T1000-E")
    expect(tx, "board", "ThinkNode M1")
    for port in (rx, tx):
        expect(port, "get radio", "> 869.618,62.5,7,6")
    expect(rx, "get rxduty", "> 1")
    expect(rx, "mt.enable", "> on")
    if not ask(tx, "lab").startswith("LAB TX "):
        raise RuntimeError("Missing lab TX firmware")
    print(sample(rx), file=sys.stderr)
    if not args.send:
        return
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow("delay_us,protocol,id,mode,rx_us,sleep_us,switches,restarts,match".split(","))
    n = secrets.randbelow(255)
    matches = 0
    for delay in args.delays:
        expect(rx, f"dcus {delay}", f"DC {delay}")
        for kind in args.send:
            n = n % 255 + 1
            time.sleep(3 + secrets.randbelow(100) / 1000)
            before = sample(rx)
            if before[0] != 2 or before[2] <= 0:
                raise RuntimeError("Duty cycle inactive")
            expect(tx, f"lab {kind}{n:03}", "QUEUED")
            deadline = time.monotonic() + 35
            while ask(tx, "lab") != f"LAB TX {n}":
                if time.monotonic() > deadline:
                    raise TimeoutError(n)
                time.sleep(0.1)
            time.sleep(0.18)
            after = sample(rx)
            word = 0x12 if kind == "M" else 0x2B
            ok = after[5] > before[5] and after[3:5] == [word, n]
            restarts = int(ask(rx, "get dc.restarts").split()[-1])
            matches += int(ok)
            writer.writerow([delay, kind, n, *after[:3], after[6] - before[6], restarts, int(ok)])
            sys.stdout.flush()
    return matches


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rx")
    parser.add_argument("tx")
    parser.add_argument("--delays", nargs="+", type=int, default=[35000])
    parser.add_argument("--send", help="M for MeshCore, T for Meshtastic, e.g. MTMT")
    args = parser.parse_args()
    if args.send and (set(args.send) - set("MT") or len(args.send) * len(args.delays) > 255):
        parser.error("Use M/T, at most 255 probes")
    with serial.Serial(args.rx, 115200, timeout=0.3, exclusive=True) as rx, \
            serial.Serial(args.tx, 115200, timeout=0.3, exclusive=True) as tx:
        run(rx, tx, args)
