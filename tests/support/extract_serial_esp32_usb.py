"""Extract the RX enable of the ESP32 USB Serial/JTAG driver from its patch.

Usage: extract_serial_esp32_usb.py <0023 patch> <serial_esp32_usb.inc>
"""
import sys
from pathlib import Path

from extract_sx126x_helpers import extract

if __name__ == "__main__":
    Path(sys.argv[2]).write_text(
        extract(Path(sys.argv[1]).read_text(encoding="utf-8"), ("serial_esp32_usb_irq_rx_enable",),
                "drivers/serial/serial_esp32_usb.c"), encoding="utf-8")
