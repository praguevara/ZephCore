"""Log passive LR1110 diagnostic counters. RF only via probe.py --send."""
import argparse
import csv
import sys
import time
import serial
import probe

fields = ("ms edges last_edge irq pre valid header_err timeout done busy_fail "
          "opcode fail_irq fail_ms fail_dio recover arms switch_age crc read_fail").split()


def read_hist(port):
    start = time.monotonic()
    data = probe.ask(port, "hist", timeout=18).split()
    if data[0] != "H" or len(data) != len(fields) + 1:
        raise ValueError("Unexpected trace firmware")
    return [int((time.monotonic() - start) * 1000), *map(int, data[1:])]


def monitor(port, seconds, period):
    probe.expect(port, "board", "T1000-E")
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["utc", "usb_ms", *fields])
    end = time.monotonic() + seconds
    while True:
        writer.writerow([time.strftime("%FT%TZ", time.gmtime()), *read_hist(port)])
        sys.stdout.flush()
        remaining = end - time.monotonic()
        if remaining <= 0:
            return
        time.sleep(min(period, remaining))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port")
    parser.add_argument("--seconds", type=int, default=0)
    parser.add_argument("--period", type=int, default=60)
    args = parser.parse_args()
    if args.seconds < 0 or args.period <= 0:
        parser.error("Use a nonnegative duration and a positive period")
    with serial.Serial(args.port, 115200, timeout=0.3, exclusive=True) as rx:
        time.sleep(0.5)
        monitor(rx, args.seconds, args.period)
