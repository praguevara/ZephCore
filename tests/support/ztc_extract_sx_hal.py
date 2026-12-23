"""Compile the SX126x HAL functions of patch 0003 in host tests."""
import re
import sys
from pathlib import Path

from extract_sx126x_helpers import extract

DRIVER = "drivers/lora/native/sx126x/"
DIO1 = ("sx126x_hal_dio1_irq_enable",)
BUSY = ("sx126x_hal_wake_edge", "sx126x_hal_wait_busy", "sx126x_hal_wakeup")

patch, output = Path(sys.argv[1]).read_text(), Path(sys.argv[2])
# The context of a hunk can end on a function's last return, before its brace.
patch = re.sub(r"(\n \treturn 0;\n)(?=@@ )", r"\1 }\n", patch)
output.write_text(extract(patch, BUSY, DRIVER + "sx126x_hal_common.c"))
output.with_name("ztc_sx_dio1.inc").write_text(extract(patch, DIO1, DRIVER + "sx126x_hal.c"))
