"""Compile the fork's actual SX126x mapping and driver helpers in host tests."""
import sys
from pathlib import Path

from extract_sx126x_helpers import extract, functions

patch, adapter, output = map(Path, sys.argv[1:])
output.write_text(functions(adapter.read_text(), ("sx126x_sync_reg",)) +
                  extract(patch.read_text(), ("sx126x_apply_sync_word", "sx126x_tx_preamble")))
