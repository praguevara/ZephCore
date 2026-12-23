#include "test.h"
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <zephyr/drivers/lora/zc_lora_timing.h>

namespace {
#include "lora_radio_zc_fakes.h"
} // namespace

TEST(lr_gate_taken, "ZTC-LRGATE-001", "A preamble the interrupt work took keeps the TX gate shut until its header, its end or the grace") {
	for (lora_radio_op op : {LORA_RADIO_OP_RX, LORA_RADIO_OP_RX_DUTY_CYCLE}) {
		Radio r(op);
		r.ops.dc_no_poll = true;  /* the LR families */
		const uint32_t grace = r.ops.preamble_grace_ms(&r.dev);
		CHECK(!lora_radio_zc_is_receiving(&r.dev));
		r.d.zc.preamble_taken_at_ms = atomic_val_t(now_ms);
		chip.log.clear();
		CHECK(lora_radio_zc_is_receiving(&r.dev) && chip.log.empty());  /* no bus access */
		now_ms += grace - 1;
		CHECK(lora_radio_zc_is_receiving(&r.dev));
		now_ms += 1;
		CHECK(!lora_radio_zc_is_receiving(&r.dev));  /* a false preamble lets go */
		r.d.zc.preamble_taken_at_ms = atomic_val_t(now_ms);
		lora_radio_zc_irq_note(&r.dev, SX126X_IRQ_HEADER_VALID);
		now_ms += grace;
		CHECK(lora_radio_zc_is_receiving(&r.dev));   /* the header latch takes over */
		lora_radio_zc_irq_note(&r.dev, SX126X_IRQ_RX_DONE);
		CHECK(!r.d.zc.preamble_taken_at_ms && !lora_radio_zc_is_receiving(&r.dev));
		r.d.zc.preamble_taken_at_ms = atomic_val_t(now_ms);
		lora_radio_zc_rx_reset(&r.dev);
		CHECK(!lora_radio_zc_is_receiving(&r.dev) && r.unlocked());
	}
}
