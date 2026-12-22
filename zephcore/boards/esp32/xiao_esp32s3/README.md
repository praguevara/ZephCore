# Seeed XIAO ESP32-S3 + Wio-SX1262

## Battery voltage (optional build)

The XIAO ESP32-S3 has no battery sense, so the stock build reports `battery 0mV`. The `battery` build
variant (`battery_d0.conf` + `battery_d0.overlay`) reads the cell on **D0 (GPIO1, ADC1 channel 0)** through an
external divider. Build it only for a kit with the divider soldered: without it D0 floats and the reading is
not a voltage.

Wiring, all on the XIAO's own pads (back side):

```
BAT+ ──[ 4.7k ]──┬──[ 4.7k ]── BAT-
                 └── D0
```

- BAT+ / BAT- are the two battery pads next to the USB-C port.
- The Wio-SX1262 B2B kit does not route its header holes (D5, GND, ...) to the XIAO pads. Solder the divider
  to the XIAO pads, not to the Wio.
- The divider draws about 0.45 mA continuously at 4.2 V, also while the board sleeps.
- D5 (GPIO6) was tried first and sat near 3.2 V on the bench unit even with the divider midpoint at 1.9 V,
  so it is not used.

Build with `-DEXTRA_CONF_FILE=boards/esp32/xiao_esp32s3/battery_d0.conf`; the overlay is paired by name.
Check with `get z.info` (the `battery` field refreshes every 10 s).

## Calibration

The default multiplier is `8800` (1100 mV reference x 4 gain x 2). Resistor and ADC tolerance move it by
about 1%, so calibrate your own unit against a multimeter:

```
set adc.multiplier target <mV>
```

where `<mV>` is what the multimeter reads. `set adc.multiplier 0` returns to the default of the build.

## Tested

One XIAO ESP32-S3 + Wio-SX1262 (B2B kit), repeater build, on a LiPo cell: 4022 mV measured and 4026 mV
reported at multiplier 8890, 4081 mV measured and 4089 mV reported later. Not tested on other units or
divider values, and the stock (unmodified) kit was not tested with this variant.
