#include "test.h"
#include <zephyr/drivers/lora/zc_lora_timing.h>
#include <cstddef>

namespace {
struct k_work {};
struct k_work_delayable { k_work work; uint32_t remaining; };
struct lora_radio_data { int lock, op, irq_workq; };
struct device { lora_radio_data *data; };
struct lora_modem_config { uint16_t bandwidth, datarate, preamble_len; };
struct masks { unsigned irq_preamble, irq_terminal, irq_header_valid; };
struct lora_radio_zc { bool rx_packet_active; masks *ops; };
constexpr int K_FOREVER = -1, LORA_RADIO_OP_RX = 1;
static int error, aborted;
static std::vector<uint8_t> words;
static void k_mutex_lock(int *lock, int) { CHECK(!*lock); *lock = 1; }
static void k_mutex_unlock(int *lock) { CHECK(*lock); *lock = 0; }
static int write_word(const device *dev, uint8_t word)
{
	CHECK(dev->data->lock);
	words.push_back(word);
	return error;
}
static void lora_radio_op_abort(const device *, int rc) { aborted = rc; }
static int k_work_reschedule_for_queue(int, k_work_delayable *w, uint32_t us)
{
	w->remaining = us;
	return 1;
}
static void k_work_cancel_delayable(k_work_delayable *w) { w->remaining = 0; }
static uint32_t k_work_delayable_remaining_get(k_work_delayable *w) { return w->remaining; }
#define K_USEC(us) (us)
#define CONTAINER_OF(ptr, type, field) ((type *)((char *)(ptr) - offsetof(type, field)))
#define k_work_delayable_from_work(ptr) CONTAINER_OF(ptr, k_work_delayable, work)
#ifndef CONFIG_ZEPHTACORE_MESHTASTIC
#define CONFIG_ZEPHTACORE_MESHTASTIC 1
#endif
#include "../../zephcore/patches/zephyr-new/drivers/lora/native/common/ztc_lr_sync.h"

TEST(lr_window, "ZTC-LRSYNC-001", "Only split preambles use a scaled dual window") {
	ztc_lr_sync s{};
	lora_modem_config mc{62, 7, 32};
	ztc_lr_config(&s, 0x22, &mc);
	CHECK(s.switch_us == 40000 && s.hold_us == 62000);
	mc.bandwidth = 125;
	ztc_lr_config(&s, 0x22, &mc);
	CHECK(s.switch_us == 20000 && s.hold_us == 31000);
	mc.datarate = 8;
	ztc_lr_config(&s, 0x22, &mc);
	CHECK(s.switch_us == 40000);
	ztc_lr_config(&s, 0x12, &mc);
	CHECK(!s.switch_us);
	mc.preamble_len = 16;
	ztc_lr_config(&s, 0x22, &mc);
	CHECK(!s.switch_us);
}

TEST(lr_cycle, "ZTC-LRSYNC-002", "IRQ, restore, cancellation, sleeping radio and failed SPI") {
	words.clear();
	error = aborted = 0;
	lora_radio_data radio{0, 1, 0};
	device dev{&radio};
	masks bits{1, 2, 4};
	lora_radio_zc zc{false, &bits};
	ztc_lr_sync s{};
	s.dev = &dev;
	s.write = write_word;
	lora_modem_config mc{62, 7, 32};
	ztc_lr_config(&s, 0x22, &mc);
	auto fire = [&]() { s.work.remaining = 0; ztc_lr_work(&s.work.work); };
	for (unsigned irq : {3u, 5u, 0u}) {
		CHECK(!ztc_lr_irq(&s, &zc, irq) && s.phase == ZTC_IDLE);
	}
	CHECK(!ztc_lr_irq(&s, &zc, 1));
	s.work.remaining = 10;
	CHECK(!ztc_lr_irq(&s, &zc, 1) && s.work.remaining == 10);
	ztc_lr_work(&s.work.work);
	CHECK(words.empty());
	fire();
	CHECK(words.size() == 1 && words.back() == 0x12 && s.work.remaining == 62000);
	fire();
	CHECK(words.size() == 2 && words.back() == 0x2b && s.phase == ZTC_IDLE);
	CHECK(!ztc_lr_irq(&s, &zc, 1));
	ztc_lr_cancel(&s);
	fire();
	radio.op = 2;
	CHECK(!ztc_lr_irq(&s, &zc, 1));
	fire();
	CHECK(words.size() == 2);
	radio.op = 1;
	error = -5;
	CHECK(!ztc_lr_irq(&s, &zc, 1));
	fire();
	CHECK(aborted == error && s.phase == ZTC_IDLE && !radio.lock);
}

TEST(lr_tx_claim, "ZTC-LRTX-002", "A queued switch or restore cannot write after TX claims the radio") {
	words.clear();
	error = aborted = 0;
	lora_radio_data radio{0, LORA_RADIO_OP_RX, 0};
	device dev{&radio};
	masks bits{1, 2, 4};
	lora_radio_zc zc{false, &bits};
	ztc_lr_sync s{};
	s.dev = &dev;
	s.write = write_word;
	lora_modem_config mc{62, 7, 32};
	constexpr int tx = 2;
	for (bool restore : {false, true}) {
		radio.op = LORA_RADIO_OP_RX;
		ztc_lr_config(&s, 0x22, &mc);
		CHECK(!ztc_lr_irq(&s, &zc, 1) && s.phase == ZTC_WAIT);
		if (restore) {
			s.work.remaining = 0;
			ztc_lr_work(&s.work.work);
			CHECK(s.phase == ZTC_HOLD && words.back() == 0x12);
		}
		auto before = words.size();
		radio.op = tx;
		s.work.remaining = 0;
		ztc_lr_work(&s.work.work);
		CHECK(words.size() == before && !radio.lock && !aborted);
		ztc_lr_config(&s, 0x22, &mc);
		CHECK(s.phase == ZTC_IDLE);
	}
}
}
