"""Inject one delayed preamble acknowledgement on the LR1110 lab image."""
import argparse
import time
from types import SimpleNamespace
import serial
import probe

def snapshot(rx):
    for command in ("race", "hist", "first", "bank"):
        print(probe.ask(rx, command, timeout=18), flush=True)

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
        snapshot(rx)
        try:
            print(probe.ask(rx, "race " + args.inject), flush=True)
            if args.send:
                probe.run(rx, tx, SimpleNamespace(send="M", delays=[35000]))
            time.sleep(.5)
            snapshot(rx)
            if args.send:
                print("matches", probe.run(rx, tx, SimpleNamespace(send="TM", delays=[35000])))
                snapshot(rx)
        finally:
            print(probe.ask(rx, "race fix"), flush=True)
