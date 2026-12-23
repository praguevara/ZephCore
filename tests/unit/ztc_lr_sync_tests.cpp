#include "test.h"
#include <zephyr/drivers/lora/zc_lora_timing.h>
#include <cstddef>
#include <zephyr/drivers/lora/ztc_lr_duty.h>

namespace {
struct k_work {};
struct k_work_delayable { k_work work; uint32_t remaining; };
struct lora_radio_data { int lock, op, irq_workq; };
struct device { lora_radio_data *data; };
struct lora_modem_config { uint16_t bandwidth, datarate, preamble_len; };
using atomic_val_t = long;
using atomic_t = atomic_val_t;
static atomic_val_t atomic_get(const atomic_t *a) { return *a; }
static void atomic_set(atomic_t *a, atomic_val_t v) { *a = v; }
static uint32_t now_ms = 1000;
static uint32_t k_uptime_get_32() { return now_ms; }
static uint32_t grace(const device *) { return 82; }
struct masks { unsigned irq_preamble, irq_terminal, irq_header_valid; uint32_t (*preamble_grace_ms)(const device *) = grace; };
struct lora_radio_zc { bool rx_packet_active; masks *ops; atomic_t preamble_taken_at_ms = 0; };
constexpr int K_FOREVER = -1, LORA_RADIO_OP_NONE = 0, LORA_RADIO_OP_RX = 1, LORA_RADIO_OP_RX_DUTY_CYCLE = 6;
static int error, recovered;
static std::vector<uint8_t> words;
static void k_mutex_lock(int *lock, int) { CHECK(!*lock); *lock = 1; }
static void k_mutex_unlock(int *lock) { CHECK(*lock); *lock = 0; }
static int write_word(const device *dev, uint8_t word)
{
	CHECK(dev->data->lock);
	words.push_back(word);
	return error;
}
static void recover_chip(const device *) { recovered++; }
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
	error = recovered = 0;
	lora_radio_data radio{0, 1, 0};
	device dev{&radio};
	masks bits{1, 2, 4};
	lora_radio_zc zc{false, &bits};
	ztc_lr_sync s{};
	s.dev = &dev;
	s.write = write_word;
	s.recover = recover_chip;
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
	CHECK(recovered == 1 && s.phase == ZTC_IDLE && !radio.lock);  /* the reception goes on */
}

TEST(lr_tx_claim, "ZTC-LRTX-002", "A queued switch or restore cannot write after TX claims the radio") {
	words.clear();
	error = recovered = 0;
	lora_radio_data radio{0, LORA_RADIO_OP_RX, 0};
	device dev{&radio};
	masks bits{1, 2, 4};
	lora_radio_zc zc{false, &bits};
	ztc_lr_sync s{};
	s.dev = &dev;
	s.write = write_word;
	s.recover = recover_chip;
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
		CHECK(words.size() == before && !radio.lock && !recovered);
		ztc_lr_config(&s, 0x22, &mc);
		CHECK(s.phase == ZTC_IDLE);
	}
}

TEST(lr_duty, "ZTC-LRSYNC-004", "D5 covers both preambles and switches once per acquisition") {
	auto window = ztc_lr_window(7, 62500, 16, 32, 8, 5, 6500);
	CHECK(window.rx_us == 45490 && window.sleep_us == 3228);
	CHECK(!ztc_lr_window(7, 62500, 16, 16, 8, 5, 6500).sleep_us);
	CHECK(!ztc_lr_window(8, 62500, 16, 32, 8, 5, 6500).sleep_us);
	CHECK(!ztc_lr_window(7, 125000, 16, 32, 8, 5, 6500).sleep_us);
	CHECK(!ztc_lr_window(7, 62500, 16, 32, 8, 5, 8000).sleep_us);
	words.clear();
	error = recovered = 0;
	lora_radio_data radio{0, LORA_RADIO_OP_RX_DUTY_CYCLE, 0};
	device dev{&radio};
	masks bits{1, 2, 4};
	lora_radio_zc zc{false, &bits};
	ztc_lr_sync s{};
	s.dev = &dev;
	s.write = write_word;
	s.recover = recover_chip;
	s.switch_us = 40000;
	CHECK(!ztc_lr_irq(&s, &zc, 1) && s.phase == ZTC_IDLE);
	s.duty_us = 35000;
	CHECK(!ztc_lr_irq(&s, &zc, 1) && s.work.remaining == 35000);
	s.work.remaining = 0;
	ztc_lr_work(&s.work.work);
	CHECK(words.size() == 1 && words.back() == 0x12 && s.phase == ZTC_IDLE);
}

extern "C" int ztc_lr_inject(unsigned late, unsigned *out);
TEST(lr_irq, "ZTC-LRSYNC-005", "A terminal IRQ arriving after the preamble snapshot survives ClearIrq") {
	for (unsigned late : {0x440u, 0x400u, 0x40u, 8u, 0x20u, 0x88u}) {
		unsigned out[5]{};
		CHECK(!ztc_lr_inject(late, out));
		CHECK(out[0] == 16 && out[1] == late && out[2] == late);
		CHECK(!out[3] && out[4] == 1);
	}
}

extern "C" int ztc_lr_irq_failure(int op, bool standby, unsigned fault, bool busy, unsigned *out);
TEST(lr_irq_failure, "ZTC-LRSYNC-006", "A failed IRQ pass claims no acquisition and never ends the reception") {
	constexpr int tx = 3, rx = 5, duty = 6;
	unsigned out[4];
	/* Calls of a first preamble in the duty cycle: status, standby, clear, SetRx. Once the
	 * standby was sent the chip may be out of RX, so it is reset and re-armed. */
	for (unsigned fault = 1; fault <= 4; ++fault) {
		CHECK(ztc_lr_irq_failure(duty, false, fault, false, out) == 0);
		CHECK(!out[0] && out[1] == (fault > 1) && !out[2]);
	}
	/* Continuous: the chip still listens. The bit stays, DIO1 high, for irq_rearm(). */
	for (unsigned fault = 1; fault <= 2; ++fault) {
		CHECK(ztc_lr_irq_failure(rx, false, fault, false, out) == 0);
		CHECK(!out[0] && !out[1] && out[3] == 16);
	}
	/* BUSY stuck: only a reset brings the chip back. */
	for (int op : {rx, duty}) {
		CHECK(ztc_lr_irq_failure(op, false, 1, true, out) == 0 && out[1] == 1);
	}
	/* Not a reception under way: the caller still gets the error. */
	CHECK(ztc_lr_irq_failure(tx, false, 1, false, out) == -5 && !out[1]);
	CHECK(ztc_lr_irq_failure(rx, true, 1, false, out) == -5 && !out[1]);
}

TEST(lr_preamble_taken, "ZTC-LRSYNC-007", "A preamble taken on DIO1 is stamped once per grace, never with its header or end") {
	lora_radio_data radio{0, LORA_RADIO_OP_RX, 0};
	device dev{&radio};
	masks bits{1, 2, 4};
	lora_radio_zc zc{false, &bits};
	ztc_lr_sync s{};
	s.dev = &dev;
	s.write = write_word;
	lora_modem_config mc{62, 7, 32};
	ztc_lr_config(&s, 0x22, &mc);
	for (unsigned irq : {0u, 2u, 3u, 5u}) CHECK(!ztc_lr_irq(&s, &zc, irq) && !zc.preamble_taken_at_ms);
	now_ms = 2000;
	CHECK(!ztc_lr_irq(&s, &zc, 1) && zc.preamble_taken_at_ms == 2000);
	now_ms = 2081;
	CHECK(!ztc_lr_irq(&s, &zc, 1) && zc.preamble_taken_at_ms == 2000);
	now_ms = 2082;
	CHECK(!ztc_lr_irq(&s, &zc, 1) && zc.preamble_taken_at_ms == 2082);
	ztc_lr_config(&s, 0x12, &mc);  /* no dual RX: the sticky bit is polled as before */
	zc.preamble_taken_at_ms = 0;
	CHECK(!ztc_lr_irq(&s, &zc, 1) && !zc.preamble_taken_at_ms);
}

TEST(lr_cad_probe_rx, "ZTC-LRSYNC-008", "A CAD probe that stays in RX drops the switch the CAD cut short") {
	words.clear();
	error = recovered = 0;
	lora_radio_data radio{0, LORA_RADIO_OP_RX, 0};
	device dev{&radio};
	masks bits{1, 2, 4};
	lora_radio_zc zc{false, &bits};
	ztc_lr_sync s{};
	s.dev = &dev;
	s.write = write_word;
	s.recover = recover_chip;
	lora_modem_config mc{62, 7, 32};
	constexpr int cad = 9;
	ztc_lr_config(&s, 0x22, &mc);
	radio.lock = 1;
	CHECK(!ztc_lr_cad_rx(&s, nullptr) && words.empty());  /* nothing pending: no bus access */
	radio.lock = 0;
	for (bool held : {false, true}) {
		radio.op = LORA_RADIO_OP_RX;
		CHECK(!ztc_lr_irq(&s, &zc, 1));
		s.work.remaining = 0;
		if (held) ztc_lr_work(&s.work.work);     /* on 0x12, waiting to go back */
		radio.op = cad;
		s.work.remaining = 0;
		ztc_lr_work(&s.work.work);               /* expires during the CAD */
		CHECK(s.phase != ZTC_IDLE);
		radio.lock = 1;
		CHECK(!ztc_lr_cad_rx(&s, nullptr) && s.phase == ZTC_IDLE && words.back() == 0x2b);
		radio.lock = 0;
		radio.op = LORA_RADIO_OP_RX;
		CHECK(!ztc_lr_irq(&s, &zc, 1) && s.phase == ZTC_WAIT);  /* the next preamble switches */
		ztc_lr_cancel(&s);
	}
	/* Duty cycle: an acquisition cut short, switched or not, starts afresh too. */
	bool acquired = false;
	radio.lock = 1;
	words.clear();
	CHECK(!ztc_lr_cad_rx(&s, &acquired) && words.empty());
	acquired = true;
	CHECK(!ztc_lr_cad_rx(&s, &acquired) && !acquired && words.size() == 1 && words.back() == 0x2b);
	/* Meshtastic switched off during that acquisition: the MeshCore word stays. */
	acquired = true;
	ztc_lr_config(&s, 0x12, &mc);
	CHECK(!ztc_lr_cad_rx(&s, &acquired) && words.size() == 1);
	CHECK(!recovered);
}
}
