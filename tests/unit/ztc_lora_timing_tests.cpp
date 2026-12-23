#include "test.h"
#include <zephyr/drivers/lora/zc_lora_timing.h>

// Same derivation as the production call site: floor(2^sf * 1e6 / bw_hz).
static uint32_t sym_us_for(uint8_t sf, uint32_t bw_hz)
{
    return (uint32_t)(((uint64_t)(1U << sf) * 1000000ULL) / bw_hz);
}

TEST(lora_duty_window, "ZTC-LORATIME-001", "RX duty window at SF7 and SF8 on 62.5 kHz sleeps 44 and 46 percent") {
    // P32 D8 margin 5% wake 1500: the operating point S1/S2 pins.
    auto sf7 = zc_lora_rx_duty_window(7, 62500, 32, 8, 5, 1500);
    CHECK(sf7.reason == ZC_LORA_RX_DUTY_OK);
    CHECK(sf7.rx_us == 33262);
    CHECK(sf7.sleep_us == 27684);
    CHECK(sf7.trans_us == 1500);
    auto sf8 = zc_lora_rx_duty_window(8, 62500, 32, 8, 5, 1500);
    CHECK(sf8.reason == ZC_LORA_RX_DUTY_OK);
    CHECK(sf8.rx_us == 65774);
    CHECK(sf8.sleep_us == 56868);
    // The cycle and the sleep fraction the boot line reports.
    CHECK(sf7.rx_us + sf7.sleep_us + sf7.trans_us == 62446);
    CHECK((uint64_t)sf7.sleep_us * 100 / (sf7.rx_us + sf7.sleep_us + sf7.trans_us) == 44);
    CHECK((uint64_t)sf8.sleep_us * 100 / (sf8.rx_us + sf8.sleep_us + sf8.trans_us) == 45);
}

TEST(lora_duty_window_sf6, "ZTC-LORATIME-002", "SF6 needs 12 detect symbols, engages on 62.5 kHz and falls back on 125 kHz") {
    auto sf6 = zc_lora_rx_duty_window(6, 62500, 32, 12, 5, 1500);
    CHECK(sf6.reason == ZC_LORA_RX_DUTY_OK);
    CHECK(sf6.rx_us == 20897);
    CHECK(sf6.sleep_us == 5310);
    // 7 symbols of catch budget at 512 us, derated 5%, is 3405 us: under
    // the 3500 us the 1500 us wake plus its 2000 us floor needs.
    auto sf6_125 = zc_lora_rx_duty_window(6, 125000, 32, 12, 5, 1500);
    CHECK(sf6_125.reason == ZC_LORA_RX_DUTY_WAKE_TOO_LONG);
    CHECK(sf6_125.deaf_us == 3405);
}

TEST(lora_duty_window_fallback, "ZTC-LORATIME-003", "A short preamble or an unconfigured bandwidth rejects instead of dividing") {
    // SF9 keeps the 32 symbol preamble; its catch reserve (2D+1) outgrows a
    // 16 symbol one, so a Meshtastic-forced P16 falls back to continuous RX.
    CHECK(zc_lora_rx_duty_window(9, 62500, 16, 8, 5, 1500).reason == ZC_LORA_RX_DUTY_PREAMBLE_SHORT);
    CHECK(zc_lora_rx_duty_window(9, 62500, 17, 8, 5, 1500).reason == ZC_LORA_RX_DUTY_PREAMBLE_SHORT);
    CHECK(zc_lora_rx_duty_window(9, 62500, 18, 8, 5, 1500).reason == ZC_LORA_RX_DUTY_OK);
    CHECK(zc_lora_rx_duty_window(7, 0, 32, 8, 5, 1500).reason == ZC_LORA_RX_DUTY_PREAMBLE_SHORT);
    // The rejection carries no window for a caller to arm.
    auto rejected = zc_lora_rx_duty_window(9, 62500, 16, 8, 5, 1500);
    CHECK(rejected.rx_us == 0 && rejected.sleep_us == 0 && rejected.trans_us == 1500);
}

TEST(lora_duty_window_complete, "ZTC-LORATIME-004", "Every viable window meets 2R + S >= (P+14) symbols, the DS 13.1.7 completion rule") {
    // A future tuning that grows the sleep fraction by shrinking rx breaks
    // this and gets caught here, not on the air.
    for (uint8_t sf = 5; sf <= 12; ++sf)
        for (uint16_t preamble : {16, 32, 64, 255})
            for (uint16_t detect : {8, 12})
                for (uint32_t margin : {0, 5, 15, 40}) {
                    auto w = zc_lora_rx_duty_window(sf, 62500, preamble, detect, margin, 1500);
                    if (w.reason != ZC_LORA_RX_DUTY_OK) {
                        continue;
                    }
                    uint32_t sym = sym_us_for(sf, 62500);
                    CHECK((uint64_t)2 * w.rx_us + w.sleep_us >= (uint64_t)(preamble + 14) * sym);
                    CHECK(w.rx_us >= (uint32_t)(detect + 1) * sym);          // detection floor
                    CHECK((uint64_t)w.sleep_us + 1500 <= (uint64_t)(preamble - 2 * detect - 1) * sym); // catch
                }
    // Only the 1500 us wake and a 0 % derate reach this across the presets.
    for (uint8_t sf = 5; sf <= 12; ++sf) {
        uint32_t sym = sym_us_for(sf, 62500);
        auto w = zc_lora_rx_duty_window(sf, 62500, 32, 8, 0, 1500);
        CHECK(w.reason == ZC_LORA_RX_DUTY_OK);
        CHECK((uint64_t)2 * w.rx_us + w.sleep_us == (uint64_t)46 * sym);
    }
}

TEST(lr_dual_duty, "ZTC-LRSYNC-003", "SF7 BW62.5 duty request needs the long preamble to sleep") {
	auto dual = zc_lora_rx_duty_window(7, 62500, 16, 8, 5, 6500);
	CHECK(dual.reason == ZC_LORA_RX_DUTY_PREAMBLE_SHORT);
	auto mc = zc_lora_rx_duty_window(7, 62500, 32, 8, 5, 6500);
	CHECK(mc.reason == ZC_LORA_RX_DUTY_OK);
	CHECK(mc.rx_us == 35762 && mc.sleep_us == 22684);
}
