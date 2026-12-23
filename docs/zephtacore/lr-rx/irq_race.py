"""Inject one delayed preamble acknowledgement on the LR1110 lab image."""
import argparse
import time
from types import SimpleNamespace
import serial
import probe


def snapshot(rx):
    lines = []
    for command in ("race", "hist", "first", "bank"):
        line = probe.ask(rx, command, timeout=18)
        print(line, flush=True)
        lines.append(line)
    return parse(lines[0])


def parse(line):
    tag, *values = line.split()
    if tag != "X" or len(values) != 16:
        raise ValueError("Expected the IRQ injection image")
    return list(map(int, values))


def verify(before, after, mode):
    if after[15] != before[15] + 1 or after[0]:
        raise RuntimeError("No completed injection")
    if after[4] or after[11] or after[1] != int(mode == "new"):
        raise RuntimeError("Invalid status or mode")
    # RX_DONE, HEADER_ERROR, CRC_ERROR and TIMEOUT are terminal.
    late = after[5] & ~after[2] & 0x4c8
    if not late or not after[8]:
        raise RuntimeError("No late terminal event on DIO1")
    if mode == "old":
        if after[12] & late or after[14]:
            raise RuntimeError("Control did not lose the event")
    elif after[12] & late != late or not after[14]:
        raise RuntimeError("Lost terminal event during selective acknowledgement")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rx")
    parser.add_argument("tx")
    parser.add_argument("--inject", required=True, choices=["old", "new"])
    parser.add_argument("--send", action="store_true")
    args = parser.parse_args()
    with serial.Serial(args.rx, 115200, timeout=.3, exclusive=True) as rx, \
            serial.Serial(args.tx, 115200, timeout=.3, exclusive=True) as tx:
        probe.run(rx, tx, SimpleNamespace(send=None))
        before = snapshot(rx)
        try:
            print(probe.ask(rx, "race " + args.inject), flush=True)
            if args.send:
                probe.run(rx, tx, SimpleNamespace(send="M", delays=[35000]))
            time.sleep(.5)
            after = snapshot(rx)
            verify(before, after, args.inject)
            if args.send:
                matches = probe.run(rx, tx, SimpleNamespace(send="TM", delays=[35000]))
                print("matches", matches)
                snapshot(rx)
                if matches != (2 if args.inject == "new" else 0):
                    raise RuntimeError("Unexpected post-injection reception")
        finally:
            print(probe.ask(rx, "race fix"), flush=True)
