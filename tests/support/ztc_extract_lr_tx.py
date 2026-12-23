"""Compile the LR11xx TX path against the recording bus."""
import sys
from pathlib import Path
from extract_sx126x_helpers import functions

source, output = map(Path, sys.argv[1:])
output.write_text(functions(source.read_text(), (
    "lr11xx_status", "lr11xx_apply_modem_config", "lr11xx_tx_start")))
output.with_name("ztc_lr_irq.inc").write_text(functions(source.read_text(), (
    "lr11xx_status", "op_is_rx", "lr11xx_zc_irq_clear", "lr11xx_irq_get")))
