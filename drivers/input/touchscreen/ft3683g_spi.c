// SPDX-License-Identifier: GPL-2.0-only
/*
 * FocalTech FT3683G SPI touchscreen driver for Nothing Phone (3a) Lite.
 * Uses the FocalTech SPI v2 framed protocol with Kermit CRC-16 verification.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/platform_data/spi-mt65xx.h>
#include <linux/spi/spi.h>

#define FTS_SPI_RETRY_COUNT		3
#define FTS_CS_HIGH_DELAY_US		150
#define FTS_SPI_DUMMY_BYTES		3
#define FTS_SPI_HEADER_LEN		7
#define FTS_MAX_BUS_BUF			256

#define FTS_CMD_WRITE			0x00
#define FTS_CMD_READ_CRC		(0x80 | 0x20)

#define FTS_REG_TOUCH_DATA		0x01
#define FTS_REG_CHIP_ID_H		0xA3
#define FTS_REG_CHIP_ID_L		0x9F
#define FTS_REG_POWER_MODE		0xA5
#define FTS_POWER_MODE_SLEEP		0x03
#define FTS_REG_FW_VER			0xA6
#define FTS_REG_VENDOR_ID		0xA8

#define FT3683G_CHIP_ID_H		0x56
#define FT3683G_CHIP_ID_L		0x72

#define FTS_MAX_TOUCH_POINTS		10
#define FTS_ONE_TCH_LEN_V1		6
#define FTS_ONE_TCH_LEN_V2		8
#define FTS_TOUCH_DATA_LEN_V2		(FTS_MAX_TOUCH_POINTS * FTS_ONE_TCH_LEN_V2 + 4)

#define FTS_TOUCH_ETYPE_DEFAULT		0x00
#define FTS_TOUCH_ETYPE_V2		0x02

#define FTS_FLAG_DOWN			0x00
#define FTS_FLAG_UP			0x01
#define FTS_FLAG_CONTACT		0x02

struct ft3683g_ts {
	struct spi_device *spi;
	struct mtk_chip_config mtk_cfg;
	struct input_dev *input;
	struct touchscreen_properties prop;
	struct regulator *vdd;
	struct gpio_desc *dvdd_gpio;
	struct gpio_desc *reset_gpio;
	struct mutex bus_lock;
	u8 *tx_buf;
	u8 *rx_buf;
	u8 *touch_buf;
	u32 max_touches;
	unsigned long active_slots;
};

static u16 ft3683g_crc_kermit(const u8 *data, size_t len)
{
	u16 crc = 0xffff;
	size_t i;
	int j;

	for (i = 0; i < len; i++) {
		crc ^= data[i];
		for (j = 0; j < 8; j++) {
			if (crc & 0x01)
				crc = (crc >> 1) ^ 0x8408;
			else
				crc >>= 1;
		}
	}

	return crc;
}

static int ft3683g_spi_xfer(struct ft3683g_ts *ts, size_t len)
{
	struct spi_transfer xfer = {
		.tx_buf = ts->tx_buf,
		.rx_buf = ts->rx_buf,
		.len = len,
	};
	struct spi_message msg;

	spi_message_init(&msg);
	spi_message_add_tail(&xfer, &msg);
	return spi_sync(ts->spi, &msg);
}

static int ft3683g_write(struct ft3683g_ts *ts, const u8 *buf, size_t len)
{
	size_t datalen, txlen;
	int i, ret = -EIO;

	if (!len || len - 1 + FTS_SPI_HEADER_LEN > FTS_MAX_BUS_BUF)
		return -EINVAL;

	datalen = len - 1;

	mutex_lock(&ts->bus_lock);
	memset(ts->tx_buf, 0, FTS_MAX_BUS_BUF);
	memset(ts->rx_buf, 0, FTS_MAX_BUS_BUF);

	ts->tx_buf[0] = buf[0];
	ts->tx_buf[1] = FTS_CMD_WRITE;
	ts->tx_buf[2] = (datalen >> 8) & 0xff;
	ts->tx_buf[3] = datalen & 0xff;
	txlen = 4;
	if (datalen > 0) {
		txlen += FTS_SPI_DUMMY_BYTES;
		memcpy(&ts->tx_buf[txlen], &buf[1], datalen);
		txlen += datalen;
	}

	for (i = 0; i < FTS_SPI_RETRY_COUNT; i++) {
		ret = ft3683g_spi_xfer(ts, txlen);
		if (!ret && (ts->rx_buf[3] & 0xa0) == 0)
			break;
		ret = -EIO;
		udelay(FTS_CS_HIGH_DELAY_US);
	}

	udelay(FTS_CS_HIGH_DELAY_US);
	mutex_unlock(&ts->bus_lock);
	return ret;
}

static int ft3683g_read(struct ft3683g_ts *ts, u8 reg, u8 *data, size_t datalen)
{
	size_t dp = 4 + FTS_SPI_DUMMY_BYTES;
	size_t txlen = dp + datalen + 2;
	u16 crc_calc, crc_read;
	int i, ret = -EIO;

	if (!datalen || txlen > FTS_MAX_BUS_BUF)
		return -EINVAL;

	mutex_lock(&ts->bus_lock);
	memset(ts->tx_buf, 0, txlen);
	memset(ts->rx_buf, 0, txlen);

	ts->tx_buf[0] = reg;
	ts->tx_buf[1] = FTS_CMD_READ_CRC;
	ts->tx_buf[2] = (datalen >> 8) & 0xff;
	ts->tx_buf[3] = datalen & 0xff;

	for (i = 0; i < FTS_SPI_RETRY_COUNT; i++) {
		ret = ft3683g_spi_xfer(ts, txlen);
		if (ret || (ts->rx_buf[3] & 0xa0) != 0) {
			if (i == FTS_SPI_RETRY_COUNT - 1)
				dev_dbg(&ts->spi->dev,
					"read reg %#x fail ret=%d rx=%*ph\n",
					reg, ret, (int)min_t(size_t, txlen, 12),
					ts->rx_buf);
			ret = -EIO;
			udelay(FTS_CS_HIGH_DELAY_US);
			continue;
		}

		crc_calc = ft3683g_crc_kermit(&ts->rx_buf[dp], datalen);
		crc_read = (u16)ts->rx_buf[dp + datalen] |
			   ((u16)ts->rx_buf[dp + datalen + 1] << 8);
		if (crc_calc != crc_read) {
			ret = -EIO;
			udelay(FTS_CS_HIGH_DELAY_US);
			continue;
		}

		memcpy(data, &ts->rx_buf[dp], datalen);
		ret = 0;
		break;
	}

	udelay(FTS_CS_HIGH_DELAY_US);
	mutex_unlock(&ts->bus_lock);
	return ret;
}

static int ft3683g_read_reg(struct ft3683g_ts *ts, u8 reg, u8 *val)
{
	return ft3683g_read(ts, reg, val, 1);
}

static int ft3683g_write_reg(struct ft3683g_ts *ts, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };

	return ft3683g_write(ts, buf, sizeof(buf));
}

static void ft3683g_reset(struct ft3683g_ts *ts, unsigned int wait_ms)
{
	if (!ts->reset_gpio)
		return;

	gpiod_set_value_cansleep(ts->reset_gpio, 1);
	usleep_range(2000, 3000);
	gpiod_set_value_cansleep(ts->reset_gpio, 0);
	if (wait_ms)
		msleep(wait_ms);
}

static void ft3683g_release_all(struct ft3683g_ts *ts)
{
	unsigned int i;

	for (i = 0; i < ts->max_touches; i++) {
		input_mt_slot(ts->input, i);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
	}
	input_report_key(ts->input, BTN_TOUCH, 0);
	input_sync(ts->input);
	ts->active_slots = 0;
}

static void ft3683g_report_v1(struct ft3683g_ts *ts, const u8 *buf)
{
	unsigned int finger_num = buf[1] & 0x0f;
	unsigned long down_slots = 0;
	unsigned int i;

	if (finger_num > ts->max_touches)
		return;

	for (i = 0; i < ts->max_touches; i++) {
		size_t base = FTS_ONE_TCH_LEN_V1 * i + 2;
		u8 id = buf[base + 2] >> 4;
		u8 flag = buf[base] >> 6;
		bool down = (flag == FTS_FLAG_DOWN || flag == FTS_FLAG_CONTACT);
		u16 x, y;
		u8 area;

		if (id >= ts->max_touches)
			break;

		input_mt_slot(ts->input, id);
		if (down) {
			x = ((buf[base] & 0x0f) << 8) | buf[base + 1];
			y = ((buf[base + 2] & 0x0f) << 8) | buf[base + 3];
			area = buf[base + 5] ?: 9;

			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, true);
			touchscreen_report_pos(ts->input, &ts->prop, x, y, true);
			input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, area);
			input_report_abs(ts->input, ABS_MT_TOUCH_MINOR, area);
			down_slots |= BIT(id);
		} else {
			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
		}
	}

	for_each_clear_bit(i, &down_slots, ts->max_touches) {
		if (ts->active_slots & BIT(i)) {
			input_mt_slot(ts->input, i);
			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
		}
	}

	ts->active_slots = down_slots;
	input_report_key(ts->input, BTN_TOUCH, down_slots != 0);
	input_sync(ts->input);
}

static void ft3683g_report_v2(struct ft3683g_ts *ts, const u8 *buf)
{
	unsigned int event_num = buf[1] & 0x0f;
	unsigned long down_slots = 0;
	unsigned int i;

	if (!event_num || event_num > ts->max_touches)
		return;

	for (i = 0; i < event_num; i++) {
		size_t base = FTS_ONE_TCH_LEN_V2 * i + 4;
		u8 id = buf[base + 2] >> 4;
		u8 flag = buf[base] >> 6;
		bool down = (flag == FTS_FLAG_DOWN || flag == FTS_FLAG_CONTACT);
		u32 x, y;
		u8 area, minor;

		if (id >= ts->max_touches)
			break;

		input_mt_slot(ts->input, id);
		if (down) {
			x = (((u32)(buf[base] & 0x0f) << 12) |
			     ((u32)buf[base + 1] << 4) |
			     ((buf[base + 4] >> 4) & 0x0f)) >> 4;
			y = (((u32)(buf[base + 2] & 0x0f) << 12) |
			     ((u32)buf[base + 3] << 4) |
			     (buf[base + 4] & 0x0f)) >> 4;
			area = buf[base + 5] ?: 9;
			minor = buf[base + 6] ?: 9;

			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, true);
			touchscreen_report_pos(ts->input, &ts->prop, x, y, true);
			input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, area);
			input_report_abs(ts->input, ABS_MT_TOUCH_MINOR, minor);
			down_slots |= BIT(id);
		} else {
			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
		}
	}

	for_each_clear_bit(i, &down_slots, ts->max_touches) {
		if (ts->active_slots & BIT(i)) {
			input_mt_slot(ts->input, i);
			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
		}
	}

	ts->active_slots = down_slots;
	input_report_key(ts->input, BTN_TOUCH, down_slots != 0);
	input_sync(ts->input);
}

static irqreturn_t ft3683g_irq_thread(int irq, void *data)
{
	struct ft3683g_ts *ts = data;
	u8 etype;
	int ret;

	ret = ft3683g_read(ts, FTS_REG_TOUCH_DATA, ts->touch_buf,
			   FTS_TOUCH_DATA_LEN_V2);
	if (ret)
		return IRQ_HANDLED;

	if (ts->touch_buf[1] == 0xff && ts->touch_buf[2] == 0xff &&
	    ts->touch_buf[3] == 0xff && ts->touch_buf[4] == 0xff)
		return IRQ_HANDLED;

	etype = (ts->touch_buf[1] >> 4) & 0x0f;
	if (etype == FTS_TOUCH_ETYPE_DEFAULT)
		ft3683g_report_v1(ts, ts->touch_buf);
	else if (etype == FTS_TOUCH_ETYPE_V2)
		ft3683g_report_v2(ts, ts->touch_buf);

	return IRQ_HANDLED;
}

static void ft3683g_regulator_disable(void *data)
{
	regulator_disable(data);
}

static int ft3683g_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct ft3683g_ts *ts;
	u8 idh = 0, idl = 0, fw_ver = 0, vendor = 0;
	int i, ret;

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;
	ts->mtk_cfg.sample_sel = 0;
	ts->mtk_cfg.tick_delay = 2;
	spi->mode = SPI_MODE_0;
	spi->bits_per_word = 8;
	spi->max_speed_hz = min_t(u32, spi->max_speed_hz ?: 4000000, 4000000);
	spi->controller_data = &ts->mtk_cfg;
	ret = spi_setup(spi);
	if (ret)
		return dev_err_probe(dev, ret, "spi_setup failed\n");

	ts->spi = spi;
	ts->max_touches = FTS_MAX_TOUCH_POINTS;
	device_property_read_u32(dev, "focaltech,max-touch-number", &ts->max_touches);
	if (!ts->max_touches || ts->max_touches > FTS_MAX_TOUCH_POINTS)
		ts->max_touches = FTS_MAX_TOUCH_POINTS;

	mutex_init(&ts->bus_lock);
	spi_set_drvdata(spi, ts);

	ts->tx_buf = devm_kzalloc(dev, FTS_MAX_BUS_BUF, GFP_KERNEL);
	ts->rx_buf = devm_kzalloc(dev, FTS_MAX_BUS_BUF, GFP_KERNEL);
	ts->touch_buf = devm_kzalloc(dev, FTS_TOUCH_DATA_LEN_V2, GFP_KERNEL);
	if (!ts->tx_buf || !ts->rx_buf || !ts->touch_buf)
		return -ENOMEM;

	ts->vdd = devm_regulator_get_optional(dev, "vdd");
	if (IS_ERR(ts->vdd)) {
		if (PTR_ERR(ts->vdd) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(ts->vdd), "failed to get vdd\n");
		ts->vdd = NULL;
	}

	ts->dvdd_gpio = devm_gpiod_get_optional(dev, "dvdd", GPIOD_OUT_LOW);
	if (IS_ERR(ts->dvdd_gpio))
		return dev_err_probe(dev, PTR_ERR(ts->dvdd_gpio), "failed to get dvdd GPIO\n");

	ts->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ts->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ts->reset_gpio), "failed to get reset GPIO\n");

	if (ts->vdd) {
		if (regulator_count_voltages(ts->vdd) > 0)
			regulator_set_voltage(ts->vdd, 3300000, 3300000);
		ret = regulator_enable(ts->vdd);
		if (ret)
			return dev_err_probe(dev, ret, "failed to enable vdd\n");
		ret = devm_add_action_or_reset(dev, ft3683g_regulator_disable,
					       ts->vdd);
		if (ret)
			return ret;
	}

	if (ts->dvdd_gpio)
		gpiod_set_value_cansleep(ts->dvdd_gpio, 1);

	ft3683g_reset(ts, 200);

	for (i = 0; i < 10; i++) {
		ret = ft3683g_read_reg(ts, FTS_REG_CHIP_ID_H, &idh);
		if (!ret)
			ret = ft3683g_read_reg(ts, FTS_REG_CHIP_ID_L, &idl);
		if (!ret && idh == FT3683G_CHIP_ID_H && idl == FT3683G_CHIP_ID_L)
			break;
		msleep(20);
	}

	if (ret || idh != FT3683G_CHIP_ID_H || idl != FT3683G_CHIP_ID_L)
		return dev_err_probe(dev, -ENODEV,
				     "chip ID probe failed (ret=%d id=%02x:%02x)\n",
				     ret, idh, idl);

	ft3683g_read_reg(ts, FTS_REG_FW_VER, &fw_ver);
	ft3683g_read_reg(ts, FTS_REG_VENDOR_ID, &vendor);

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input)
		return -ENOMEM;

	ts->input->name = "FocalTech FT3683G Touchscreen";
	ts->input->id.bustype = BUS_SPI;

	input_set_abs_params(ts->input, ABS_MT_POSITION_X, 0, 1079, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_POSITION_Y, 0, 2391, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MINOR, 0, 255, 0, 0);
	touchscreen_parse_properties(ts->input, true, &ts->prop);

	ret = input_mt_init_slots(ts->input, ts->max_touches,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		return dev_err_probe(dev, ret, "input_mt_init_slots failed\n");

	ret = devm_request_threaded_irq(dev, spi->irq, NULL, ft3683g_irq_thread,
					IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					dev_name(dev), ts);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request IRQ\n");

	ret = input_register_device(ts->input);
	if (ret)
		return dev_err_probe(dev, ret, "failed to register input device\n");

	dev_info(dev, "FT3683G ready (id=%02x:%02x fw=%#02x vendor=%#02x)\n",
		 idh, idl, fw_ver, vendor);
	return 0;
}

static int ft3683g_suspend(struct device *dev)
{
	struct ft3683g_ts *ts = dev_get_drvdata(dev);

	disable_irq(ts->spi->irq);
	ft3683g_write_reg(ts, FTS_REG_POWER_MODE, FTS_POWER_MODE_SLEEP);
	ft3683g_release_all(ts);
	return 0;
}

static int ft3683g_resume(struct device *dev)
{
	struct ft3683g_ts *ts = dev_get_drvdata(dev);

	ft3683g_reset(ts, 50);
	enable_irq(ts->spi->irq);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(ft3683g_pm_ops, ft3683g_suspend, ft3683g_resume);

static const struct of_device_id ft3683g_of_match[] = {
	{ .compatible = "focaltech,ft3683g" },
	{ }
};
MODULE_DEVICE_TABLE(of, ft3683g_of_match);

static const struct spi_device_id ft3683g_id[] = {
	{ "ft3683g", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, ft3683g_id);

static struct spi_driver ft3683g_driver = {
	.driver = {
		.name = "ft3683g-spi",
		.of_match_table = ft3683g_of_match,
		.pm = pm_sleep_ptr(&ft3683g_pm_ops),
	},
	.id_table = ft3683g_id,
	.probe = ft3683g_probe,
};
module_spi_driver(ft3683g_driver);

MODULE_DESCRIPTION("FocalTech FT3683G SPI Touchscreen Driver");
MODULE_LICENSE("GPL");
