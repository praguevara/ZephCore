#include "test.h"
#include <cstdint>

namespace {
enum class SyncKind { MeshCore, Meshtastic, HybridRx };
struct config_t { uint16_t preamble_len; };
struct sx126x_data {
	config_t config;
	uint16_t rx_sync_reg, tx_sync_reg, tx_preamble_len;
	bool gfsk;
	int writes, error;
	uint16_t last;
};
struct device { sx126x_data *data; };
constexpr int SX126X_REG_LORA_SYNC_WORD_MSB = 0x740;
bool SX126X_IS_GFSK(sx126x_data *data) { return data->gfsk; }
int sx126x_set_sync_word(const device *, config_t *) { return -42; }
void sys_put_be16(uint16_t word, uint8_t *buf)
{
	buf[0] = word >> 8;
	buf[1] = word & 255;
}
int sx126x_hal_write_regs(const device *dev, int addr, uint8_t *buf, int len)
{
	if (addr != 0x740 || len != 2) {
		return -1;
	}
	dev->data->writes++;
	dev->data->last = (buf[0] << 8) | buf[1];
	return dev->data->error;
}
#include "ztc_sx_sync.inc"

TEST(sx_dual, "ZTC-SXSYNC-001", "Native TX words and preambles then hybrid RX")
{
	sx126x_data data{};
	device dev{&data};
	data.config.preamble_len = 32;
	data.rx_sync_reg = sx126x_sync_reg(SyncKind::HybridRx);
	data.tx_sync_reg = sx126x_sync_reg(SyncKind::Meshtastic);
	data.tx_preamble_len = 16;
	CHECK(sx126x_apply_sync_word(&dev, true) == 0 && data.last == 0x24b4);
	CHECK(sx126x_tx_preamble(&data) == 16);
	CHECK(sx126x_apply_sync_word(&dev, false) == 0 && data.last == 0x14b4);
	data.tx_sync_reg = sx126x_sync_reg(SyncKind::MeshCore);
	data.tx_preamble_len = 0;
	CHECK(sx126x_apply_sync_word(&dev, true) == 0 && data.last == 0x1424);
	CHECK(sx126x_tx_preamble(&data) == 32);
	CHECK(sx126x_apply_sync_word(&dev, false) == 0 && data.last == 0x14b4);
	CHECK(data.writes == 4);
}

TEST(sx_defaults, "ZTC-SXSYNC-002", "Default sync, GFSK bypass and SPI errors")
{
	sx126x_data data{};
	device dev{&data};
	CHECK(sx126x_apply_sync_word(&dev, false) == -42);
	data.rx_sync_reg = 0x1424;
	data.gfsk = true;
	CHECK(sx126x_apply_sync_word(&dev, false) == 0 && data.writes == 0);
	data.gfsk = false;
	data.error = -5;
	CHECK(sx126x_apply_sync_word(&dev, false) == -5 && data.writes == 1);
}
}
