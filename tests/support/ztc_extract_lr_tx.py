"""Compile the LR11xx TX path against the recording bus."""
import sys
from pathlib import Path
from extract_sx126x_helpers import functions

source, output = map(Path, sys.argv[1:])
output.write_text(functions(source.read_text(), (
    "lr11xx_status", "lr11xx_apply_modem_config", "lr11xx_tx_start")))
