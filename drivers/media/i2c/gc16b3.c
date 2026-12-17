// SPDX-License-Identifier: GPL-2.0
/*
 * Driver for GalaxyCore GC16B3C image sensor
 */
#include <linux/array_size.h>
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/container_of.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/math64.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/types.h>
#include <linux/units.h>

#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-subdev.h>

#define GC16B3_REG_STREAM		CCI_REG8(0x0100)
#define GC16B3_REG_FLIP			CCI_REG8(0x0101)
#define GC16B3_FLIP_H_MASK		BIT(0)
#define GC16B3_FLIP_V_MASK		BIT(1)

#define GC16B3_REG_EXP			CCI_REG16(0x0202)
#define GC16B3_EXP_MARGIN		16
#define GC16B3_EXP_MIN			4
#define GC16B3_EXP_STEP			1

#define GC16B3_REG_AGAIN		CCI_REG16(0x0204)
#define GC16B3_AGAIN_MIN		1024
#define GC16B3_AGAIN_MAX		(1024 * 16)
#define GC16B3_AGAIN_STEP		1

#define GC16B3_REG_FRAME_LENGTH		CCI_REG16(0x0340)
#define GC16B3_VTS_MAX			0xfff0

#define GC16B3_REG_CHIP_ID		CCI_REG16(0x03f0)
#define GC16B3_CHIP_ID			0x16b3

#define GC16B3_NATIVE_WIDTH		4640
#define GC16B3_NATIVE_HEIGHT		3488

#define GC16B3_DEFAULT_CLK_FREQ		(24 * HZ_PER_MHZ)
#define GC16B3_MBUS_CODE		MEDIA_BUS_FMT_SRGGB10_1X10
#define GC16B3_DATA_LANES		4
#define GC16B3_RGB_DEPTH		10
#define GC16B3_SLEEP_US			(2 * USEC_PER_MSEC)

static const s64 gc16b3_link_freq_menu_items[] = {
	350400000ULL,
};

static const char *const gc16b3_supply_name[] = {
	"avdd",
	"dvdd",
	"dovdd",
};

struct gc16b3_reg_list {
	u32 num_of_regs;
	const struct cci_reg_sequence *regs;
};

struct gc16b3_mode {
	u32 width;
	u32 height;
	struct gc16b3_reg_list reg_list;
	u32 hts;
	u32 vts_def;
	u32 vts_min;
};

struct gc16b3 {
	struct device *dev;
	struct regmap *regmap;
	struct v4l2_subdev sd;
	struct media_pad pad;

	struct clk *xclk;
	struct regulator_bulk_data supplies[ARRAY_SIZE(gc16b3_supply_name)];
	struct gpio_desc *reset_gpio;

	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *hblank;

	const struct gc16b3_mode *cur_mode;
	unsigned long link_freq_bitmap;
};

static const struct cci_reg_sequence gc16b3_init_regs[] = {
	{ CCI_REG8(0x0315), 0xd7 },
	{ CCI_REG8(0x03a2), 0x0f },
	{ CCI_REG8(0x0321), 0x10 },
	{ CCI_REG8(0x0c0c), 0x33 },
	{ CCI_REG8(0x0187), 0x40 },
	{ CCI_REG8(0x0188), 0x5f },
	{ CCI_REG8(0x0335), 0x51 },
	{ CCI_REG8(0x0336), 0x92 },
	{ CCI_REG8(0x0314), 0x11 },
	{ CCI_REG8(0x031a), 0x00 },
	{ CCI_REG8(0x0337), 0x05 },
	{ CCI_REG8(0x0316), 0x08 },
	{ CCI_REG8(0x0c0e), 0x40 },
	{ CCI_REG8(0x0c0d), 0xac },
	{ CCI_REG8(0x0334), 0x40 },
	{ CCI_REG8(0x031c), 0xe0 },
	{ CCI_REG8(0x0311), 0xf8 },
	{ CCI_REG8(0x0268), 0x03 },
	{ CCI_REG8(0x02d1), 0x19 },
	{ CCI_REG8(0x05a0), 0x0a },
	{ CCI_REG8(0x05c3), 0x50 },
	{ CCI_REG8(0x0217), 0x20 },
	{ CCI_REG8(0x0074), 0x0a },
	{ CCI_REG8(0x00a0), 0x04 },
	{ CCI_REG8(0x0057), 0x0c },
	{ CCI_REG8(0x0358), 0x05 },
	{ CCI_REG8(0x0059), 0x11 },
	{ CCI_REG8(0x0084), 0x90 },
	{ CCI_REG8(0x0087), 0x51 },
	{ CCI_REG8(0x0c08), 0x19 },
	{ CCI_REG8(0x02d0), 0x40 },
	{ CCI_REG8(0x0101), 0x03 },
	{ CCI_REG8(0x0af0), 0x00 },
	{ CCI_REG8(0x0c15), 0x05 },
	{ CCI_REG8(0x0c55), 0x05 },
	{ CCI_REG8(0x0244), 0x15 },
	{ CCI_REG8(0x0245), 0x15 },
	{ CCI_REG8(0x0348), 0x12 },
	{ CCI_REG8(0x0349), 0x30 },
	{ CCI_REG8(0x0342), 0x07 },
	{ CCI_REG8(0x0343), 0x4e },
	{ CCI_REG8(0x0219), 0x05 },
	{ CCI_REG8(0x0e0a), 0x01 },
	{ CCI_REG8(0x0e0b), 0x01 },
	{ CCI_REG8(0x0e01), 0x75 },
	{ CCI_REG8(0x0e03), 0x44 },
	{ CCI_REG8(0x0e04), 0x44 },
	{ CCI_REG8(0x0e05), 0x44 },
	{ CCI_REG8(0x0e06), 0x44 },
	{ CCI_REG8(0x0e36), 0x06 },
	{ CCI_REG8(0x0e34), 0xf8 },
	{ CCI_REG8(0x0e35), 0x34 },
	{ CCI_REG8(0x0e15), 0x5a },
	{ CCI_REG8(0x0e16), 0xaa },
	{ CCI_REG8(0x025c), 0xe0 },
	{ CCI_REG8(0x0c05), 0xbf },
	{ CCI_REG8(0x0c09), 0x20 },
	{ CCI_REG8(0x0c41), 0x0a },
	{ CCI_REG8(0x0c42), 0x00 },
	{ CCI_REG8(0x0c44), 0x00 },
	{ CCI_REG8(0x0c45), 0xdf },
	{ CCI_REG8(0x0e42), 0x0f },
	{ CCI_REG8(0x0e44), 0x04 },
	{ CCI_REG8(0x0e48), 0x00 },
	{ CCI_REG8(0x0e4f), 0x04 },
	{ CCI_REG8(0x031c), 0x80 },
	{ CCI_REG8(0x03fe), 0x10 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x9f },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x80 },
	{ CCI_REG8(0x03fe), 0x10 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x9f },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0xe0 },
	{ CCI_REG8(0x02db), 0x01 },
	{ CCI_REG8(0x0b00), 0x0f },
	{ CCI_REG8(0x0b01), 0xa2 },
	{ CCI_REG8(0x0b02), 0x03 },
	{ CCI_REG8(0x0b03), 0x07 },
	{ CCI_REG8(0x0b04), 0x11 },
	{ CCI_REG8(0x0b05), 0x14 },
	{ CCI_REG8(0x0b06), 0x03 },
	{ CCI_REG8(0x0b07), 0x07 },
	{ CCI_REG8(0x0b08), 0xac },
	{ CCI_REG8(0x0b09), 0x0d },
	{ CCI_REG8(0x0b0a), 0x0c },
	{ CCI_REG8(0x0b0b), 0x07 },
	{ CCI_REG8(0x0b0c), 0x40 },
	{ CCI_REG8(0x0b0d), 0x34 },
	{ CCI_REG8(0x0b0e), 0x03 },
	{ CCI_REG8(0x0b0f), 0x07 },
	{ CCI_REG8(0x0b10), 0x80 },
	{ CCI_REG8(0x0b11), 0x1c },
	{ CCI_REG8(0x0b12), 0x03 },
	{ CCI_REG8(0x0b13), 0x07 },
	{ CCI_REG8(0x0b14), 0x10 },
	{ CCI_REG8(0x0b15), 0xfe },
	{ CCI_REG8(0x0b16), 0x03 },
	{ CCI_REG8(0x0b17), 0x07 },
	{ CCI_REG8(0x0b18), 0x00 },
	{ CCI_REG8(0x0b19), 0xfe },
	{ CCI_REG8(0x0b1a), 0x03 },
	{ CCI_REG8(0x0b1b), 0x07 },
	{ CCI_REG8(0x0b1c), 0x9f },
	{ CCI_REG8(0x0b1d), 0x1c },
	{ CCI_REG8(0x0b1e), 0x03 },
	{ CCI_REG8(0x0b1f), 0x07 },
	{ CCI_REG8(0x0b20), 0x00 },
	{ CCI_REG8(0x0b21), 0xfe },
	{ CCI_REG8(0x0b22), 0x03 },
	{ CCI_REG8(0x0b23), 0x07 },
	{ CCI_REG8(0x0b24), 0x00 },
	{ CCI_REG8(0x0b25), 0xfe },
	{ CCI_REG8(0x0b26), 0x03 },
	{ CCI_REG8(0x0b27), 0x07 },
	{ CCI_REG8(0x0b28), 0x80 },
	{ CCI_REG8(0x0b29), 0x1c },
	{ CCI_REG8(0x0b2a), 0x03 },
	{ CCI_REG8(0x0b2b), 0x07 },
	{ CCI_REG8(0x0b2c), 0x10 },
	{ CCI_REG8(0x0b2d), 0xfe },
	{ CCI_REG8(0x0b2e), 0x03 },
	{ CCI_REG8(0x0b2f), 0x07 },
	{ CCI_REG8(0x0b30), 0x00 },
	{ CCI_REG8(0x0b31), 0xfe },
	{ CCI_REG8(0x0b32), 0x03 },
	{ CCI_REG8(0x0b33), 0x07 },
	{ CCI_REG8(0x0b34), 0x9f },
	{ CCI_REG8(0x0b35), 0x1c },
	{ CCI_REG8(0x0b36), 0x03 },
	{ CCI_REG8(0x0b37), 0x07 },
	{ CCI_REG8(0x0b38), 0x44 },
	{ CCI_REG8(0x0b39), 0x80 },
	{ CCI_REG8(0x0b3a), 0x01 },
	{ CCI_REG8(0x0b3b), 0x07 },
	{ CCI_REG8(0x0b3c), 0x10 },
	{ CCI_REG8(0x0b3d), 0x84 },
	{ CCI_REG8(0x0b3e), 0x00 },
	{ CCI_REG8(0x0b3f), 0x07 },
	{ CCI_REG8(0x0b40), 0xb8 },
	{ CCI_REG8(0x0b41), 0x11 },
	{ CCI_REG8(0x0b42), 0x03 },
	{ CCI_REG8(0x0b43), 0x07 },
	{ CCI_REG8(0x0b44), 0x99 },
	{ CCI_REG8(0x0b45), 0x02 },
	{ CCI_REG8(0x0b46), 0x01 },
	{ CCI_REG8(0x0b47), 0x07 },
	{ CCI_REG8(0x0b48), 0xd9 },
	{ CCI_REG8(0x0b49), 0x02 },
	{ CCI_REG8(0x0b4a), 0x01 },
	{ CCI_REG8(0x0b4b), 0x07 },
	{ CCI_REG8(0x0b4c), 0x00 },
	{ CCI_REG8(0x0b4d), 0xfe },
	{ CCI_REG8(0x0b4e), 0x03 },
	{ CCI_REG8(0x0b4f), 0x07 },
	{ CCI_REG8(0x0b50), 0x06 },
	{ CCI_REG8(0x0b51), 0x14 },
	{ CCI_REG8(0x0b52), 0x03 },
	{ CCI_REG8(0x0b53), 0x07 },
	{ CCI_REG8(0x0b54), 0x2c },
	{ CCI_REG8(0x0b55), 0x0d },
	{ CCI_REG8(0x0b56), 0x0c },
	{ CCI_REG8(0x0b57), 0x07 },
	{ CCI_REG8(0x0b58), 0x00 },
	{ CCI_REG8(0x0b59), 0x34 },
	{ CCI_REG8(0x0b5a), 0x03 },
	{ CCI_REG8(0x0b5b), 0x07 },
	{ CCI_REG8(0x0b5c), 0xe0 },
	{ CCI_REG8(0x0b5d), 0x1c },
	{ CCI_REG8(0x0b5e), 0x03 },
	{ CCI_REG8(0x0b5f), 0x07 },
	{ CCI_REG8(0x0b60), 0x90 },
	{ CCI_REG8(0x0b61), 0x84 },
	{ CCI_REG8(0x0b62), 0x00 },
	{ CCI_REG8(0x0b63), 0x07 },
	{ CCI_REG8(0x0b64), 0x04 },
	{ CCI_REG8(0x0b65), 0x80 },
	{ CCI_REG8(0x0b66), 0x01 },
	{ CCI_REG8(0x0b67), 0x07 },
	{ CCI_REG8(0x0b68), 0x07 },
	{ CCI_REG8(0x0b69), 0xa2 },
	{ CCI_REG8(0x0b6a), 0x03 },
	{ CCI_REG8(0x0b6b), 0x07 },
	{ CCI_REG8(0x0aab), 0x01 },
	{ CCI_REG8(0x0af0), 0x02 },
	{ CCI_REG8(0x0aa8), 0xb0 },
	{ CCI_REG8(0x0aa9), 0x92 },
	{ CCI_REG8(0x0aaa), 0x1b },
	{ CCI_REG8(0x0264), 0x00 },
	{ CCI_REG8(0x0265), 0x04 },
	{ CCI_REG8(0x0266), 0x1e },
	{ CCI_REG8(0x0267), 0x10 },
	{ CCI_REG8(0x0041), 0x30 },
	{ CCI_REG8(0x0043), 0x00 },
	{ CCI_REG8(0x0044), 0x01 },
	{ CCI_REG8(0x005b), 0x02 },
	{ CCI_REG8(0x0047), 0xf0 },
	{ CCI_REG8(0x0048), 0x0f },
	{ CCI_REG8(0x004b), 0x0f },
	{ CCI_REG8(0x004c), 0x00 },
	{ CCI_REG8(0x024a), 0x02 },
	{ CCI_REG8(0x0249), 0x00 },
	{ CCI_REG8(0x024f), 0x0e },
	{ CCI_REG8(0x024e), 0x80 },
	{ CCI_REG8(0x0c12), 0xe6 },
	{ CCI_REG8(0x0c52), 0xe6 },
	{ CCI_REG8(0x0c10), 0x20 },
	{ CCI_REG8(0x0c11), 0x58 },
	{ CCI_REG8(0x0c50), 0x20 },
	{ CCI_REG8(0x0c51), 0x58 },
	{ CCI_REG8(0x0460), 0x08 },
	{ CCI_REG8(0x0462), 0x06 },
	{ CCI_REG8(0x0464), 0x04 },
	{ CCI_REG8(0x0466), 0x02 },
	{ CCI_REG8(0x0468), 0x10 },
	{ CCI_REG8(0x046a), 0x0e },
	{ CCI_REG8(0x046c), 0x0e },
	{ CCI_REG8(0x046e), 0x0c },
	{ CCI_REG8(0x0461), 0x03 },
	{ CCI_REG8(0x0463), 0x03 },
	{ CCI_REG8(0x0465), 0x03 },
	{ CCI_REG8(0x0467), 0x03 },
	{ CCI_REG8(0x0469), 0x04 },
	{ CCI_REG8(0x046b), 0x04 },
	{ CCI_REG8(0x046d), 0x04 },
	{ CCI_REG8(0x046f), 0x04 },
	{ CCI_REG8(0x0470), 0x04 },
	{ CCI_REG8(0x0472), 0x08 },
	{ CCI_REG8(0x0474), 0x0c },
	{ CCI_REG8(0x0476), 0x10 },
	{ CCI_REG8(0x0478), 0x06 },
	{ CCI_REG8(0x047a), 0x06 },
	{ CCI_REG8(0x047c), 0x08 },
	{ CCI_REG8(0x047e), 0x08 },
	{ CCI_REG8(0x0471), 0x04 },
	{ CCI_REG8(0x0473), 0x04 },
	{ CCI_REG8(0x0475), 0x04 },
	{ CCI_REG8(0x0477), 0x04 },
	{ CCI_REG8(0x0479), 0x03 },
	{ CCI_REG8(0x047b), 0x03 },
	{ CCI_REG8(0x047d), 0x03 },
	{ CCI_REG8(0x047f), 0x03 },
};

static const struct cci_reg_sequence mode_2320x1744[] = {
	{ CCI_REG8(0x0315), 0xd7 },
	{ CCI_REG8(0x03a2), 0x0f },
	{ CCI_REG8(0x0321), 0x10 },
	{ CCI_REG8(0x0c0c), 0x33 },
	{ CCI_REG8(0x0187), 0x40 },
	{ CCI_REG8(0x0188), 0x5f },
	{ CCI_REG8(0x0335), 0x55 },
	{ CCI_REG8(0x0336), 0x92 },
	{ CCI_REG8(0x0314), 0x11 },
	{ CCI_REG8(0x031a), 0x00 },
	{ CCI_REG8(0x0337), 0x05 },
	{ CCI_REG8(0x0316), 0x08 },
	{ CCI_REG8(0x0c0e), 0x40 },
	{ CCI_REG8(0x0c0d), 0xac },
	{ CCI_REG8(0x0334), 0x40 },
	{ CCI_REG8(0x031c), 0xe0 },
	{ CCI_REG8(0x0311), 0xf8 },
	{ CCI_REG8(0x0268), 0x03 },
	{ CCI_REG8(0x0218), 0x01 },
	{ CCI_REG8(0x0241), 0xd4 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x04 },
	{ CCI_REG8(0x034a), 0x0d },
	{ CCI_REG8(0x034b), 0xb0 },
	{ CCI_REG8(0x0342), 0x07 },
	{ CCI_REG8(0x0343), 0x2c },
	{ CCI_REG8(0x0226), 0x00 },
	{ CCI_REG8(0x0227), 0x58 },
	{ CCI_REG8(0x0202), 0x06 },
	{ CCI_REG8(0x0203), 0x48 },
	{ CCI_REG8(0x0340), 0x0E },
	{ CCI_REG8(0x0341), 0x50 },
	{ CCI_REG8(0x0e24), 0x02 },
	{ CCI_REG8(0x0e25), 0x02 },
	{ CCI_REG8(0x0e2c), 0x08 },
	{ CCI_REG8(0x0e2d), 0x0c },
	{ CCI_REG8(0x0e37), 0x35 },
	{ CCI_REG8(0x0e38), 0x35 },
	{ CCI_REG8(0x0e17), 0x48 },
	{ CCI_REG8(0x0e18), 0x4b },
	{ CCI_REG8(0x0e19), 0x52 },
	{ CCI_REG8(0x0e1a), 0x54 },
	{ CCI_REG8(0x0e49), 0x4c },
	{ CCI_REG8(0x0e2b), 0x58 },
	{ CCI_REG8(0x0e0c), 0x38 },
	{ CCI_REG8(0x0e28), 0x38 },
	{ CCI_REG8(0x0210), 0xa3 },
	{ CCI_REG8(0x02b5), 0x84 },
	{ CCI_REG8(0x02b6), 0x72 },
	{ CCI_REG8(0x02b7), 0x0e },
	{ CCI_REG8(0x02b8), 0x05 },
	{ CCI_REG8(0x0c07), 0xec },
	{ CCI_REG8(0x0c46), 0xfe },
	{ CCI_REG8(0x0c47), 0x02 },
	{ CCI_REG8(0x0e43), 0x00 },
	{ CCI_REG8(0x0e45), 0x04 },
	{ CCI_REG8(0x031c), 0x80 },
	{ CCI_REG8(0x03fe), 0x10 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x9f },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x80 },
	{ CCI_REG8(0x03fe), 0x10 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x9f },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0xe0 },
	{ CCI_REG8(0x0360), 0x01 },
	{ CCI_REG8(0x0360), 0x00 },
	{ CCI_REG8(0x0a67), 0x80 },
	{ CCI_REG8(0x0313), 0x00 },
	{ CCI_REG8(0x0ace), 0x08 },
	{ CCI_REG8(0x0a53), 0x04 },
	{ CCI_REG8(0x0a65), 0x05 },
	{ CCI_REG8(0x0a68), 0x11 },
	{ CCI_REG8(0x0a58), 0x00 },
	{ CCI_REG8(0x00a4), 0x00 },
	{ CCI_REG8(0x00a5), 0x01 },
	{ CCI_REG8(0x00a2), 0x00 },
	{ CCI_REG8(0x00a3), 0x00 },
	{ CCI_REG8(0x00ab), 0x00 },
	{ CCI_REG8(0x00ac), 0x00 },
	{ CCI_REG8(0x00a7), 0x0d },
	{ CCI_REG8(0x00a8), 0xb0 },
	{ CCI_REG8(0x00a9), 0x12 },
	{ CCI_REG8(0x00aa), 0x30 },
	{ CCI_REG8(0x0a85), 0x1e },
	{ CCI_REG8(0x0a86), 0xa8 },
	{ CCI_REG8(0x0a8a), 0x00 },
	{ CCI_REG8(0x0a8b), 0xe0 },
	{ CCI_REG8(0x0a8c), 0x1e },
	{ CCI_REG8(0x0a8d), 0x10 },
	{ CCI_REG8(0x0a90), 0x08 },
	{ CCI_REG8(0x0a91), 0x1c },
	{ CCI_REG8(0x0a92), 0x78 },
	{ CCI_REG8(0x0a71), 0xd2 },
	{ CCI_REG8(0x0a72), 0x12 },
	{ CCI_REG8(0x0a73), 0x60 },
	{ CCI_REG8(0x0a75), 0x41 },
	{ CCI_REG8(0x0a70), 0x87 },
	{ CCI_REG8(0x0313), 0x80 },
	{ CCI_REG8(0x0042), 0x00 },
	{ CCI_REG8(0x0056), 0x00 },
	{ CCI_REG8(0x0488), 0x06 },
	{ CCI_REG8(0x048a), 0x06 },
	{ CCI_REG8(0x048c), 0x06 },
	{ CCI_REG8(0x048e), 0x06 },
	{ CCI_REG8(0x05a0), 0x82 },
	{ CCI_REG8(0x05ac), 0x00 },
	{ CCI_REG8(0x05ad), 0x01 },
	{ CCI_REG8(0x0597), 0x6b },
	{ CCI_REG8(0x059a), 0x00 },
	{ CCI_REG8(0x059b), 0x00 },
	{ CCI_REG8(0x059c), 0x01 },
	{ CCI_REG8(0x05a3), 0x0a },
	{ CCI_REG8(0x05a4), 0x08 },
	{ CCI_REG8(0x05ab), 0x0a },
	{ CCI_REG8(0x05ae), 0x00 },
	{ CCI_REG8(0x0108), 0x48 },
	{ CCI_REG8(0x010b), 0x12 },
	{ CCI_REG8(0x01c1), 0x95 },
	{ CCI_REG8(0x01c2), 0x00 },
	{ CCI_REG8(0x0800), 0x05 },
	{ CCI_REG8(0x0801), 0x06 },
	{ CCI_REG8(0x0802), 0x0a },
	{ CCI_REG8(0x0803), 0x0d },
	{ CCI_REG8(0x0804), 0x12 },
	{ CCI_REG8(0x0805), 0x17 },
	{ CCI_REG8(0x0806), 0x22 },
	{ CCI_REG8(0x0807), 0x2e },
	{ CCI_REG8(0x0808), 0x5a },
	{ CCI_REG8(0x0809), 0x0e },
	{ CCI_REG8(0x080a), 0x32 },
	{ CCI_REG8(0x080b), 0x0e },
	{ CCI_REG8(0x080c), 0x33 },
	{ CCI_REG8(0x080d), 0x02 },
	{ CCI_REG8(0x080e), 0xb8 },
	{ CCI_REG8(0x080f), 0x03 },
	{ CCI_REG8(0x0810), 0x1d },
	{ CCI_REG8(0x0811), 0x00 },
	{ CCI_REG8(0x0812), 0xc0 },
	{ CCI_REG8(0x0813), 0x03 },
	{ CCI_REG8(0x0814), 0x1d },
	{ CCI_REG8(0x0815), 0x03 },
	{ CCI_REG8(0x0816), 0x1e },
	{ CCI_REG8(0x0817), 0x03 },
	{ CCI_REG8(0x0818), 0x1e },
	{ CCI_REG8(0x0819), 0x01 },
	{ CCI_REG8(0x081a), 0x18 },
	{ CCI_REG8(0x081b), 0x06 },
	{ CCI_REG8(0x081c), 0x02 },
	{ CCI_REG8(0x081d), 0x00 },
	{ CCI_REG8(0x081e), 0x00 },
	{ CCI_REG8(0x081f), 0x01 },
	{ CCI_REG8(0x0820), 0x01 },
	{ CCI_REG8(0x0821), 0x01 },
	{ CCI_REG8(0x0822), 0x16 },
	{ CCI_REG8(0x0823), 0x06 },
	{ CCI_REG8(0x0824), 0x02 },
	{ CCI_REG8(0x0825), 0x00 },
	{ CCI_REG8(0x0826), 0x00 },
	{ CCI_REG8(0x0827), 0x01 },
	{ CCI_REG8(0x0828), 0x01 },
	{ CCI_REG8(0x0829), 0x01 },
	{ CCI_REG8(0x082a), 0x12 },
	{ CCI_REG8(0x082b), 0x06 },
	{ CCI_REG8(0x082c), 0x02 },
	{ CCI_REG8(0x082d), 0x00 },
	{ CCI_REG8(0x082e), 0x00 },
	{ CCI_REG8(0x082f), 0x01 },
	{ CCI_REG8(0x0830), 0x01 },
	{ CCI_REG8(0x0831), 0x01 },
	{ CCI_REG8(0x0832), 0x10 },
	{ CCI_REG8(0x0833), 0x06 },
	{ CCI_REG8(0x0834), 0x02 },
	{ CCI_REG8(0x0835), 0x00 },
	{ CCI_REG8(0x0836), 0x00 },
	{ CCI_REG8(0x0837), 0x01 },
	{ CCI_REG8(0x0838), 0x01 },
	{ CCI_REG8(0x0839), 0x01 },
	{ CCI_REG8(0x083a), 0x0e },
	{ CCI_REG8(0x083b), 0x06 },
	{ CCI_REG8(0x083c), 0x02 },
	{ CCI_REG8(0x083d), 0x00 },
	{ CCI_REG8(0x083e), 0x00 },
	{ CCI_REG8(0x083f), 0x01 },
	{ CCI_REG8(0x0840), 0x01 },
	{ CCI_REG8(0x0841), 0x01 },
	{ CCI_REG8(0x0842), 0x0a },
	{ CCI_REG8(0x0843), 0x06 },
	{ CCI_REG8(0x0844), 0x02 },
	{ CCI_REG8(0x0845), 0x00 },
	{ CCI_REG8(0x0846), 0x00 },
	{ CCI_REG8(0x0847), 0x01 },
	{ CCI_REG8(0x0848), 0x01 },
	{ CCI_REG8(0x0849), 0x01 },
	{ CCI_REG8(0x084a), 0x02 },
	{ CCI_REG8(0x084b), 0x06 },
	{ CCI_REG8(0x084c), 0x02 },
	{ CCI_REG8(0x084d), 0x00 },
	{ CCI_REG8(0x084e), 0x00 },
	{ CCI_REG8(0x084f), 0x01 },
	{ CCI_REG8(0x0850), 0x01 },
	{ CCI_REG8(0x0851), 0x00 },
	{ CCI_REG8(0x0852), 0x1c },
	{ CCI_REG8(0x0853), 0x06 },
	{ CCI_REG8(0x0854), 0x02 },
	{ CCI_REG8(0x0855), 0x00 },
	{ CCI_REG8(0x0856), 0x00 },
	{ CCI_REG8(0x0857), 0x01 },
	{ CCI_REG8(0x0858), 0x01 },
	{ CCI_REG8(0x0859), 0x00 },
	{ CCI_REG8(0x085a), 0x16 },
	{ CCI_REG8(0x085b), 0x06 },
	{ CCI_REG8(0x085c), 0x02 },
	{ CCI_REG8(0x085d), 0x02 },
	{ CCI_REG8(0x085e), 0x00 },
	{ CCI_REG8(0x085f), 0x01 },
	{ CCI_REG8(0x0860), 0x01 },
	{ CCI_REG8(0x0861), 0x00 },
	{ CCI_REG8(0x0862), 0x0a },
	{ CCI_REG8(0x0863), 0x06 },
	{ CCI_REG8(0x0864), 0x02 },
	{ CCI_REG8(0x0865), 0x02 },
	{ CCI_REG8(0x0866), 0x00 },
	{ CCI_REG8(0x0867), 0x01 },
	{ CCI_REG8(0x0868), 0x01 },
	{ CCI_REG8(0x0869), 0x00 },
	{ CCI_REG8(0x086a), 0x00 },
	{ CCI_REG8(0x086b), 0x01 },
	{ CCI_REG8(0x086c), 0x00 },
	{ CCI_REG8(0x086d), 0x01 },
	{ CCI_REG8(0x086e), 0x00 },
	{ CCI_REG8(0x086f), 0x00 },
	{ CCI_REG8(0x0870), 0x01 },
	{ CCI_REG8(0x0871), 0x01 },
	{ CCI_REG8(0x0872), 0x61 },
	{ CCI_REG8(0x0873), 0x00 },
	{ CCI_REG8(0x0874), 0x02 },
	{ CCI_REG8(0x0875), 0x01 },
	{ CCI_REG8(0x0876), 0xf4 },
	{ CCI_REG8(0x0877), 0x00 },
	{ CCI_REG8(0x0878), 0x03 },
	{ CCI_REG8(0x0879), 0x02 },
	{ CCI_REG8(0x087a), 0xbb },
	{ CCI_REG8(0x087b), 0x00 },
	{ CCI_REG8(0x087c), 0x04 },
	{ CCI_REG8(0x087d), 0x03 },
	{ CCI_REG8(0x087e), 0xe5 },
	{ CCI_REG8(0x087f), 0x00 },
	{ CCI_REG8(0x0880), 0x05 },
	{ CCI_REG8(0x0881), 0x05 },
	{ CCI_REG8(0x0882), 0x73 },
	{ CCI_REG8(0x0883), 0x00 },
	{ CCI_REG8(0x0884), 0x06 },
	{ CCI_REG8(0x0885), 0x07 },
	{ CCI_REG8(0x0886), 0xd6 },
	{ CCI_REG8(0x0887), 0x10 },
	{ CCI_REG8(0x0888), 0x05 },
	{ CCI_REG8(0x0889), 0x0a },
	{ CCI_REG8(0x088a), 0xfb },
	{ CCI_REG8(0x088b), 0x10 },
	{ CCI_REG8(0x088c), 0x06 },
	{ CCI_REG8(0x088d), 0x0f },
	{ CCI_REG8(0x088e), 0x89 },
	{ CCI_REG8(0x088f), 0x14 },
	{ CCI_REG8(0x0890), 0xb6 },
	{ CCI_REG8(0x0891), 0x1f },
	{ CCI_REG8(0x0892), 0x90 },
	{ CCI_REG8(0x0893), 0x1a },
	{ CCI_REG8(0x0894), 0x66 },
	{ CCI_REG8(0x0895), 0x01 },
	{ CCI_REG8(0x0896), 0x46 },
	{ CCI_REG8(0x0897), 0x02 },
	{ CCI_REG8(0x0898), 0x01 },
	{ CCI_REG8(0x0899), 0x01 },
	{ CCI_REG8(0x089a), 0x01 },
	{ CCI_REG8(0x089b), 0x03 },
	{ CCI_REG8(0x089c), 0x4c },
	{ CCI_REG8(0x089d), 0x04 },
	{ CCI_REG8(0x089e), 0xff },
	{ CCI_REG8(0x089f), 0xff },
	{ CCI_REG8(0x08a0), 0x99 },
	{ CCI_REG8(0x08a1), 0x02 },
	{ CCI_REG8(0x08a2), 0x02 },
	{ CCI_REG8(0x08a3), 0x04 },
	{ CCI_REG8(0x08a4), 0x02 },
	{ CCI_REG8(0x08a5), 0x0e },
	{ CCI_REG8(0x08a6), 0x02 },
	{ CCI_REG8(0x08a7), 0x03 },
	{ CCI_REG8(0x08a8), 0x40 },
	{ CCI_REG8(0x08a9), 0x04 },
	{ CCI_REG8(0x08aa), 0xff },
	{ CCI_REG8(0x08ab), 0xff },
	{ CCI_REG8(0x08ac), 0x00 },
	{ CCI_REG8(0x05ac), 0x01 },
	{ CCI_REG8(0x0207), 0xc4 },
	{ CCI_REG8(0x05a0), 0xc2 },
	{ CCI_REG8(0x01c0), 0x01 },
	{ CCI_REG8(0x0096), 0x81 },
	{ CCI_REG8(0x0097), 0x08 },
	{ CCI_REG8(0x0098), 0x87 },
	{ CCI_REG8(0x0204), 0x04 },
	{ CCI_REG8(0x0205), 0x00 },
	{ CCI_REG8(0x0208), 0x01 },
	{ CCI_REG8(0x0209), 0x6f },
	{ CCI_REG8(0x0351), 0x00 },
	{ CCI_REG8(0x0352), 0x04 },
	{ CCI_REG8(0x0353), 0x00 },
	{ CCI_REG8(0x0354), 0x04 },
	{ CCI_REG8(0x034c), 0x09 },
	{ CCI_REG8(0x034d), 0x10 },
	{ CCI_REG8(0x034e), 0x06 },
	{ CCI_REG8(0x034f), 0xd0 },
	{ CCI_REG8(0x0180), 0x44 },
	{ CCI_REG8(0x0181), 0xf0 },
	{ CCI_REG8(0x0185), 0x01 },
	{ CCI_REG8(0x0103), 0x10 },
	{ CCI_REG8(0x0106), 0x39 },
	{ CCI_REG8(0x0114), 0x03 },
	{ CCI_REG8(0x0115), 0x20 },
	{ CCI_REG8(0x0121), 0x05 },
	{ CCI_REG8(0x0122), 0x07 },
	{ CCI_REG8(0x0123), 0x17 },
	{ CCI_REG8(0x0124), 0x00 },
	{ CCI_REG8(0x0125), 0x16 },
	{ CCI_REG8(0x0126), 0x08 },
	{ CCI_REG8(0x0128), 0xf0 },
	{ CCI_REG8(0x0129), 0x07 },
	{ CCI_REG8(0x012a), 0x09 },
	{ CCI_REG8(0x012b), 0x09 },
	{ CCI_REG8(0x0a70), 0x11 },
	{ CCI_REG8(0x0313), 0x80 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x0a70), 0x00 },
	{ CCI_REG8(0x0070), 0x05 },
	{ CCI_REG8(0x0089), 0x03 },
	{ CCI_REG8(0x009b), 0x40 },
	{ CCI_REG8(0x00a4), 0x80 },
	{ CCI_REG8(0x00a0), 0x05 },
	{ CCI_REG8(0x00a6), 0x07 },
	{ CCI_REG8(0x0080), 0xd2 },
	{ CCI_REG8(0x00c1), 0x80 },
	{ CCI_REG8(0x00c2), 0x11 },
	{ CCI_REG8(0x024d), 0x01 },
	{ CCI_REG8(0x0084), 0x10 },
	{ CCI_REG8(0x0268), 0x00 },
	{ CCI_REG8(0x031c), 0x9f },
};

static const struct cci_reg_sequence mode_4640x3488[] = {
	{ CCI_REG8(0x0315), 0xd7 },
	{ CCI_REG8(0x03a2), 0x0f },
	{ CCI_REG8(0x0321), 0x10 },
	{ CCI_REG8(0x0c0c), 0x33 },
	{ CCI_REG8(0x0187), 0x40 },
	{ CCI_REG8(0x0188), 0x5f },
	{ CCI_REG8(0x0335), 0x51 },
	{ CCI_REG8(0x0336), 0x97 },
	{ CCI_REG8(0x0314), 0x11 },
	{ CCI_REG8(0x031a), 0x00 },
	{ CCI_REG8(0x0337), 0x05 },
	{ CCI_REG8(0x0316), 0x08 },
	{ CCI_REG8(0x0c0e), 0x40 },
	{ CCI_REG8(0x0c0d), 0xac },
	{ CCI_REG8(0x0334), 0x40 },
	{ CCI_REG8(0x031c), 0xe0 },
	{ CCI_REG8(0x0311), 0xf8 },
	{ CCI_REG8(0x0268), 0x03 },
	{ CCI_REG8(0x0218), 0x00 },
	{ CCI_REG8(0x0241), 0x80 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x04 },
	{ CCI_REG8(0x034a), 0x0d },
	{ CCI_REG8(0x034b), 0xb0 },
	{ CCI_REG8(0x0342), 0x07 },
	{ CCI_REG8(0x0343), 0x4e },
	{ CCI_REG8(0x0226), 0x00 },
	{ CCI_REG8(0x0227), 0x40 },
	{ CCI_REG8(0x0202), 0x0a },
	{ CCI_REG8(0x0203), 0xaa },
	{ CCI_REG8(0x0340), 0x0e },
	{ CCI_REG8(0x0341), 0x10 },
	{ CCI_REG8(0x0e24), 0x04 },
	{ CCI_REG8(0x0e25), 0x04 },
	{ CCI_REG8(0x0e2c), 0x0c },
	{ CCI_REG8(0x0e2d), 0x1a },
	{ CCI_REG8(0x0e37), 0x35 },
	{ CCI_REG8(0x0e38), 0x35 },
	{ CCI_REG8(0x0e17), 0x48 },
	{ CCI_REG8(0x0e18), 0x4b },
	{ CCI_REG8(0x0e19), 0x56 },
	{ CCI_REG8(0x0e1a), 0x58 },
	{ CCI_REG8(0x0e49), 0x4c },
	{ CCI_REG8(0x0e2b), 0x60 },
	{ CCI_REG8(0x0e0c), 0x2a },
	{ CCI_REG8(0x0e28), 0x2a },
	{ CCI_REG8(0x0210), 0x53 },
	{ CCI_REG8(0x02b5), 0xa4 },
	{ CCI_REG8(0x02b6), 0x82 },
	{ CCI_REG8(0x02b7), 0x08 },
	{ CCI_REG8(0x02b8), 0x03 },
	{ CCI_REG8(0x0c07), 0x6c },
	{ CCI_REG8(0x0c46), 0xfd },
	{ CCI_REG8(0x0c47), 0x5e },
	{ CCI_REG8(0x0e43), 0x80 },
	{ CCI_REG8(0x0e45), 0x00 },
	{ CCI_REG8(0x031c), 0x80 },
	{ CCI_REG8(0x03fe), 0x10 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x9f },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x80 },
	{ CCI_REG8(0x03fe), 0x10 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0x9f },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x031c), 0xe0 },
	{ CCI_REG8(0x0360), 0x01 },
	{ CCI_REG8(0x0360), 0x00 },
	{ CCI_REG8(0x0a67), 0x80 },
	{ CCI_REG8(0x0313), 0x00 },
	{ CCI_REG8(0x0ace), 0x08 },
	{ CCI_REG8(0x0a53), 0x04 },
	{ CCI_REG8(0x0a65), 0x05 },
	{ CCI_REG8(0x0a68), 0x11 },
	{ CCI_REG8(0x0a58), 0x00 },
	{ CCI_REG8(0x00a4), 0x00 },
	{ CCI_REG8(0x00a5), 0x01 },
	{ CCI_REG8(0x00a2), 0x00 },
	{ CCI_REG8(0x00a3), 0x00 },
	{ CCI_REG8(0x00ab), 0x00 },
	{ CCI_REG8(0x00ac), 0x00 },
	{ CCI_REG8(0x00a7), 0x0d },
	{ CCI_REG8(0x00a8), 0xb0 },
	{ CCI_REG8(0x00a9), 0x12 },
	{ CCI_REG8(0x00aa), 0x30 },
	{ CCI_REG8(0x0a85), 0x1e },
	{ CCI_REG8(0x0a86), 0xa8 },
	{ CCI_REG8(0x0a8a), 0x00 },
	{ CCI_REG8(0x0a8b), 0xe0 },
	{ CCI_REG8(0x0a8c), 0x1e },
	{ CCI_REG8(0x0a8d), 0x10 },
	{ CCI_REG8(0x0a90), 0x08 },
	{ CCI_REG8(0x0a91), 0x1c },
	{ CCI_REG8(0x0a92), 0x78 },
	{ CCI_REG8(0x0a71), 0xd2 },
	{ CCI_REG8(0x0a72), 0x12 },
	{ CCI_REG8(0x0a73), 0x60 },
	{ CCI_REG8(0x0a75), 0x41 },
	{ CCI_REG8(0x0a70), 0x81 },
	{ CCI_REG8(0x0313), 0x80 },
	{ CCI_REG8(0x0042), 0x40 },
	{ CCI_REG8(0x0056), 0x0c },
	{ CCI_REG8(0x0488), 0x04 },
	{ CCI_REG8(0x048a), 0x04 },
	{ CCI_REG8(0x048c), 0x04 },
	{ CCI_REG8(0x048e), 0x04 },
	{ CCI_REG8(0x05a0), 0x82 },
	{ CCI_REG8(0x05ac), 0x00 },
	{ CCI_REG8(0x05ad), 0x01 },
	{ CCI_REG8(0x0597), 0x41 },
	{ CCI_REG8(0x059a), 0x00 },
	{ CCI_REG8(0x059b), 0x00 },
	{ CCI_REG8(0x059c), 0x01 },
	{ CCI_REG8(0x05a3), 0x09 },
	{ CCI_REG8(0x05a4), 0x05 },
	{ CCI_REG8(0x05ab), 0x09 },
	{ CCI_REG8(0x05ae), 0x00 },
	{ CCI_REG8(0x0108), 0x48 },
	{ CCI_REG8(0x010b), 0x12 },
	{ CCI_REG8(0x01c1), 0x67 },
	{ CCI_REG8(0x01c2), 0x00 },
	{ CCI_REG8(0x0800), 0x05 },
	{ CCI_REG8(0x0801), 0x06 },
	{ CCI_REG8(0x0802), 0x0a },
	{ CCI_REG8(0x0803), 0x0d },
	{ CCI_REG8(0x0804), 0x12 },
	{ CCI_REG8(0x0805), 0x17 },
	{ CCI_REG8(0x0806), 0x22 },
	{ CCI_REG8(0x0807), 0x2e },
	{ CCI_REG8(0x0808), 0x02 },
	{ CCI_REG8(0x0809), 0xb8 },
	{ CCI_REG8(0x080a), 0x0e },
	{ CCI_REG8(0x080b), 0x24 },
	{ CCI_REG8(0x080c), 0x0e },
	{ CCI_REG8(0x080d), 0x25 },
	{ CCI_REG8(0x080e), 0x0e },
	{ CCI_REG8(0x080f), 0x32 },
	{ CCI_REG8(0x0810), 0x0e },
	{ CCI_REG8(0x0811), 0x33 },
	{ CCI_REG8(0x0812), 0x3c },
	{ CCI_REG8(0x0813), 0x04 },
	{ CCI_REG8(0x0814), 0x04 },
	{ CCI_REG8(0x0815), 0x01 },
	{ CCI_REG8(0x0816), 0x08 },
	{ CCI_REG8(0x0817), 0x3c },
	{ CCI_REG8(0x0818), 0x04 },
	{ CCI_REG8(0x0819), 0x04 },
	{ CCI_REG8(0x081a), 0x01 },
	{ CCI_REG8(0x081b), 0x02 },
	{ CCI_REG8(0x081c), 0x3c },
	{ CCI_REG8(0x081d), 0x04 },
	{ CCI_REG8(0x081e), 0x04 },
	{ CCI_REG8(0x081f), 0x00 },
	{ CCI_REG8(0x0820), 0x1c },
	{ CCI_REG8(0x0821), 0x2c },
	{ CCI_REG8(0x0822), 0x04 },
	{ CCI_REG8(0x0823), 0x04 },
	{ CCI_REG8(0x0824), 0x01 },
	{ CCI_REG8(0x0825), 0x02 },
	{ CCI_REG8(0x0826), 0x2c },
	{ CCI_REG8(0x0827), 0x04 },
	{ CCI_REG8(0x0828), 0x04 },
	{ CCI_REG8(0x0829), 0x00 },
	{ CCI_REG8(0x082a), 0x1c },
	{ CCI_REG8(0x082b), 0x04 },
	{ CCI_REG8(0x082c), 0x04 },
	{ CCI_REG8(0x082d), 0x04 },
	{ CCI_REG8(0x082e), 0x01 },
	{ CCI_REG8(0x082f), 0x04 },
	{ CCI_REG8(0x0830), 0x04 },
	{ CCI_REG8(0x0831), 0x06 },
	{ CCI_REG8(0x0832), 0x06 },
	{ CCI_REG8(0x0833), 0x00 },
	{ CCI_REG8(0x0834), 0x1e },
	{ CCI_REG8(0x0835), 0x04 },
	{ CCI_REG8(0x0836), 0x06 },
	{ CCI_REG8(0x0837), 0x06 },
	{ CCI_REG8(0x0838), 0x00 },
	{ CCI_REG8(0x0839), 0x16 },
	{ CCI_REG8(0x083a), 0x04 },
	{ CCI_REG8(0x083b), 0x06 },
	{ CCI_REG8(0x083c), 0x06 },
	{ CCI_REG8(0x083d), 0x00 },
	{ CCI_REG8(0x083e), 0x10 },
	{ CCI_REG8(0x083f), 0x00 },
	{ CCI_REG8(0x0840), 0x00 },
	{ CCI_REG8(0x0841), 0x01 },
	{ CCI_REG8(0x0842), 0x00 },
	{ CCI_REG8(0x0843), 0x01 },
	{ CCI_REG8(0x0844), 0x00 },
	{ CCI_REG8(0x0845), 0x00 },
	{ CCI_REG8(0x0846), 0x02 },
	{ CCI_REG8(0x0847), 0x01 },
	{ CCI_REG8(0x0848), 0x6c },
	{ CCI_REG8(0x0849), 0x00 },
	{ CCI_REG8(0x084a), 0x03 },
	{ CCI_REG8(0x084b), 0x01 },
	{ CCI_REG8(0x084c), 0xfd },
	{ CCI_REG8(0x084d), 0x00 },
	{ CCI_REG8(0x084e), 0x04 },
	{ CCI_REG8(0x084f), 0x02 },
	{ CCI_REG8(0x0850), 0xd7 },
	{ CCI_REG8(0x0851), 0x00 },
	{ CCI_REG8(0x0852), 0x05 },
	{ CCI_REG8(0x0853), 0x03 },
	{ CCI_REG8(0x0854), 0xf8 },
	{ CCI_REG8(0x0855), 0x00 },
	{ CCI_REG8(0x0856), 0x06 },
	{ CCI_REG8(0x0857), 0x05 },
	{ CCI_REG8(0x0858), 0xb3 },
	{ CCI_REG8(0x0859), 0x10 },
	{ CCI_REG8(0x085a), 0x05 },
	{ CCI_REG8(0x085b), 0x07 },
	{ CCI_REG8(0x085c), 0xfb },
	{ CCI_REG8(0x085d), 0x10 },
	{ CCI_REG8(0x085e), 0x06 },
	{ CCI_REG8(0x085f), 0x0b },
	{ CCI_REG8(0x0860), 0x50 },
	{ CCI_REG8(0x0861), 0x14 },
	{ CCI_REG8(0x0862), 0xb6 },
	{ CCI_REG8(0x0863), 0x0f },
	{ CCI_REG8(0x0864), 0xb6 },
	{ CCI_REG8(0x0865), 0x17 },
	{ CCI_REG8(0x0866), 0xf6 },
	{ CCI_REG8(0x0867), 0x01 },
	{ CCI_REG8(0x0868), 0x46 },
	{ CCI_REG8(0x0869), 0x02 },
	{ CCI_REG8(0x086a), 0x01 },
	{ CCI_REG8(0x086b), 0x01 },
	{ CCI_REG8(0x086c), 0x01 },
	{ CCI_REG8(0x086d), 0x03 },
	{ CCI_REG8(0x086e), 0x4c },
	{ CCI_REG8(0x086f), 0x04 },
	{ CCI_REG8(0x0870), 0xff },
	{ CCI_REG8(0x0871), 0xff },
	{ CCI_REG8(0x0872), 0x99 },
	{ CCI_REG8(0x0873), 0x02 },
	{ CCI_REG8(0x0874), 0x02 },
	{ CCI_REG8(0x0875), 0x04 },
	{ CCI_REG8(0x0876), 0x02 },
	{ CCI_REG8(0x0877), 0x0e },
	{ CCI_REG8(0x0878), 0x02 },
	{ CCI_REG8(0x0879), 0x03 },
	{ CCI_REG8(0x087a), 0x40 },
	{ CCI_REG8(0x087b), 0x04 },
	{ CCI_REG8(0x087c), 0xff },
	{ CCI_REG8(0x087d), 0xff },
	{ CCI_REG8(0x087e), 0x00 },
	{ CCI_REG8(0x05ac), 0x01 },
	{ CCI_REG8(0x0207), 0xc4 },
	{ CCI_REG8(0x05a0), 0xc2 },
	{ CCI_REG8(0x01c0), 0x01 },
	{ CCI_REG8(0x0096), 0xc1 },
	{ CCI_REG8(0x0097), 0x08 },
	{ CCI_REG8(0x0098), 0xc7 },
	{ CCI_REG8(0x0204), 0x04 },
	{ CCI_REG8(0x0205), 0x00 },
	{ CCI_REG8(0x0208), 0x01 },
	{ CCI_REG8(0x0209), 0x5a },
	{ CCI_REG8(0x0351), 0x00 },
	{ CCI_REG8(0x0352), 0x08 },
	{ CCI_REG8(0x0353), 0x00 },
	{ CCI_REG8(0x0354), 0x08 },
	{ CCI_REG8(0x034c), 0x12 },
	{ CCI_REG8(0x034d), 0x20 },
	{ CCI_REG8(0x034e), 0x0d },
	{ CCI_REG8(0x034f), 0xa0 },
	{ CCI_REG8(0x0180), 0x46 },
	{ CCI_REG8(0x0181), 0xf0 },
	{ CCI_REG8(0x0185), 0x01 },
	{ CCI_REG8(0x0103), 0x10 },
	{ CCI_REG8(0x0106), 0x39 },
	{ CCI_REG8(0x0114), 0x03 },
	{ CCI_REG8(0x0115), 0x20 },
	{ CCI_REG8(0x0121), 0x0b },
	{ CCI_REG8(0x0122), 0x0d },
	{ CCI_REG8(0x0123), 0x31 },
	{ CCI_REG8(0x0124), 0x01 },
	{ CCI_REG8(0x0125), 0x11 },
	{ CCI_REG8(0x0126), 0x0d },
	{ CCI_REG8(0x0128), 0xf0 },
	{ CCI_REG8(0x0129), 0x0c },
	{ CCI_REG8(0x012a), 0x13 },
	{ CCI_REG8(0x012b), 0x0e },
	{ CCI_REG8(0x0a70), 0x11 },
	{ CCI_REG8(0x0313), 0x80 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x03fe), 0x00 },
	{ CCI_REG8(0x0a70), 0x00 },
	{ CCI_REG8(0x0070), 0x05 },
	{ CCI_REG8(0x0089), 0x03 },
	{ CCI_REG8(0x009b), 0x40 },
	{ CCI_REG8(0x00a4), 0x00 },
	{ CCI_REG8(0x00a0), 0x04 },
	{ CCI_REG8(0x00a6), 0x07 },
	{ CCI_REG8(0x0080), 0x02 },
	{ CCI_REG8(0x00c1), 0x00 },
	{ CCI_REG8(0x00c2), 0x10 },
	{ CCI_REG8(0x024d), 0x00 },
	{ CCI_REG8(0x0084), 0x10 },
	{ CCI_REG8(0x0268), 0x00 },
	{ CCI_REG8(0x031c), 0x9f },
};

static const struct gc16b3_mode gc16b3_modes[] = {
	{
		.width = 4640,
		.height = 3488,
		.reg_list = {
			.num_of_regs = ARRAY_SIZE(mode_4640x3488),
			.regs = mode_4640x3488,
		},
		.hts = 5508,
		.vts_def = 3664,
		.vts_min = 3664,
	},
	{
		.width = 2320,
		.height = 1744,
		.reg_list = {
			.num_of_regs = ARRAY_SIZE(mode_2320x1744),
			.regs = mode_2320x1744,
		},
		.hts = 5508,
		.vts_def = 3664,
		.vts_min = 3664,
	},
};

static inline struct gc16b3 *to_gc16b3(struct v4l2_subdev *sd)
{
	return container_of(sd, struct gc16b3, sd);
}

static int gc16b3_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc16b3 *gc16b3 = to_gc16b3(sd);
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(gc16b3_supply_name),
				    gc16b3->supplies);
	if (ret < 0) {
		dev_err(gc16b3->dev, "failed to enable regulators: %d\n", ret);
		return ret;
	}

	ret = clk_prepare_enable(gc16b3->xclk);
	if (ret < 0) {
		regulator_bulk_disable(ARRAY_SIZE(gc16b3_supply_name),
				       gc16b3->supplies);
		dev_err(gc16b3->dev, "clk prepare enable failed: %d\n", ret);
		return ret;
	}

	fsleep(GC16B3_SLEEP_US);
	gpiod_set_value_cansleep(gc16b3->reset_gpio, 0);
	fsleep(5 * USEC_PER_MSEC);

	return 0;
}

static int gc16b3_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc16b3 *gc16b3 = to_gc16b3(sd);

	gpiod_set_value_cansleep(gc16b3->reset_gpio, 1);
	clk_disable_unprepare(gc16b3->xclk);
	regulator_bulk_disable(ARRAY_SIZE(gc16b3_supply_name),
			       gc16b3->supplies);

	return 0;
}

static int gc16b3_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct gc16b3 *gc16b3 = container_of(ctrl->handler, struct gc16b3, ctrls);
	struct v4l2_subdev_state *state;
	const struct v4l2_mbus_framefmt *format;
	int ret = 0;

	state = v4l2_subdev_get_locked_active_state(&gc16b3->sd);
	format = v4l2_subdev_state_get_format(state, 0);

	if (ctrl->id == V4L2_CID_VBLANK) {
		s64 exposure_max = format->height + ctrl->val - GC16B3_EXP_MARGIN;

		__v4l2_ctrl_modify_range(gc16b3->exposure,
					 gc16b3->exposure->minimum,
					 exposure_max, gc16b3->exposure->step,
					 exposure_max);
	}

	if (!pm_runtime_get_if_active(gc16b3->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		ret = cci_write(gc16b3->regmap, GC16B3_REG_EXP, ctrl->val, NULL);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(gc16b3->regmap, GC16B3_REG_AGAIN, ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(gc16b3->regmap, GC16B3_REG_FRAME_LENGTH,
				gc16b3->cur_mode->height + ctrl->val, NULL);
		break;
	case V4L2_CID_HFLIP:
		ret = cci_update_bits(gc16b3->regmap, GC16B3_REG_FLIP,
				      GC16B3_FLIP_H_MASK,
				      ctrl->val ? GC16B3_FLIP_H_MASK : 0, NULL);
		break;
	case V4L2_CID_VFLIP:
		ret = cci_update_bits(gc16b3->regmap, GC16B3_REG_FLIP,
				      GC16B3_FLIP_V_MASK,
				      ctrl->val ? GC16B3_FLIP_V_MASK : 0, NULL);
		break;
	default:
		break;
	}

	pm_runtime_put(gc16b3->dev);
	return ret;
}

static const struct v4l2_ctrl_ops gc16b3_ctrl_ops = {
	.s_ctrl = gc16b3_set_ctrl,
};

static int gc16b3_s_stream(struct v4l2_subdev *sd, int enable)
{
	struct gc16b3 *gc16b3 = to_gc16b3(sd);
	struct v4l2_subdev_state *state;
	int ret;

	state = v4l2_subdev_lock_and_get_active_state(sd);

	if (enable) {
		ret = pm_runtime_resume_and_get(gc16b3->dev);
		if (ret < 0)
			goto unlock;

		ret = cci_multi_reg_write(gc16b3->regmap, gc16b3_init_regs,
					  ARRAY_SIZE(gc16b3_init_regs), NULL);
		if (ret)
			goto err_rpm_put;

		ret = cci_multi_reg_write(gc16b3->regmap,
					  gc16b3->cur_mode->reg_list.regs,
					  gc16b3->cur_mode->reg_list.num_of_regs,
					  NULL);
		if (ret)
			goto err_rpm_put;

		ret = __v4l2_ctrl_handler_setup(&gc16b3->ctrls);
		if (ret)
			goto err_rpm_put;

		ret = cci_write(gc16b3->regmap, GC16B3_REG_STREAM, 0x01, NULL);
		if (ret)
			goto err_rpm_put;
	} else {
		ret = cci_write(gc16b3->regmap, GC16B3_REG_STREAM, 0x80, NULL);
		pm_runtime_put(gc16b3->dev);
	}

unlock:
	v4l2_subdev_unlock_state(state);
	return ret;

err_rpm_put:
	pm_runtime_put(gc16b3->dev);
	goto unlock;
}

static int gc16b3_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;
	code->code = GC16B3_MBUS_CODE;
	return 0;
}

static int gc16b3_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(gc16b3_modes) || fse->code != GC16B3_MBUS_CODE)
		return -EINVAL;
	fse->min_width = gc16b3_modes[fse->index].width;
	fse->max_width = gc16b3_modes[fse->index].width;
	fse->min_height = gc16b3_modes[fse->index].height;
	fse->max_height = gc16b3_modes[fse->index].height;
	return 0;
}

static void gc16b3_update_pad_format(const struct gc16b3_mode *mode,
				     struct v4l2_mbus_framefmt *fmt)
{
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->code = GC16B3_MBUS_CODE;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_MAP_YCBCR_ENC_DEFAULT(fmt->colorspace);
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int gc16b3_set_format(struct v4l2_subdev *sd,
			     const struct v4l2_subdev_client_info *ci,
			     struct v4l2_subdev_state *state,
			     struct v4l2_subdev_format *fmt)
{
	struct gc16b3 *gc16b3 = to_gc16b3(sd);
	struct v4l2_mbus_framefmt *mbus_fmt;
	struct v4l2_rect *crop;
	const struct gc16b3_mode *mode;

	mode = v4l2_find_nearest_size(gc16b3_modes, ARRAY_SIZE(gc16b3_modes),
				      width, height, fmt->format.width,
				      fmt->format.height);

	crop = v4l2_subdev_state_get_crop(state, 0);
	crop->width = mode->width;
	crop->height = mode->height;

	gc16b3_update_pad_format(mode, &fmt->format);
	mbus_fmt = v4l2_subdev_state_get_format(state, 0);
	*mbus_fmt = fmt->format;

	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY)
		return 0;

	gc16b3->cur_mode = mode;
	__v4l2_ctrl_modify_range(gc16b3->vblank,
				 mode->vts_min - mode->height,
				 GC16B3_VTS_MAX - mode->height, 1,
				 mode->vts_def - mode->height);
	__v4l2_ctrl_modify_range(gc16b3->hblank,
				 mode->hts - mode->width,
				 mode->hts - mode->width, 1,
				 mode->hts - mode->width);
	__v4l2_ctrl_modify_range(gc16b3->exposure, GC16B3_EXP_MIN,
				 mode->vts_def - GC16B3_EXP_MARGIN,
				 GC16B3_EXP_STEP,
				 mode->vts_def - GC16B3_EXP_MARGIN);

	return 0;
}

static int gc16b3_get_selection(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_selection *sel)
{
	switch (sel->target) {
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP:
		sel->r = *v4l2_subdev_state_get_crop(state, 0);
		break;
	case V4L2_SEL_TGT_CROP_BOUNDS:
		sel->r.top = 0;
		sel->r.left = 0;
		sel->r.width = GC16B3_NATIVE_WIDTH;
		sel->r.height = GC16B3_NATIVE_HEIGHT;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int gc16b3_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.code = GC16B3_MBUS_CODE,
			.width = gc16b3_modes[1].width,
			.height = gc16b3_modes[1].height,
		},
	};

	return gc16b3_set_format(sd, NULL, state, &fmt);
}

static const struct v4l2_subdev_video_ops gc16b3_video_ops = {
	.s_stream = gc16b3_s_stream,
};

static const struct v4l2_subdev_pad_ops gc16b3_subdev_pad_ops = {
	.enum_mbus_code = gc16b3_enum_mbus_code,
	.enum_frame_size = gc16b3_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = gc16b3_set_format,
	.get_selection = gc16b3_get_selection,
};

static const struct v4l2_subdev_ops gc16b3_subdev_ops = {
	.video = &gc16b3_video_ops,
	.pad = &gc16b3_subdev_pad_ops,
};

static const struct v4l2_subdev_internal_ops gc16b3_internal_ops = {
	.init_state = gc16b3_init_state,
};

static int gc16b3_parse_fwnode(struct gc16b3 *gc16b3)
{
	struct fwnode_handle *endpoint;
	struct v4l2_fwnode_endpoint bus_cfg = {
		.bus_type = V4L2_MBUS_CSI2_DPHY,
	};
	int ret;

	endpoint = fwnode_graph_get_endpoint_by_id(dev_fwnode(gc16b3->dev), 0, 0,
						   FWNODE_GRAPH_ENDPOINT_NEXT);
	if (!endpoint)
		return -EINVAL;

	ret = v4l2_fwnode_endpoint_alloc_parse(endpoint, &bus_cfg);
	if (!ret)
		ret = v4l2_link_freq_to_bitmap(gc16b3->dev,
					       bus_cfg.link_frequencies,
					       bus_cfg.nr_of_link_frequencies,
					       gc16b3_link_freq_menu_items,
					       ARRAY_SIZE(gc16b3_link_freq_menu_items),
					       &gc16b3->link_freq_bitmap);

	v4l2_fwnode_endpoint_free(&bus_cfg);
	fwnode_handle_put(endpoint);
	return ret;
}

static int gc16b3_init_controls(struct gc16b3 *gc16b3)
{
	struct i2c_client *client = v4l2_get_subdevdata(&gc16b3->sd);
	struct v4l2_ctrl_handler *ctrl_hdlr = &gc16b3->ctrls;
	struct v4l2_fwnode_device_properties props;
	const struct gc16b3_mode *mode = gc16b3->cur_mode;
	s64 exposure_max, h_blank;
	u64 pixel_rate;
	int ret;

	ret = v4l2_ctrl_handler_init(ctrl_hdlr, 8);
	if (ret)
		return ret;

	v4l2_ctrl_new_std(ctrl_hdlr, &gc16b3_ctrl_ops, V4L2_CID_HFLIP, 0, 1, 1, 0);
	v4l2_ctrl_new_std(ctrl_hdlr, &gc16b3_ctrl_ops, V4L2_CID_VFLIP, 0, 1, 1, 0);

	gc16b3->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr, &gc16b3_ctrl_ops,
						   V4L2_CID_LINK_FREQ,
						   __fls(gc16b3->link_freq_bitmap), 0,
						   gc16b3_link_freq_menu_items);
	if (gc16b3->link_freq)
		gc16b3->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	pixel_rate = div_u64(gc16b3_link_freq_menu_items[0] * 2 * GC16B3_DATA_LANES,
			     GC16B3_RGB_DEPTH);
	gc16b3->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &gc16b3_ctrl_ops,
						V4L2_CID_PIXEL_RATE, 0,
						pixel_rate, 1, pixel_rate);

	gc16b3->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &gc16b3_ctrl_ops,
					    V4L2_CID_VBLANK,
					    mode->vts_min - mode->height,
					    GC16B3_VTS_MAX - mode->height,
					    1, mode->vts_def - mode->height);

	h_blank = mode->hts - mode->width;
	gc16b3->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &gc16b3_ctrl_ops,
					    V4L2_CID_HBLANK, h_blank, h_blank,
					    1, h_blank);
	if (gc16b3->hblank)
		gc16b3->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	v4l2_ctrl_new_std(ctrl_hdlr, &gc16b3_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  GC16B3_AGAIN_MIN, GC16B3_AGAIN_MAX,
			  GC16B3_AGAIN_STEP, GC16B3_AGAIN_MIN);

	exposure_max = mode->vts_def - GC16B3_EXP_MARGIN;
	gc16b3->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &gc16b3_ctrl_ops,
					      V4L2_CID_EXPOSURE, GC16B3_EXP_MIN,
					      exposure_max, GC16B3_EXP_STEP,
					      exposure_max);

	ret = v4l2_fwnode_device_parse(&client->dev, &props);
	if (ret)
		goto error_ctrls;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &gc16b3_ctrl_ops, &props);
	if (ret)
		goto error_ctrls;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		goto error_ctrls;
	}

	gc16b3->sd.ctrl_handler = ctrl_hdlr;
	return 0;

error_ctrls:
	v4l2_ctrl_handler_free(ctrl_hdlr);
	return ret;
}

static int gc16b3_identify_module(struct gc16b3 *gc16b3)
{
	u64 val;
	int ret;

	ret = cci_read(gc16b3->regmap, GC16B3_REG_CHIP_ID, &val, NULL);
	if (ret) {
		dev_err(gc16b3->dev, "failed to read chip id: %d\n", ret);
		return ret;
	}

	if (val != GC16B3_CHIP_ID) {
		dev_err(gc16b3->dev, "chip id mismatch: 0x%04x != 0x%04llx\n",
			GC16B3_CHIP_ID, val);
		return -ENXIO;
	}

	dev_info(gc16b3->dev, "identified chip id 0x%04llx\n", val);
	return 0;
}

static int gc16b3_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gc16b3 *gc16b3;
	unsigned int i;
	int ret;

	gc16b3 = devm_kzalloc(dev, sizeof(*gc16b3), GFP_KERNEL);
	if (!gc16b3)
		return -ENOMEM;

	gc16b3->dev = dev;

	ret = gc16b3_parse_fwnode(gc16b3);
	if (ret)
		return ret;

	gc16b3->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(gc16b3->regmap))
		return dev_err_probe(dev, PTR_ERR(gc16b3->regmap),
				     "failed to init CCI\n");

	gc16b3->xclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(gc16b3->xclk))
		return dev_err_probe(dev, PTR_ERR(gc16b3->xclk),
				     "failed to get xclk\n");

	for (i = 0; i < ARRAY_SIZE(gc16b3_supply_name); i++)
		gc16b3->supplies[i].supply = gc16b3_supply_name[i];

	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(gc16b3_supply_name),
				      gc16b3->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	gc16b3->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(gc16b3->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(gc16b3->reset_gpio),
				     "failed to get reset gpio\n");

	v4l2_i2c_subdev_init(&gc16b3->sd, client, &gc16b3_subdev_ops);
	gc16b3->sd.internal_ops = &gc16b3_internal_ops;
	gc16b3->cur_mode = &gc16b3_modes[1];

	ret = gc16b3_power_on(gc16b3->dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on\n");

	ret = gc16b3_identify_module(gc16b3);
	if (ret)
		goto err_power_off;

	ret = gc16b3_init_controls(gc16b3);
	if (ret)
		goto err_power_off;

	gc16b3->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	gc16b3->pad.flags = MEDIA_PAD_FL_SOURCE;
	gc16b3->sd.dev = dev;
	gc16b3->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;

	ret = media_entity_pads_init(&gc16b3->sd.entity, 1, &gc16b3->pad);
	if (ret < 0)
		goto err_ctrls;

	gc16b3->sd.state_lock = gc16b3->ctrls.lock;
	ret = v4l2_subdev_init_finalize(&gc16b3->sd);
	if (ret < 0)
		goto err_media;

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);
	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	ret = v4l2_async_register_subdev_sensor(&gc16b3->sd);
	if (ret < 0)
		goto err_rpm;

	return 0;

err_rpm:
	pm_runtime_disable(dev);
	v4l2_subdev_cleanup(&gc16b3->sd);
err_media:
	media_entity_cleanup(&gc16b3->sd.entity);
err_ctrls:
	v4l2_ctrl_handler_free(&gc16b3->ctrls);
err_power_off:
	gc16b3_power_off(dev);
	return ret;
}

static void gc16b3_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct gc16b3 *gc16b3 = to_gc16b3(sd);

	v4l2_async_unregister_subdev(&gc16b3->sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&gc16b3->sd.entity);
	v4l2_ctrl_handler_free(&gc16b3->ctrls);

	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		gc16b3_power_off(gc16b3->dev);
	pm_runtime_set_suspended(&client->dev);
}

static const struct of_device_id gc16b3_of_match[] = {
	{ .compatible = "galaxycore,gc16b3" },
	{}
};
MODULE_DEVICE_TABLE(of, gc16b3_of_match);

static DEFINE_RUNTIME_DEV_PM_OPS(gc16b3_pm_ops, gc16b3_power_off, gc16b3_power_on, NULL);

static struct i2c_driver gc16b3_i2c_driver = {
	.driver = {
		.of_match_table = gc16b3_of_match,
		.pm = pm_ptr(&gc16b3_pm_ops),
		.name = "gc16b3",
	},
	.probe = gc16b3_probe,
	.remove = gc16b3_remove,
};
module_i2c_driver(gc16b3_i2c_driver);

MODULE_DESCRIPTION("GalaxyCore GC16B3C sensor driver");
MODULE_LICENSE("GPL");
