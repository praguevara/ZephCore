"""Log the stability image. Only --send with a TX port enables RF probes."""
import argparse
import contextlib
import csv
import sys
import time
from types import SimpleNamespace

import serial

import monitor
import probe


def run(rx, args, output):
    time.sleep(0.6)
    probe.expect(rx, "board", "T1000-E")
    probe.expect(rx, "mt.enable", "> on")
    probe.expect(rx, "get rxduty", "> 1")
    if probe.sample(rx)[0] != 2:
        raise RuntimeError("RX duty not armed")
    start = time.monotonic()
    next_block = 0
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["utc", "usb_ms", *monitor.fields, "defer", "bursts", "mode"])
    previous = None
    while True:
        sample = monitor.read_hist(rx)
        counters = dict(zip(monitor.fields, sample[1:]))
        floor = probe.ask(rx, "floors", timeout=18).split()
        if len(floor) != 4 or floor[0] != "R" or floor[-1] != "3":
            raise RuntimeError("Expected stability image in mode 3")
        writer.writerow([time.strftime("%FT%TZ", time.gmtime()), *sample, *floor[1:]])
        sys.stdout.flush()
        if previous is not None and counters["ms"] < previous:
            raise RuntimeError("Uptime regressed")
        previous = counters["ms"]
        if any(counters[k] for k in ("busy_fail", "recover", "read_fail")):
            print(probe.ask(rx, "first", timeout=18), file=sys.stderr)
            raise RuntimeError("Driver fault recorded")
        elapsed = time.monotonic() - start
        if output is not None and elapsed >= next_block:
            with serial.Serial(args.send, 115200, timeout=0.3, exclusive=True) as tx:
                print("Block", next_block, file=sys.stderr)
                with contextlib.redirect_stdout(output):
                    matches = probe.run(rx, tx, SimpleNamespace(send="MTTM", delays=[35000]))
            if matches == 0:
                after = monitor.read_hist(rx)
                writer.writerow([time.strftime("%FT%TZ", time.gmtime()), *after,
                                 *probe.ask(rx, "floors", timeout=18).split()[1:]])
                sys.stdout.flush()
                print(probe.ask(rx, "first", timeout=18), file=sys.stderr)
                edges = after[1 + monitor.fields.index("edges")]
                reason = "no IRQ edges" if edges == counters["edges"] else "IRQ activity"
                raise RuntimeError(f"No matching MTTM probes ({reason})")
            next_block += 1800
        if elapsed >= args.seconds:
            break
        time.sleep(30)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rx")
    parser.add_argument("--seconds", type=int, default=10800)
    parser.add_argument("--send", metavar="TX")
    parser.add_argument("--probes", metavar="CSV")
    args = parser.parse_args()
    if bool(args.send) != bool(args.probes) or not 0 <= args.seconds <= 172800:
        parser.error("Use --send and --probes together. Duration is 0 to 172800 seconds.")
    with contextlib.ExitStack() as stack:
        rx = stack.enter_context(serial.Serial(args.rx, 115200, timeout=0.3, exclusive=True))
        output = stack.enter_context(open(args.probes, "x")) if args.send else None
        run(rx, args, output)
