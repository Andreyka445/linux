// SPDX-License-Identifier: GPL-2.0
/*
 * Driver for Samsung S5KGN9SP image sensor
 */
#include <linux/array_size.h>
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/container_of.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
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

#define S5KGN9_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5KGN9_CHIP_ID			0x08e9

#define S5KGN9_REG_STREAM		CCI_REG8(0x0100)
#define S5KGN9_REG_FLIP			CCI_REG8(0x0101)
#define S5KGN9_FLIP_H_MASK		BIT(0)
#define S5KGN9_FLIP_V_MASK		BIT(1)

#define S5KGN9_REG_EXP			CCI_REG16(0x0202)
#define S5KGN9_EXP_MARGIN		32
#define S5KGN9_EXP_MIN			4
#define S5KGN9_EXP_STEP			1

#define S5KGN9_REG_AGAIN		CCI_REG16(0x0204)
#define S5KGN9_AGAIN_MIN		32
#define S5KGN9_AGAIN_MAX		(32 * 64)
#define S5KGN9_AGAIN_STEP		1

#define S5KGN9_REG_FRAME_LENGTH		CCI_REG16(0x0340)
#define S5KGN9_VTS_MAX			0xffff

#define S5KGN9_WIDTH			4080
#define S5KGN9_HEIGHT			3072
#define S5KGN9_HTS			5280
#define S5KGN9_VTS_DEF			6538

#define S5KGN9_DEFAULT_CLK_FREQ		(24 * HZ_PER_MHZ)
#define S5KGN9_MBUS_CODE		MEDIA_BUS_FMT_SGRBG10_1X10
#define S5KGN9_PIXEL_RATE		1313280000ULL
#define S5KGN9_SLEEP_US			(2 * USEC_PER_MSEC)

static const s64 s5kgn9_link_freq_menu_items[] = {
	1920000000ULL,
};

static const char *const s5kgn9_supply_name[] = {
	"avdd",
	"dvdd",
	"dovdd",
	"afvdd",
};

struct s5kgn9 {
	struct device *dev;
	struct regmap *regmap;
	struct v4l2_subdev sd;
	struct media_pad pad;

	struct clk *xclk;
	struct regulator_bulk_data supplies[ARRAY_SIZE(s5kgn9_supply_name)];
	struct gpio_desc *reset_gpio;

	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *hblank;

	unsigned long link_freq_bitmap;
};

static const struct cci_reg_sequence s5kgn9_init_regs[] = {
	{ CCI_REG16(0xFCFC), 0x2001 },
	{ CCI_REG16(0x3C10), 0x0548 },
	{ CCI_REG16(0x3C12), 0x0449 },
	{ CCI_REG16(0x3C14), 0x054A },
	{ CCI_REG16(0x3C16), 0xC0F8 },
	{ CCI_REG16(0x3C18), 0x6818 },
	{ CCI_REG16(0x3C1A), 0x511A },
	{ CCI_REG16(0x3C1C), 0xC0F8 },
	{ CCI_REG16(0x3C1E), 0x6C18 },
	{ CCI_REG16(0x3C20), 0xFFF7 },
	{ CCI_REG16(0x3C22), 0xD4BE },
	{ CCI_REG16(0x3C24), 0x2001 },
	{ CCI_REG16(0x3C26), 0x3C88 },
	{ CCI_REG16(0x3C28), 0x2001 },
	{ CCI_REG16(0x3C2A), 0x0880 },
	{ CCI_REG16(0x3C2C), 0x2001 },
	{ CCI_REG16(0x3C2E), 0xE300 },
	{ CCI_REG16(0x3C30), 0x7047 },
	{ CCI_REG16(0x3C32), 0x70B5 },
	{ CCI_REG16(0x3C34), 0x0A48 },
	{ CCI_REG16(0x3C36), 0x0022 },
	{ CCI_REG16(0x3C38), 0x046E },
	{ CCI_REG16(0x3C3A), 0x200C },
	{ CCI_REG16(0x3C3C), 0xA1B2 },
	{ CCI_REG16(0x3C3E), 0x0546 },
	{ CCI_REG16(0x3C40), 0xFFF7 },
	{ CCI_REG16(0x3C42), 0xE5FE },
	{ CCI_REG16(0x3C44), 0x00F0 },
	{ CCI_REG16(0x3C46), 0x10F8 },
	{ CCI_REG16(0x3C48), 0xA1B2 },
	{ CCI_REG16(0x3C4A), 0x0122 },
	{ CCI_REG16(0x3C4C), 0x2846 },
	{ CCI_REG16(0x3C4E), 0xFFF7 },
	{ CCI_REG16(0x3C50), 0xDEFE },
	{ CCI_REG16(0x3C52), 0x0448 },
	{ CCI_REG16(0x3C54), 0x0088 },
	{ CCI_REG16(0x3C56), 0x0349 },
	{ CCI_REG16(0x3C58), 0x2031 },
	{ CCI_REG16(0x3C5A), 0x0880 },
	{ CCI_REG16(0x3C5C), 0x70BD },
	{ CCI_REG16(0x3C5E), 0x0000 },
	{ CCI_REG16(0x3C60), 0x2001 },
	{ CCI_REG16(0x3C62), 0x1A60 },
	{ CCI_REG16(0x3C64), 0x4000 },
	{ CCI_REG16(0x3C66), 0xF864 },
	{ CCI_REG16(0x3C68), 0x4EF6 },
	{ CCI_REG16(0x3C6A), 0xC17C },
	{ CCI_REG16(0x3C6C), 0xC0F2 },
	{ CCI_REG16(0x3C6E), 0x010C },
	{ CCI_REG16(0x3C70), 0x6047 },
	{ CCI_REG16(0x3C72), 0x0000 },
	{ CCI_REG16(0x3C74), 0x0000 },
	{ CCI_REG16(0x3C76), 0x0000 },
	{ CCI_REG16(0x3C78), 0x0000 },
	{ CCI_REG16(0x3C7A), 0x0000 },
	{ CCI_REG16(0x3C7C), 0x08E9 },
	{ CCI_REG16(0x3C7E), 0x07CC },
	{ CCI_REG16(0x3C80), 0x0000 },
	{ CCI_REG16(0x3C82), 0x0000 },
	{ CCI_REG16(0x3C84), 0x0007 },
	{ CCI_REG16(0x3C86), 0xFFFF },
	{ CCI_REG16(0xFCFC), 0x2000 },
	{ CCI_REG16(0xD12C), 0x0001 },
	{ CCI_REG16(0xD12E), 0xEFC1 },
	{ CCI_REG16(0xD130), 0x2001 },
	{ CCI_REG16(0xD132), 0x3C33 },
	{ CCI_REG16(0x3CAE), 0x0D60 },
	{ CCI_REG16(0x3CB0), 0x0D61 },
	{ CCI_REG16(0x478C), 0x0000 },
	{ CCI_REG16(0x478E), 0x0000 },
	{ CCI_REG16(0x4790), 0x0000 },
	{ CCI_REG16(0x4792), 0x0000 },
	{ CCI_REG16(0x53EC), 0x0B00 },
	{ CCI_REG16(0x5CEA), 0x1940 },
	{ CCI_REG16(0x5CEC), 0x1948 },
	{ CCI_REG16(0x6226), 0x193C },
	{ CCI_REG16(0xCAC4), 0x03B2 },
	{ CCI_REG16(0xCAC6), 0x0701 },
	{ CCI_REG16(0xFCFC), 0x2001 },
	{ CCI_REG16(0xE310), 0x0001 },
	{ CCI_REG16(0xE320), 0x0001 },
	{ CCI_REG16(0xE322), 0x0001 },
	{ CCI_REG16(0xE340), 0x0200 },
	{ CCI_REG16(0xE342), 0x0600 },
	{ CCI_REG16(0xE360), 0x0005 },
	{ CCI_REG16(0xE362), 0x0002 },
	{ CCI_REG16(0xE380), 0x0400 },
	{ CCI_REG16(0xE382), 0x0800 },
	{ CCI_REG16(0xFCFC), 0x4000 },
	{ CCI_REG16(0x8D48), 0x000A },
	{ CCI_REG16(0x8D4A), 0x0002 },
	{ CCI_REG16(0x8D38), 0x001F },
	{ CCI_REG16(0x8D40), 0x0005 },
	{ CCI_REG16(0x8D3C), 0x0005 },
	{ CCI_REG16(0x8D3E), 0x0005 },
	{ CCI_REG16(0x8D42), 0x0005 },
	{ CCI_REG16(0x8D44), 0x0005 },
};

static const struct cci_reg_sequence s5kgn9_prev_regs[] = {
	{ CCI_REG16(0xFCFC), 0x2000 },
	{ CCI_REG16(0x0EDC), 0x0000 },
	{ CCI_REG16(0x0EDE), 0x0000 },
	{ CCI_REG16(0xFCFC), 0x4000 },
	{ CCI_REG16(0x0B30), 0x01FF },
	{ CCI_REG16(0xFCFC), 0x4000 },
	{ CCI_REG16(0xA102), 0x0B02 },
	{ CCI_REG16(0x0344), 0x0010 },
	{ CCI_REG16(0x0346), 0x0010 },
	{ CCI_REG16(0x0348), 0x1FEF },
	{ CCI_REG16(0x034A), 0x180F },
	{ CCI_REG16(0x034C), 0x0FF0 },
	{ CCI_REG16(0x034E), 0x0C00 },
	{ CCI_REG16(0x0340), 0x198A },
	{ CCI_REG16(0x0342), 0x14A0 },
	{ CCI_REG16(0x0900), 0x2222 },
	{ CCI_REG16(0x0380), 0x0002 },
	{ CCI_REG16(0x0382), 0x0002 },
	{ CCI_REG16(0x0384), 0x0002 },
	{ CCI_REG16(0x0386), 0x0002 },
	{ CCI_REG16(0x0350), 0x0000 },
	{ CCI_REG16(0x0352), 0x0000 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x013E), 0x0000 },
	{ CCI_REG16(0x0304), 0x0003 },
	{ CCI_REG16(0x0306), 0x0082 },
	{ CCI_REG16(0x030C), 0x0000 },
	{ CCI_REG16(0x030E), 0x0003 },
	{ CCI_REG16(0x0310), 0x0078 },
	{ CCI_REG16(0x0312), 0x0000 },
	{ CCI_REG16(0x0B08), 0x0000 },
	{ CCI_REG16(0x0BCA), 0x0101 },
	{ CCI_REG16(0x0BCC), 0x0100 },
	{ CCI_REG16(0x0202), 0x0004 },
	{ CCI_REG16(0x0226), 0x0100 },
	{ CCI_REG16(0x0702), 0x0000 },
	{ CCI_REG16(0x0704), 0x0000 },
	{ CCI_REG16(0x0204), 0x0020 },
	{ CCI_REG16(0x0206), 0x0020 },
	{ CCI_REG16(0x0112), 0x0A0A },
	{ CCI_REG16(0x0114), 0x0301 },
	{ CCI_REG16(0x0118), 0x0004 },
	{ CCI_REG16(0x011A), 0x0001 },
	{ CCI_REG16(0x011C), 0x0101 },
	{ CCI_REG16(0x021E), 0x0000 },
	{ CCI_REG16(0x0228), 0x0100 },
	{ CCI_REG16(0x0260), 0x0002 },
	{ CCI_REG16(0x0262), 0x0300 },
	{ CCI_REG16(0x0264), 0x0104 },
	{ CCI_REG16(0x0266), 0x0500 },
	{ CCI_REG16(0x0274), 0x2B2B },
	{ CCI_REG16(0x0D00), 0x0101 },
	{ CCI_REG16(0x0D02), 0x0101 },
	{ CCI_REG16(0x0D06), 0x0000 },
	{ CCI_REG16(0x0D08), 0x0000 },
	{ CCI_REG16(0x0D0C), 0x0000 },
	{ CCI_REG16(0x0D0E), 0x0000 },
	{ CCI_REG16(0x0FF4), 0x4088 },
	{ CCI_REG16(0xFCFC), 0x2000 },
	{ CCI_REG16(0xC640), 0x0200 },
	{ CCI_REG16(0xC644), 0x480C },
	{ CCI_REG16(0xCAB6), 0x0000 },
	{ CCI_REG16(0xCC0C), 0x0200 },
	{ CCI_REG16(0xCC10), 0x015A },
	{ CCI_REG16(0xCBAA), 0x5D00 },
	{ CCI_REG16(0xCBB6), 0x00FF },
	{ CCI_REG16(0xC120), 0x0200 },
	{ CCI_REG16(0xC122), 0x5588 },
	{ CCI_REG16(0xC12A), 0x0000 },
	{ CCI_REG16(0xC12C), 0x123D },
	{ CCI_REG16(0xC176), 0x0301 },
	{ CCI_REG16(0xC134), 0x0201 },
	{ CCI_REG16(0xC13A), 0x0000 },
	{ CCI_REG16(0xC13C), 0x0001 },
	{ CCI_REG16(0xC15A), 0x00FF },
	{ CCI_REG16(0x4708), 0x003E },
	{ CCI_REG16(0x471A), 0x0000 },
	{ CCI_REG16(0x0F2C), 0x0001 },
	{ CCI_REG16(0x0EC2), 0x0101 },
	{ CCI_REG16(0x4864), 0x0101 },
	{ CCI_REG16(0x48BE), 0x0101 },
	{ CCI_REG16(0x5CF2), 0x4422 },
	{ CCI_REG16(0x62E0), 0x0203 },
	{ CCI_REG16(0x59EC), 0x0100 },
	{ CCI_REG16(0x5A16), 0x0004 },
	{ CCI_REG16(0x5A64), 0x013E },
	{ CCI_REG16(0x5CC6), 0x033F },
	{ CCI_REG16(0x5CCA), 0x0000 },
	{ CCI_REG16(0x5CCE), 0x0000 },
	{ CCI_REG16(0x5ABA), 0x0001 },
	{ CCI_REG16(0x5ACA), 0x0000 },
	{ CCI_REG16(0x5AC6), 0x0000 },
	{ CCI_REG16(0x5AD6), 0x000A },
	{ CCI_REG16(0x5AD8), 0x0001 },
	{ CCI_REG16(0x5ADA), 0x0000 },
	{ CCI_REG16(0x5ADC), 0x0032 },
	{ CCI_REG16(0x5AE2), 0x0028 },
	{ CCI_REG16(0x5AE4), 0x0069 },
	{ CCI_REG16(0x5AE6), 0x00AE },
	{ CCI_REG16(0x5AE8), 0x00EA },
	{ CCI_REG16(0x5AEA), 0x01C7 },
	{ CCI_REG16(0x5AEC), 0x0283 },
	{ CCI_REG16(0xC500), 0x0010 },
	{ CCI_REG16(0xC504), 0x0800 },
	{ CCI_REG16(0xC508), 0x0101 },
	{ CCI_REG16(0xC60A), 0x0000 },
	{ CCI_REG16(0xC60C), 0x0000 },
	{ CCI_REG16(0xCBA8), 0x00DA },
	{ CCI_REG16(0xCBAE), 0x0000 },
	{ CCI_REG16(0x0E70), 0x1000 },
	{ CCI_REG16(0x6434), 0x0000 },
	{ CCI_REG16(0x6436), 0x0B0A },
	{ CCI_REG16(0x643C), 0x0808 },
	{ CCI_REG16(0x6446), 0x0006 },
	{ CCI_REG16(0x8860), 0x0100 },
	{ CCI_REG16(0x6430), 0x0010 },
	{ CCI_REG16(0x6432), 0x000C },
	{ CCI_REG16(0xA884), 0x0019 },
	{ CCI_REG16(0x8872), 0x0023 },
	{ CCI_REG16(0x887C), 0x0019 },
	{ CCI_REG16(0x887A), 0x0001 },
	{ CCI_REG16(0x8870), 0x003F },
	{ CCI_REG16(0xA882), 0x0040 },
	{ CCI_REG16(0xA888), 0x0000 },
	{ CCI_REG16(0xA88A), 0x0001 },
	{ CCI_REG16(0x887E), 0x0001 },
	{ CCI_REG16(0x8876), 0xFFFF },
	{ CCI_REG16(0x8874), 0x0FFF },
	{ CCI_REG16(0x6460), 0xFFFD },
	{ CCI_REG16(0x6462), 0xFFFE },
	{ CCI_REG16(0x6464), 0xFFFB },
	{ CCI_REG16(0x6466), 0xFFFD },
	{ CCI_REG16(0x6468), 0xFFFC },
	{ CCI_REG16(0x646A), 0xFFFB },
	{ CCI_REG16(0x646C), 0xFFFA },
	{ CCI_REG16(0x646E), 0xFFFD },
	{ CCI_REG16(0x6470), 0xFFFC },
	{ CCI_REG16(0x6472), 0xFFFB },
	{ CCI_REG16(0x6474), 0xFFFB },
	{ CCI_REG16(0x6476), 0xFFFB },
	{ CCI_REG16(0x6478), 0xFFF8 },
	{ CCI_REG16(0x647A), 0xFFF6 },
	{ CCI_REG16(0x647C), 0xFFF4 },
	{ CCI_REG16(0x647E), 0xFFE9 },
	{ CCI_REG16(0x6480), 0x0001 },
	{ CCI_REG16(0x6482), 0x0001 },
	{ CCI_REG16(0x6484), 0x0003 },
	{ CCI_REG16(0x6486), 0x0004 },
	{ CCI_REG16(0x6488), 0x0004 },
	{ CCI_REG16(0x648A), 0x0003 },
	{ CCI_REG16(0x648C), 0x0003 },
	{ CCI_REG16(0x648E), 0x0003 },
	{ CCI_REG16(0x6490), 0x0002 },
	{ CCI_REG16(0x6492), 0x0004 },
	{ CCI_REG16(0x6494), 0x0002 },
	{ CCI_REG16(0x6496), 0x0001 },
	{ CCI_REG16(0x6498), 0xFFFF },
	{ CCI_REG16(0x649A), 0xFFFB },
	{ CCI_REG16(0x649C), 0xFFF5 },
	{ CCI_REG16(0x649E), 0xFFED },
	{ CCI_REG16(0x64A0), 0x0000 },
	{ CCI_REG16(0x64A2), 0x0003 },
	{ CCI_REG16(0x64A4), 0x0004 },
	{ CCI_REG16(0x64A6), 0x0006 },
	{ CCI_REG16(0x64A8), 0x0007 },
	{ CCI_REG16(0x64AA), 0x0006 },
	{ CCI_REG16(0x64AC), 0x0008 },
	{ CCI_REG16(0x64AE), 0x0008 },
	{ CCI_REG16(0x64B0), 0x0008 },
	{ CCI_REG16(0x64B2), 0x0006 },
	{ CCI_REG16(0x64B4), 0x0007 },
	{ CCI_REG16(0x64B6), 0x0003 },
	{ CCI_REG16(0x64B8), 0x0002 },
	{ CCI_REG16(0x64BA), 0xFFFC },
	{ CCI_REG16(0x64BC), 0xFFF6 },
	{ CCI_REG16(0x64BE), 0xFFED },
	{ CCI_REG16(0x64C0), 0x0000 },
	{ CCI_REG16(0x64C2), 0x0003 },
	{ CCI_REG16(0x64C4), 0x0005 },
	{ CCI_REG16(0x64C6), 0x0007 },
	{ CCI_REG16(0x64C8), 0x0007 },
	{ CCI_REG16(0x64CA), 0x0006 },
	{ CCI_REG16(0x64CC), 0x0007 },
	{ CCI_REG16(0x64CE), 0x0008 },
	{ CCI_REG16(0x64D0), 0x0007 },
	{ CCI_REG16(0x64D2), 0x0007 },
	{ CCI_REG16(0x64D4), 0x0006 },
	{ CCI_REG16(0x64D6), 0x0005 },
	{ CCI_REG16(0x64D8), 0x0002 },
	{ CCI_REG16(0x64DA), 0xFFFE },
	{ CCI_REG16(0x64DC), 0xFFF7 },
	{ CCI_REG16(0x64DE), 0xFFE8 },
	{ CCI_REG16(0x64E0), 0xFFFF },
	{ CCI_REG16(0x64E2), 0x0002 },
	{ CCI_REG16(0x64E4), 0x0003 },
	{ CCI_REG16(0x64E6), 0x0005 },
	{ CCI_REG16(0x64E8), 0x0005 },
	{ CCI_REG16(0x64EA), 0x0005 },
	{ CCI_REG16(0x64EC), 0x0006 },
	{ CCI_REG16(0x64EE), 0x0006 },
	{ CCI_REG16(0x64F0), 0x0007 },
	{ CCI_REG16(0x64F2), 0x0005 },
	{ CCI_REG16(0x64F4), 0x0005 },
	{ CCI_REG16(0x64F6), 0x0002 },
	{ CCI_REG16(0x64F8), 0x0002 },
	{ CCI_REG16(0x64FA), 0xFFFC },
	{ CCI_REG16(0x64FC), 0xFFF5 },
	{ CCI_REG16(0x64FE), 0xFFE9 },
	{ CCI_REG16(0x6500), 0xFFFE },
	{ CCI_REG16(0x6502), 0x0001 },
	{ CCI_REG16(0x6504), 0x0002 },
	{ CCI_REG16(0x6506), 0x0004 },
	{ CCI_REG16(0x6508), 0x0005 },
	{ CCI_REG16(0x650A), 0x0004 },
	{ CCI_REG16(0x650C), 0x0006 },
	{ CCI_REG16(0x650E), 0x0005 },
	{ CCI_REG16(0x6510), 0x0005 },
	{ CCI_REG16(0x6512), 0x0004 },
	{ CCI_REG16(0x6514), 0x0004 },
	{ CCI_REG16(0x6516), 0x0003 },
	{ CCI_REG16(0x6518), 0x0000 },
	{ CCI_REG16(0x651A), 0xFFFC },
	{ CCI_REG16(0x651C), 0xFFF4 },
	{ CCI_REG16(0x651E), 0xFFE7 },
	{ CCI_REG16(0x6520), 0xFFFD },
	{ CCI_REG16(0x6522), 0xFFFF },
	{ CCI_REG16(0x6524), 0x0001 },
	{ CCI_REG16(0x6526), 0x0002 },
	{ CCI_REG16(0x6528), 0x0002 },
	{ CCI_REG16(0x652A), 0x0003 },
	{ CCI_REG16(0x652C), 0x0004 },
	{ CCI_REG16(0x652E), 0x0004 },
	{ CCI_REG16(0x6530), 0x0004 },
	{ CCI_REG16(0x6532), 0x0002 },
	{ CCI_REG16(0x6534), 0x0002 },
	{ CCI_REG16(0x6536), 0x0001 },
	{ CCI_REG16(0x6538), 0x0000 },
	{ CCI_REG16(0x653A), 0xFFFB },
	{ CCI_REG16(0x653C), 0xFFF4 },
	{ CCI_REG16(0x653E), 0xFFE5 },
	{ CCI_REG16(0x6540), 0xFFFC },
	{ CCI_REG16(0x6542), 0xFFFF },
	{ CCI_REG16(0x6544), 0x0000 },
	{ CCI_REG16(0x6546), 0x0002 },
	{ CCI_REG16(0x6548), 0x0002 },
	{ CCI_REG16(0x654A), 0x0002 },
	{ CCI_REG16(0x654C), 0x0003 },
	{ CCI_REG16(0x654E), 0x0003 },
	{ CCI_REG16(0x6550), 0x0004 },
	{ CCI_REG16(0x6552), 0x0004 },
	{ CCI_REG16(0x6554), 0x0002 },
	{ CCI_REG16(0x6556), 0x0002 },
	{ CCI_REG16(0x6558), 0xFFFF },
	{ CCI_REG16(0x655A), 0xFFFA },
	{ CCI_REG16(0x655C), 0xFFF3 },
	{ CCI_REG16(0x655E), 0xFFE7 },
	{ CCI_REG16(0x6560), 0xFFFA },
	{ CCI_REG16(0x6562), 0xFFFD },
	{ CCI_REG16(0x6564), 0xFFFF },
	{ CCI_REG16(0x6566), 0xFFFF },
	{ CCI_REG16(0x6568), 0x0001 },
	{ CCI_REG16(0x656A), 0x0000 },
	{ CCI_REG16(0x656C), 0x0001 },
	{ CCI_REG16(0x656E), 0x0001 },
	{ CCI_REG16(0x6570), 0x0003 },
	{ CCI_REG16(0x6572), 0x0003 },
	{ CCI_REG16(0x6574), 0x0001 },
	{ CCI_REG16(0x6576), 0x0001 },
	{ CCI_REG16(0x6578), 0xFFFE },
	{ CCI_REG16(0x657A), 0xFFFA },
	{ CCI_REG16(0x657C), 0xFFF3 },
	{ CCI_REG16(0x657E), 0xFFE6 },
	{ CCI_REG16(0x6580), 0xFFFC },
	{ CCI_REG16(0x6582), 0xFFFE },
	{ CCI_REG16(0x6584), 0x0000 },
	{ CCI_REG16(0x6586), 0x0001 },
	{ CCI_REG16(0x6588), 0x0002 },
	{ CCI_REG16(0x658A), 0x0001 },
	{ CCI_REG16(0x658C), 0x0003 },
	{ CCI_REG16(0x658E), 0x0002 },
	{ CCI_REG16(0x6590), 0x0005 },
	{ CCI_REG16(0x6592), 0x0006 },
	{ CCI_REG16(0x6594), 0x0004 },
	{ CCI_REG16(0x6596), 0x0003 },
	{ CCI_REG16(0x6598), 0x0001 },
	{ CCI_REG16(0x659A), 0xFFFB },
	{ CCI_REG16(0x659C), 0xFFF4 },
	{ CCI_REG16(0x659E), 0xFFE9 },
	{ CCI_REG16(0x65A0), 0xFFF8 },
	{ CCI_REG16(0x65A2), 0xFFFB },
	{ CCI_REG16(0x65A4), 0xFFFC },
	{ CCI_REG16(0x65A6), 0xFFFE },
	{ CCI_REG16(0x65A8), 0xFFFF },
	{ CCI_REG16(0x65AA), 0xFFFF },
	{ CCI_REG16(0x65AC), 0x0000 },
	{ CCI_REG16(0x65AE), 0x0003 },
	{ CCI_REG16(0x65B0), 0x0004 },
	{ CCI_REG16(0x65B2), 0x0006 },
	{ CCI_REG16(0x65B4), 0x0004 },
	{ CCI_REG16(0x65B6), 0x0004 },
	{ CCI_REG16(0x65B8), 0x0002 },
	{ CCI_REG16(0x65BA), 0xFFFB },
	{ CCI_REG16(0x65BC), 0xFFF6 },
	{ CCI_REG16(0x65BE), 0xFFEA },
	{ CCI_REG16(0x65C0), 0xFFF6 },
	{ CCI_REG16(0x65C2), 0xFFF5 },
	{ CCI_REG16(0x65C4), 0xFFF8 },
	{ CCI_REG16(0x65C6), 0xFFF7 },
	{ CCI_REG16(0x65C8), 0xFFFB },
	{ CCI_REG16(0x65CA), 0xFFFA },
	{ CCI_REG16(0x65CC), 0xFFFF },
	{ CCI_REG16(0x65CE), 0xFFFF },
	{ CCI_REG16(0x65D0), 0x0003 },
	{ CCI_REG16(0x65D2), 0x0005 },
	{ CCI_REG16(0x65D4), 0x0007 },
	{ CCI_REG16(0x65D6), 0x0002 },
	{ CCI_REG16(0x65D8), 0x0001 },
	{ CCI_REG16(0x65DA), 0xFFFB },
	{ CCI_REG16(0x65DC), 0xFFF6 },
	{ CCI_REG16(0x65DE), 0xFFEF },
	{ CCI_REG16(0x46C4), 0x0100 },
	{ CCI_REG16(0x5BB4), 0x0502 },
	{ CCI_REG16(0x5BC8), 0x090B },
	{ CCI_REG16(0x41E4), 0x0000 },
	{ CCI_REG16(0x41EC), 0x0200 },
	{ CCI_REG16(0x41F8), 0x0200 },
	{ CCI_REG16(0x4394), 0x0000 },
	{ CCI_REG16(0x4396), 0x0000 },
	{ CCI_REG16(0x4398), 0x0000 },
	{ CCI_REG16(0x439A), 0x0000 },
	{ CCI_REG16(0x474C), 0x0201 },
	{ CCI_REG16(0x474E), 0x0101 },
	{ CCI_REG16(0x4784), 0x00B7 },
	{ CCI_REG16(0x4786), 0x00F3 },
	{ CCI_REG16(0x4788), 0x01DC },
	{ CCI_REG16(0x478A), 0x0218 },
	{ CCI_REG16(0x48A6), 0x1008 },
	{ CCI_REG16(0x48A8), 0x1010 },
	{ CCI_REG16(0x0E1C), 0x0300 },
	{ CCI_REG16(0x0E52), 0x0401 },
	{ CCI_REG16(0x0E56), 0x0401 },
	{ CCI_REG16(0x5A70), 0x0080 },
	{ CCI_REG16(0x48EC), 0x0003 },
	{ CCI_REG16(0x48EE), 0x0001 },
	{ CCI_REG16(0x48F0), 0x0002 },
	{ CCI_REG16(0x48F2), 0x000C },
	{ CCI_REG16(0x48F4), 0x0001 },
	{ CCI_REG16(0x48F6), 0x0005 },
	{ CCI_REG16(0x48F8), 0x0001 },
	{ CCI_REG16(0x48FA), 0x0005 },
	{ CCI_REG16(0x4900), 0x000A },
	{ CCI_REG16(0x4902), 0x000B },
	{ CCI_REG16(0x4904), 0x0003 },
	{ CCI_REG16(0x4906), 0x0007 },
	{ CCI_REG16(0x4908), 0x0003 },
	{ CCI_REG16(0x490A), 0x000B },
	{ CCI_REG16(0x490C), 0x0003 },
	{ CCI_REG16(0x4910), 0x0030 },
	{ CCI_REG16(0x4912), 0x0030 },
	{ CCI_REG16(0x491C), 0x0001 },
	{ CCI_REG16(0x4920), 0x0001 },
	{ CCI_REG16(0x4924), 0x0001 },
	{ CCI_REG16(0x4926), 0x000B },
	{ CCI_REG16(0x4928), 0x0020 },
	{ CCI_REG16(0x492A), 0x000A },
	{ CCI_REG16(0x4934), 0x0003 },
	{ CCI_REG16(0x4938), 0x003C },
	{ CCI_REG16(0x493A), 0x003C },
	{ CCI_REG16(0x4950), 0x00D9 },
	{ CCI_REG16(0x4952), 0x00D9 },
	{ CCI_REG16(0x4954), 0x000C },
	{ CCI_REG16(0x4958), 0x0001 },
	{ CCI_REG16(0x495C), 0x0001 },
	{ CCI_REG16(0x4960), 0x0001 },
	{ CCI_REG16(0x4964), 0x0001 },
	{ CCI_REG16(0x4968), 0x000D },
	{ CCI_REG16(0x496C), 0x0001 },
	{ CCI_REG16(0x4978), 0x0005 },
	{ CCI_REG16(0x497C), 0x000A },
	{ CCI_REG16(0x4980), 0x0016 },
	{ CCI_REG16(0x4982), 0x0007 },
	{ CCI_REG16(0x498C), 0x0041 },
	{ CCI_REG16(0x498E), 0x0064 },
	{ CCI_REG16(0x49A0), 0x0002 },
	{ CCI_REG16(0x49A4), 0x0002 },
	{ CCI_REG16(0x49A8), 0x0001 },
	{ CCI_REG16(0x49AA), 0x0005 },
	{ CCI_REG16(0x49AC), 0x0001 },
	{ CCI_REG16(0x49AE), 0x0000 },
	{ CCI_REG16(0x49B8), 0x000A },
	{ CCI_REG16(0x49C0), 0x000A },
	{ CCI_REG16(0x49C8), 0x000A },
	{ CCI_REG16(0x49F4), 0x000F },
	{ CCI_REG16(0x49F6), 0x0010 },
	{ CCI_REG16(0x49F8), 0x002F },
	{ CCI_REG16(0x49FA), 0x0032 },
	{ CCI_REG16(0x4ADC), 0x001C },
	{ CCI_REG16(0x4ADE), 0x001A },
	{ CCI_REG16(0x4AE0), 0x0038 },
	{ CCI_REG16(0x4AE2), 0x0050 },
	{ CCI_REG16(0x4AE4), 0x00B6 },
	{ CCI_REG16(0x4AE6), 0x0096 },
	{ CCI_REG16(0x4C00), 0x0010 },
	{ CCI_REG16(0x4C02), 0x0010 },
	{ CCI_REG16(0x4C04), 0x0001 },
	{ CCI_REG16(0x4C06), 0x0001 },
	{ CCI_REG16(0x4C10), 0x0010 },
	{ CCI_REG16(0x4C12), 0x0007 },
	{ CCI_REG16(0x4C2C), 0x8119 },
	{ CCI_REG16(0x4C34), 0x0007 },
	{ CCI_REG16(0x4C3C), 0x0007 },
	{ CCI_REG16(0x4C40), 0x0258 },
	{ CCI_REG16(0x4C42), 0x04BC },
	{ CCI_REG16(0x4CB4), 0x811F },
	{ CCI_REG16(0x4CB8), 0x8003 },
	{ CCI_REG16(0x4CBC), 0x80EE },
	{ CCI_REG16(0x4CC0), 0x0257 },
	{ CCI_REG16(0x4D2C), 0x0003 },
	{ CCI_REG16(0x50C8), 0x0294 },
	{ CCI_REG16(0x50CA), 0x04C8 },
	{ CCI_REG16(0x50D0), 0x0200 },
	{ CCI_REG16(0x50D2), 0x0000 },
	{ CCI_REG16(0x50DE), 0x0809 },
	{ CCI_REG16(0x50E0), 0x0D0D },
	{ CCI_REG16(0x50E2), 0x0804 },
	{ CCI_REG16(0x50E4), 0x0104 },
	{ CCI_REG16(0x50FC), 0x001E },
	{ CCI_REG16(0x50FE), 0x0083 },
	{ CCI_REG16(0x5100), 0xE48D },
	{ CCI_REG16(0x5102), 0xFFE7 },
	{ CCI_REG16(0x5108), 0x0000 },
	{ CCI_REG16(0x510A), 0x93E1 },
	{ CCI_REG16(0x5136), 0x0100 },
	{ CCI_REG16(0x515C), 0x0100 },
	{ CCI_REG16(0x5336), 0x4662 },
	{ CCI_REG16(0x533A), 0x0829 },
	{ CCI_REG16(0x53E8), 0x1108 },
	{ CCI_REG16(0x53EA), 0x0812 },
	{ CCI_REG16(0x541C), 0x4000 },
	{ CCI_REG16(0x541E), 0xF462 },
	{ CCI_REG16(0x5420), 0x4000 },
	{ CCI_REG16(0x5422), 0xF818 },
	{ CCI_REG16(0x546E), 0x000C },
	{ CCI_REG16(0x5470), 0x0020 },
	{ CCI_REG16(0x5472), 0x0020 },
	{ CCI_REG16(0x5474), 0x0020 },
	{ CCI_REG16(0x5476), 0x0020 },
	{ CCI_REG16(0x5482), 0x000C },
	{ CCI_REG16(0x5484), 0x0020 },
	{ CCI_REG16(0x5486), 0x002A },
	{ CCI_REG16(0x5488), 0x0030 },
	{ CCI_REG16(0x548A), 0x0033 },
	{ CCI_REG16(0x548C), 0x0015 },
	{ CCI_REG16(0x548E), 0x0010 },
	{ CCI_REG16(0x5490), 0x0000 },
	{ CCI_REG16(0x5492), 0x0000 },
	{ CCI_REG16(0x5494), 0x0000 },
	{ CCI_REG16(0x54A0), 0x0014 },
	{ CCI_REG16(0x54A2), 0x0014 },
	{ CCI_REG16(0x54A4), 0x0014 },
	{ CCI_REG16(0x54A6), 0x0014 },
	{ CCI_REG16(0x54A8), 0x0014 },
	{ CCI_REG16(0x54AA), 0x000B },
	{ CCI_REG16(0x54AC), 0x000B },
	{ CCI_REG16(0x54AE), 0x000B },
	{ CCI_REG16(0x54B0), 0x000B },
	{ CCI_REG16(0x54B2), 0x000B },
	{ CCI_REG16(0x54BE), 0x000B },
	{ CCI_REG16(0x54C0), 0x000B },
	{ CCI_REG16(0x54C2), 0x000B },
	{ CCI_REG16(0x54C4), 0x000B },
	{ CCI_REG16(0x54C6), 0x000B },
	{ CCI_REG16(0x54C8), 0x0000 },
	{ CCI_REG16(0x54CA), 0x0000 },
	{ CCI_REG16(0x54CC), 0x0000 },
	{ CCI_REG16(0x54CE), 0x0000 },
	{ CCI_REG16(0x54D0), 0x0000 },
	{ CCI_REG16(0x54DC), 0x0000 },
	{ CCI_REG16(0x54DE), 0x0000 },
	{ CCI_REG16(0x54E0), 0x0000 },
	{ CCI_REG16(0x54E2), 0x0000 },
	{ CCI_REG16(0x54E4), 0x0000 },
	{ CCI_REG16(0x54E6), 0x0000 },
	{ CCI_REG16(0x54E8), 0x0000 },
	{ CCI_REG16(0x54EA), 0x0000 },
	{ CCI_REG16(0x54EC), 0x0000 },
	{ CCI_REG16(0x54EE), 0x0000 },
	{ CCI_REG16(0x54FA), 0x0000 },
	{ CCI_REG16(0x54FC), 0x0000 },
	{ CCI_REG16(0x54FE), 0x0000 },
	{ CCI_REG16(0x5500), 0x0000 },
	{ CCI_REG16(0x5502), 0x0000 },
	{ CCI_REG16(0x5504), 0x00F0 },
	{ CCI_REG16(0x5506), 0x00F0 },
	{ CCI_REG16(0x5508), 0x00F0 },
	{ CCI_REG16(0x550A), 0x00F0 },
	{ CCI_REG16(0x550C), 0x00F0 },
	{ CCI_REG16(0x5518), 0x00F0 },
	{ CCI_REG16(0x551A), 0x00F0 },
	{ CCI_REG16(0x551C), 0x00F0 },
	{ CCI_REG16(0x551E), 0x00F0 },
	{ CCI_REG16(0x5520), 0x00F0 },
	{ CCI_REG16(0x5522), 0x004B },
	{ CCI_REG16(0x5524), 0x0055 },
	{ CCI_REG16(0x5526), 0x0055 },
	{ CCI_REG16(0x5528), 0x0055 },
	{ CCI_REG16(0x552A), 0x0055 },
	{ CCI_REG16(0x5536), 0x0055 },
	{ CCI_REG16(0x5538), 0x0055 },
	{ CCI_REG16(0x553A), 0x0055 },
	{ CCI_REG16(0x553C), 0x0055 },
	{ CCI_REG16(0x553E), 0x0055 },
	{ CCI_REG16(0x5540), 0x2672 },
	{ CCI_REG16(0x5542), 0x2672 },
	{ CCI_REG16(0x5544), 0x2672 },
	{ CCI_REG16(0x5546), 0x2672 },
	{ CCI_REG16(0x5548), 0x2672 },
	{ CCI_REG16(0x5554), 0x2672 },
	{ CCI_REG16(0x5556), 0x2672 },
	{ CCI_REG16(0x5558), 0x2672 },
	{ CCI_REG16(0x555A), 0x2672 },
	{ CCI_REG16(0x555C), 0x2672 },
	{ CCI_REG16(0xCCA8), 0x0020 },
	{ CCI_REG16(0xCCAA), 0x0020 },
	{ CCI_REG16(0xCCC6), 0x0005 },
	{ CCI_REG16(0xCCC8), 0x000F },
	{ CCI_REG16(0xCCCA), 0x0014 },
	{ CCI_REG16(0xCCCC), 0x0019 },
	{ CCI_REG16(0xCCCE), 0x0019 },
	{ CCI_REG16(0xCCD0), 0x0005 },
	{ CCI_REG16(0xCCD2), 0x000A },
	{ CCI_REG16(0xCCD4), 0x000F },
	{ CCI_REG16(0xCCD6), 0x0014 },
	{ CCI_REG16(0xCCD8), 0x0014 },
	{ CCI_REG16(0xCCF0), 0x0017 },
	{ CCI_REG16(0xCCF2), 0x002F },
	{ CCI_REG16(0xCCF4), 0x004E },
	{ CCI_REG16(0xCCF8), 0x0005 },
	{ CCI_REG16(0xCCFA), 0x003C },
	{ CCI_REG16(0xCD16), 0x0019 },
	{ CCI_REG16(0xCD18), 0x001E },
	{ CCI_REG16(0xCD1A), 0x0023 },
	{ CCI_REG16(0xCD1C), 0x0028 },
	{ CCI_REG16(0xCD1E), 0x0028 },
	{ CCI_REG16(0xCD20), 0x0014 },
	{ CCI_REG16(0xCD22), 0x0019 },
	{ CCI_REG16(0xCD24), 0x001E },
	{ CCI_REG16(0xCD26), 0x0023 },
	{ CCI_REG16(0xCD28), 0x0023 },
	{ CCI_REG16(0xB9BC), 0x0100 },
	{ CCI_REG16(0xBB96), 0x0001 },
	{ CCI_REG16(0xBB9A), 0x0001 },
	{ CCI_REG16(0xBBA6), 0x0001 },
	{ CCI_REG16(0xBBAA), 0x0001 },
	{ CCI_REG16(0xBBD6), 0x0008 },
	{ CCI_REG16(0xBBD8), 0x0000 },
	{ CCI_REG16(0xBBDA), 0x0006 },
	{ CCI_REG16(0xBBDC), 0x0000 },
	{ CCI_REG16(0xBBDE), 0x0000 },
	{ CCI_REG16(0xBBE0), 0x0000 },
	{ CCI_REG16(0xBBE2), 0x0000 },
	{ CCI_REG16(0xBBE4), 0x0000 },
	{ CCI_REG16(0xBBE6), 0x0006 },
	{ CCI_REG16(0xBBE8), 0x0000 },
	{ CCI_REG16(0xBBEA), 0x0008 },
	{ CCI_REG16(0xBBEC), 0x0000 },
	{ CCI_REG16(0xBBEE), 0x0000 },
	{ CCI_REG16(0xBBF0), 0x0000 },
	{ CCI_REG16(0xBBF2), 0x0000 },
	{ CCI_REG16(0xBBF4), 0x0000 },
	{ CCI_REG16(0xBBF6), 0x0000 },
	{ CCI_REG16(0xBBFA), 0x0000 },
	{ CCI_REG16(0xBC06), 0x0000 },
	{ CCI_REG16(0xBC0A), 0x0000 },
	{ CCI_REG16(0xBC58), 0x0002 },
	{ CCI_REG16(0xBC5A), 0x0000 },
	{ CCI_REG16(0xBC5C), 0x0000 },
	{ CCI_REG16(0xBC5E), 0x0000 },
	{ CCI_REG16(0xBC60), 0x0000 },
	{ CCI_REG16(0xBC62), 0x0000 },
	{ CCI_REG16(0xBC64), 0x0000 },
	{ CCI_REG16(0xBC66), 0x0000 },
	{ CCI_REG16(0xBC68), 0x0000 },
	{ CCI_REG16(0xBC6A), 0x0000 },
	{ CCI_REG16(0xBC6C), 0x0000 },
	{ CCI_REG16(0xBC6E), 0x0000 },
	{ CCI_REG16(0xBC70), 0x0000 },
	{ CCI_REG16(0xBC72), 0x0000 },
	{ CCI_REG16(0xBC74), 0x0000 },
	{ CCI_REG16(0xBC76), 0x0000 },
	{ CCI_REG16(0xBA44), 0x0000 },
	{ CCI_REG16(0xBA46), 0x017F },
	{ CCI_REG16(0xBA48), 0x03FF },
	{ CCI_REG16(0xBA4A), 0x1010 },
	{ CCI_REG16(0xBA4C), 0x1000 },
	{ CCI_REG16(0xBA4E), 0x0400 },
	{ CCI_REG16(0xBA50), 0x4000 },
	{ CCI_REG16(0xBA52), 0x1000 },
	{ CCI_REG16(0xBA54), 0x0FF0 },
	{ CCI_REG16(0xBA6E), 0x017F },
	{ CCI_REG16(0xBA70), 0x03FF },
	{ CCI_REG16(0xBA72), 0x1020 },
	{ CCI_REG16(0xBA74), 0x1060 },
	{ CCI_REG16(0xBA76), 0x0400 },
	{ CCI_REG16(0xBA78), 0x4000 },
	{ CCI_REG16(0xBA7A), 0x1020 },
	{ CCI_REG16(0xBA7C), 0x1020 },
	{ CCI_REG16(0xBA96), 0x017F },
	{ CCI_REG16(0xBA98), 0x03FF },
	{ CCI_REG16(0xBA9A), 0x1030 },
	{ CCI_REG16(0xBA9C), 0x1050 },
	{ CCI_REG16(0xBA9E), 0x0400 },
	{ CCI_REG16(0xBAA0), 0x4000 },
	{ CCI_REG16(0xBAA2), 0x1020 },
	{ CCI_REG16(0xBAA4), 0x1020 },
	{ CCI_REG16(0xBABE), 0x017F },
	{ CCI_REG16(0xBAC0), 0x03FF },
	{ CCI_REG16(0xBAC2), 0x1010 },
	{ CCI_REG16(0xBAC4), 0x1000 },
	{ CCI_REG16(0xBAC6), 0x0400 },
	{ CCI_REG16(0xBAC8), 0x4000 },
	{ CCI_REG16(0xBACA), 0x1000 },
	{ CCI_REG16(0xBACC), 0x0FF0 },
	{ CCI_REG16(0xBAE6), 0x0000 },
	{ CCI_REG16(0xBAE8), 0x0000 },
	{ CCI_REG16(0xBAEA), 0x0000 },
	{ CCI_REG16(0xBAEC), 0x0000 },
	{ CCI_REG16(0xBAEE), 0x0000 },
	{ CCI_REG16(0xBAF0), 0x0000 },
	{ CCI_REG16(0xBAF2), 0x0000 },
	{ CCI_REG16(0xBAF4), 0x0000 },
	{ CCI_REG16(0xBB0E), 0x0000 },
	{ CCI_REG16(0xBB10), 0x0000 },
	{ CCI_REG16(0xBB12), 0x0000 },
	{ CCI_REG16(0xBB14), 0x0000 },
	{ CCI_REG16(0xBB16), 0x0000 },
	{ CCI_REG16(0xBB18), 0x0000 },
	{ CCI_REG16(0xBB1A), 0x0000 },
	{ CCI_REG16(0xBB1C), 0x0000 },
	{ CCI_REG16(0xBB36), 0x0000 },
	{ CCI_REG16(0xBB38), 0x0000 },
	{ CCI_REG16(0xBB3A), 0x0000 },
	{ CCI_REG16(0xBB3C), 0x0000 },
	{ CCI_REG16(0xBB3E), 0x0000 },
	{ CCI_REG16(0xBB40), 0x0000 },
	{ CCI_REG16(0xBB42), 0x0000 },
	{ CCI_REG16(0xBB44), 0x0000 },
	{ CCI_REG16(0xBB5E), 0x0000 },
	{ CCI_REG16(0xBB60), 0x0000 },
	{ CCI_REG16(0xBB62), 0x0000 },
	{ CCI_REG16(0xBB64), 0x0000 },
	{ CCI_REG16(0xBB66), 0x0000 },
	{ CCI_REG16(0xBB68), 0x0000 },
	{ CCI_REG16(0xBB6A), 0x0000 },
	{ CCI_REG16(0xBB6C), 0x0000 },
	{ CCI_REG16(0xCE9A), 0x0200 },
	{ CCI_REG16(0xCEA2), 0x0006 },
	{ CCI_REG16(0xCEB0), 0x0080 },
	{ CCI_REG16(0xCEE4), 0x0040 },
	{ CCI_REG16(0xCEEC), 0x0006 },
	{ CCI_REG16(0xCEEE), 0x0100 },
	{ CCI_REG16(0xCEF8), 0x03E8 },
	{ CCI_REG16(0xCEFA), 0x0080 },
	{ CCI_REG16(0xCEFC), 0x0080 },
	{ CCI_REG16(0xCEFE), 0x03E8 },
	{ CCI_REG16(0xCF00), 0x0080 },
	{ CCI_REG16(0xCF02), 0x0080 },
	{ CCI_REG16(0xCF04), 0x0100 },
	{ CCI_REG16(0xCF08), 0x0040 },
	{ CCI_REG16(0xA8B0), 0x0440 },
	{ CCI_REG16(0xA8B6), 0x0000 },
	{ CCI_REG16(0xA8B8), 0x0101 },
	{ CCI_REG16(0xA8BE), 0x0000 },
	{ CCI_REG16(0xA8C0), 0x0000 },
	{ CCI_REG16(0xA8C2), 0x0000 },
	{ CCI_REG16(0xA8C4), 0x0000 },
	{ CCI_REG16(0xA8D6), 0x0000 },
	{ CCI_REG16(0xA8D8), 0x0000 },
	{ CCI_REG16(0xA8DA), 0x0000 },
	{ CCI_REG16(0xA8DC), 0x0000 },
	{ CCI_REG16(0xA8DE), 0x0000 },
	{ CCI_REG16(0xA8E0), 0x0000 },
	{ CCI_REG16(0xA8E2), 0x0000 },
	{ CCI_REG16(0xA8E4), 0x0000 },
	{ CCI_REG16(0xA8E6), 0x0000 },
	{ CCI_REG16(0xA8E8), 0x0000 },
	{ CCI_REG16(0xA8EA), 0x0000 },
	{ CCI_REG16(0xA8EC), 0x0000 },
	{ CCI_REG16(0xA8EE), 0x0000 },
	{ CCI_REG16(0xA8F0), 0x0000 },
	{ CCI_REG16(0xA8F2), 0x0000 },
	{ CCI_REG16(0xA8F4), 0x0000 },
	{ CCI_REG16(0xA8F6), 0x0000 },
	{ CCI_REG16(0xA8F8), 0x0000 },
	{ CCI_REG16(0xA8FA), 0x0000 },
	{ CCI_REG16(0xA8FC), 0x0000 },
	{ CCI_REG16(0xA8FE), 0x0000 },
	{ CCI_REG16(0xA900), 0x0000 },
	{ CCI_REG16(0xA902), 0x0000 },
	{ CCI_REG16(0xA904), 0x0000 },
	{ CCI_REG16(0xA906), 0x0000 },
	{ CCI_REG16(0xA908), 0x0000 },
	{ CCI_REG16(0xA90A), 0x0000 },
	{ CCI_REG16(0xA90C), 0x0000 },
	{ CCI_REG16(0xA90E), 0x0000 },
	{ CCI_REG16(0xA910), 0x0000 },
	{ CCI_REG16(0xA912), 0x0000 },
	{ CCI_REG16(0xA914), 0x0000 },
	{ CCI_REG16(0xA916), 0x0000 },
	{ CCI_REG16(0xA918), 0x0000 },
	{ CCI_REG16(0xA91A), 0x0000 },
	{ CCI_REG16(0xA91C), 0x0000 },
	{ CCI_REG16(0xA91E), 0x0000 },
	{ CCI_REG16(0xA920), 0x0000 },
	{ CCI_REG16(0xA922), 0x0000 },
	{ CCI_REG16(0xA924), 0x0000 },
	{ CCI_REG16(0xA926), 0x0000 },
	{ CCI_REG16(0xA928), 0x0000 },
	{ CCI_REG16(0xA92A), 0x0000 },
	{ CCI_REG16(0xA92C), 0x0000 },
	{ CCI_REG16(0xA92E), 0x0000 },
	{ CCI_REG16(0xA930), 0x0000 },
	{ CCI_REG16(0xA932), 0x0000 },
	{ CCI_REG16(0xA934), 0x0000 },
	{ CCI_REG16(0xA936), 0x0000 },
	{ CCI_REG16(0xA938), 0x0000 },
	{ CCI_REG16(0xA93A), 0x0000 },
	{ CCI_REG16(0xA93C), 0x0000 },
	{ CCI_REG16(0xA93E), 0x0000 },
	{ CCI_REG16(0xA940), 0x0000 },
	{ CCI_REG16(0xA942), 0x0000 },
	{ CCI_REG16(0xA944), 0x0000 },
	{ CCI_REG16(0xA946), 0x0000 },
	{ CCI_REG16(0xA948), 0x0000 },
	{ CCI_REG16(0xA94A), 0x0000 },
	{ CCI_REG16(0xA94C), 0x0000 },
	{ CCI_REG16(0xA94E), 0x0000 },
	{ CCI_REG16(0xA950), 0x0000 },
	{ CCI_REG16(0xA952), 0x0000 },
	{ CCI_REG16(0xA954), 0x0000 },
	{ CCI_REG16(0xA956), 0x0000 },
	{ CCI_REG16(0xA958), 0x0000 },
	{ CCI_REG16(0xA95A), 0x0000 },
	{ CCI_REG16(0xA95C), 0x0000 },
	{ CCI_REG16(0xA95E), 0x0000 },
	{ CCI_REG16(0xA960), 0x0000 },
	{ CCI_REG16(0xA962), 0x0000 },
	{ CCI_REG16(0xA964), 0x0000 },
	{ CCI_REG16(0xA966), 0x0000 },
	{ CCI_REG16(0xA968), 0x0000 },
	{ CCI_REG16(0xA96A), 0x0000 },
	{ CCI_REG16(0xA96C), 0x0000 },
	{ CCI_REG16(0xA96E), 0x0000 },
	{ CCI_REG16(0xA970), 0x0000 },
	{ CCI_REG16(0xA972), 0x0000 },
	{ CCI_REG16(0xA974), 0x0000 },
	{ CCI_REG16(0xA976), 0x0000 },
	{ CCI_REG16(0xAA6A), 0x0000 },
	{ CCI_REG16(0xAA6C), 0x0000 },
	{ CCI_REG16(0xAA6E), 0x0000 },
	{ CCI_REG16(0xAABE), 0x0000 },
	{ CCI_REG16(0xAAC0), 0x0000 },
	{ CCI_REG16(0xAAC2), 0x0000 },
	{ CCI_REG16(0xFCFC), 0x2001 },
	{ CCI_REG16(0xE300), 0x0101 },
	{ CCI_REG16(0xE30E), 0x0100 },
	{ CCI_REG16(0xFCFC), 0x4000 },
	{ CCI_REG16(0xF848), 0x01FF },
	{ CCI_REG16(0xF87E), 0x011B },
	{ CCI_REG16(0xF976), 0x0618 },
	{ CCI_REG16(0xF978), 0x0500 },
	{ CCI_REG16(0xFA3C), 0x0000 },
	{ CCI_REG16(0xFA3E), 0x0000 },
	{ CCI_REG16(0x081E), 0x1000 },
};

static inline struct s5kgn9 *to_s5kgn9(struct v4l2_subdev *sd)
{
	return container_of(sd, struct s5kgn9, sd);
}

static int s5kgn9_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5kgn9 *s5kgn9 = to_s5kgn9(sd);
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(s5kgn9_supply_name),
				    s5kgn9->supplies);
	if (ret < 0) {
		dev_err(s5kgn9->dev, "failed to enable regulators: %d\n", ret);
		return ret;
	}

	ret = clk_prepare_enable(s5kgn9->xclk);
	if (ret < 0) {
		regulator_bulk_disable(ARRAY_SIZE(s5kgn9_supply_name),
				       s5kgn9->supplies);
		dev_err(s5kgn9->dev, "clk prepare enable failed: %d\n", ret);
		return ret;
	}

	fsleep(5 * USEC_PER_MSEC);
	gpiod_set_value_cansleep(s5kgn9->reset_gpio, 0);
	fsleep(S5KGN9_SLEEP_US);

	return 0;
}

static int s5kgn9_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5kgn9 *s5kgn9 = to_s5kgn9(sd);

	gpiod_set_value_cansleep(s5kgn9->reset_gpio, 1);
	clk_disable_unprepare(s5kgn9->xclk);
	regulator_bulk_disable(ARRAY_SIZE(s5kgn9_supply_name),
			       s5kgn9->supplies);

	return 0;
}

static int s5kgn9_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5kgn9 *s5kgn9 = container_of(ctrl->handler, struct s5kgn9, ctrls);
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		s64 exposure_max = S5KGN9_HEIGHT + ctrl->val - S5KGN9_EXP_MARGIN;

		__v4l2_ctrl_modify_range(s5kgn9->exposure,
					 s5kgn9->exposure->minimum,
					 exposure_max, s5kgn9->exposure->step,
					 exposure_max);
	}

	if (!pm_runtime_get_if_active(s5kgn9->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		ret = cci_write(s5kgn9->regmap, S5KGN9_REG_EXP, ctrl->val, NULL);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(s5kgn9->regmap, S5KGN9_REG_AGAIN, ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(s5kgn9->regmap, S5KGN9_REG_FRAME_LENGTH,
				S5KGN9_HEIGHT + ctrl->val, NULL);
		break;
	case V4L2_CID_HFLIP:
		ret = cci_update_bits(s5kgn9->regmap, S5KGN9_REG_FLIP,
				      S5KGN9_FLIP_H_MASK,
				      ctrl->val ? S5KGN9_FLIP_H_MASK : 0, NULL);
		break;
	case V4L2_CID_VFLIP:
		ret = cci_update_bits(s5kgn9->regmap, S5KGN9_REG_FLIP,
				      S5KGN9_FLIP_V_MASK,
				      ctrl->val ? S5KGN9_FLIP_V_MASK : 0, NULL);
		break;
	default:
		break;
	}

	pm_runtime_put(s5kgn9->dev);
	return ret;
}

static const struct v4l2_ctrl_ops s5kgn9_ctrl_ops = {
	.s_ctrl = s5kgn9_set_ctrl,
};

static int s5kgn9_s_stream(struct v4l2_subdev *sd, int enable)
{
	struct s5kgn9 *s5kgn9 = to_s5kgn9(sd);
	struct v4l2_subdev_state *state;
	int ret;

	state = v4l2_subdev_lock_and_get_active_state(sd);

	if (enable) {
		ret = pm_runtime_resume_and_get(s5kgn9->dev);
		if (ret < 0)
			goto unlock;

		ret = cci_multi_reg_write(s5kgn9->regmap, s5kgn9_init_regs,
					  ARRAY_SIZE(s5kgn9_init_regs), NULL);
		if (ret)
			goto err_rpm_put;

		ret = cci_multi_reg_write(s5kgn9->regmap, s5kgn9_prev_regs,
					  ARRAY_SIZE(s5kgn9_prev_regs), NULL);
		if (ret)
			goto err_rpm_put;

		ret = __v4l2_ctrl_handler_setup(&s5kgn9->ctrls);
		if (ret)
			goto err_rpm_put;

		ret = cci_write(s5kgn9->regmap, S5KGN9_REG_STREAM, 0x01, NULL);
		if (ret)
			goto err_rpm_put;
	} else {
		ret = cci_write(s5kgn9->regmap, S5KGN9_REG_STREAM, 0x00, NULL);
		pm_runtime_put(s5kgn9->dev);
	}

unlock:
	v4l2_subdev_unlock_state(state);
	return ret;

err_rpm_put:
	pm_runtime_put(s5kgn9->dev);
	goto unlock;
}

static int s5kgn9_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;
	code->code = S5KGN9_MBUS_CODE;
	return 0;
}

static int s5kgn9_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index > 0 || fse->code != S5KGN9_MBUS_CODE)
		return -EINVAL;
	fse->min_width = S5KGN9_WIDTH;
	fse->max_width = S5KGN9_WIDTH;
	fse->min_height = S5KGN9_HEIGHT;
	fse->max_height = S5KGN9_HEIGHT;
	return 0;
}

static void s5kgn9_update_pad_format(struct v4l2_mbus_framefmt *fmt)
{
	fmt->width = S5KGN9_WIDTH;
	fmt->height = S5KGN9_HEIGHT;
	fmt->code = S5KGN9_MBUS_CODE;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_MAP_YCBCR_ENC_DEFAULT(fmt->colorspace);
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5kgn9_set_format(struct v4l2_subdev *sd,
			     const struct v4l2_subdev_client_info *ci,
			     struct v4l2_subdev_state *state,
			     struct v4l2_subdev_format *fmt)
{
	struct v4l2_mbus_framefmt *mbus_fmt;
	struct v4l2_rect *crop;

	crop = v4l2_subdev_state_get_crop(state, 0);
	crop->width = S5KGN9_WIDTH;
	crop->height = S5KGN9_HEIGHT;

	s5kgn9_update_pad_format(&fmt->format);
	mbus_fmt = v4l2_subdev_state_get_format(state, 0);
	*mbus_fmt = fmt->format;

	return 0;
}

static int s5kgn9_get_selection(struct v4l2_subdev *sd,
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
		sel->r.width = S5KGN9_WIDTH;
		sel->r.height = S5KGN9_HEIGHT;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int s5kgn9_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.code = S5KGN9_MBUS_CODE,
			.width = S5KGN9_WIDTH,
			.height = S5KGN9_HEIGHT,
		},
	};

	return s5kgn9_set_format(sd, NULL, state, &fmt);
}

static const struct v4l2_subdev_video_ops s5kgn9_video_ops = {
	.s_stream = s5kgn9_s_stream,
};

static const struct v4l2_subdev_pad_ops s5kgn9_subdev_pad_ops = {
	.enum_mbus_code = s5kgn9_enum_mbus_code,
	.enum_frame_size = s5kgn9_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = s5kgn9_set_format,
	.get_selection = s5kgn9_get_selection,
};

static const struct v4l2_subdev_ops s5kgn9_subdev_ops = {
	.video = &s5kgn9_video_ops,
	.pad = &s5kgn9_subdev_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5kgn9_internal_ops = {
	.init_state = s5kgn9_init_state,
};

static int s5kgn9_parse_fwnode(struct s5kgn9 *s5kgn9)
{
	struct fwnode_handle *endpoint;
	struct v4l2_fwnode_endpoint bus_cfg = {
		.bus_type = V4L2_MBUS_CSI2_CPHY,
	};
	int ret;

	endpoint = fwnode_graph_get_endpoint_by_id(dev_fwnode(s5kgn9->dev), 0, 0,
						   FWNODE_GRAPH_ENDPOINT_NEXT);
	if (!endpoint)
		return -EINVAL;

	ret = v4l2_fwnode_endpoint_alloc_parse(endpoint, &bus_cfg);
	if (!ret)
		ret = v4l2_link_freq_to_bitmap(s5kgn9->dev,
					       bus_cfg.link_frequencies,
					       bus_cfg.nr_of_link_frequencies,
					       s5kgn9_link_freq_menu_items,
					       ARRAY_SIZE(s5kgn9_link_freq_menu_items),
					       &s5kgn9->link_freq_bitmap);

	v4l2_fwnode_endpoint_free(&bus_cfg);
	fwnode_handle_put(endpoint);
	return ret;
}

static int s5kgn9_init_controls(struct s5kgn9 *s5kgn9)
{
	struct i2c_client *client = v4l2_get_subdevdata(&s5kgn9->sd);
	struct v4l2_ctrl_handler *ctrl_hdlr = &s5kgn9->ctrls;
	struct v4l2_fwnode_device_properties props;
	s64 exposure_max, h_blank;
	int ret;

	ret = v4l2_ctrl_handler_init(ctrl_hdlr, 8);
	if (ret)
		return ret;

	v4l2_ctrl_new_std(ctrl_hdlr, &s5kgn9_ctrl_ops, V4L2_CID_HFLIP, 0, 1, 1, 1);
	v4l2_ctrl_new_std(ctrl_hdlr, &s5kgn9_ctrl_ops, V4L2_CID_VFLIP, 0, 1, 1, 1);

	s5kgn9->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr, &s5kgn9_ctrl_ops,
						   V4L2_CID_LINK_FREQ,
						   __fls(s5kgn9->link_freq_bitmap), 0,
						   s5kgn9_link_freq_menu_items);
	if (s5kgn9->link_freq)
		s5kgn9->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	s5kgn9->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &s5kgn9_ctrl_ops,
						V4L2_CID_PIXEL_RATE, 0,
						S5KGN9_PIXEL_RATE, 1,
						S5KGN9_PIXEL_RATE);

	s5kgn9->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5kgn9_ctrl_ops,
					    V4L2_CID_VBLANK,
					    S5KGN9_VTS_DEF - S5KGN9_HEIGHT,
					    S5KGN9_VTS_MAX - S5KGN9_HEIGHT,
					    1, S5KGN9_VTS_DEF - S5KGN9_HEIGHT);

	h_blank = S5KGN9_HTS - S5KGN9_WIDTH;
	s5kgn9->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5kgn9_ctrl_ops,
					    V4L2_CID_HBLANK, h_blank, h_blank,
					    1, h_blank);
	if (s5kgn9->hblank)
		s5kgn9->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	v4l2_ctrl_new_std(ctrl_hdlr, &s5kgn9_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5KGN9_AGAIN_MIN, S5KGN9_AGAIN_MAX,
			  S5KGN9_AGAIN_STEP, S5KGN9_AGAIN_MIN);

	exposure_max = S5KGN9_VTS_DEF - S5KGN9_EXP_MARGIN;
	s5kgn9->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &s5kgn9_ctrl_ops,
					      V4L2_CID_EXPOSURE, S5KGN9_EXP_MIN,
					      exposure_max, S5KGN9_EXP_STEP,
					      exposure_max);

	ret = v4l2_fwnode_device_parse(&client->dev, &props);
	if (ret)
		goto error_ctrls;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &s5kgn9_ctrl_ops, &props);
	if (ret)
		goto error_ctrls;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		goto error_ctrls;
	}

	s5kgn9->sd.ctrl_handler = ctrl_hdlr;
	return 0;

error_ctrls:
	v4l2_ctrl_handler_free(ctrl_hdlr);
	return ret;
}

static int s5kgn9_identify_module(struct s5kgn9 *s5kgn9)
{
	u64 val;
	int ret;

	ret = cci_read(s5kgn9->regmap, S5KGN9_REG_CHIP_ID, &val, NULL);
	if (ret) {
		dev_err(s5kgn9->dev, "failed to read chip id: %d\n", ret);
		return ret;
	}

	if (val != S5KGN9_CHIP_ID) {
		dev_err(s5kgn9->dev, "chip id mismatch: 0x%04x != 0x%04llx\n",
			S5KGN9_CHIP_ID, val);
		return -ENXIO;
	}

	dev_info(s5kgn9->dev, "identified chip id 0x%04llx\n", val);
	return 0;
}

static int s5kgn9_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s5kgn9 *s5kgn9;
	unsigned int i;
	int ret;

	s5kgn9 = devm_kzalloc(dev, sizeof(*s5kgn9), GFP_KERNEL);
	if (!s5kgn9)
		return -ENOMEM;

	s5kgn9->dev = dev;

	ret = s5kgn9_parse_fwnode(s5kgn9);
	if (ret)
		return ret;

	s5kgn9->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s5kgn9->regmap))
		return dev_err_probe(dev, PTR_ERR(s5kgn9->regmap),
				     "failed to init CCI\n");

	s5kgn9->xclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(s5kgn9->xclk))
		return dev_err_probe(dev, PTR_ERR(s5kgn9->xclk),
				     "failed to get xclk\n");

	for (i = 0; i < ARRAY_SIZE(s5kgn9_supply_name); i++)
		s5kgn9->supplies[i].supply = s5kgn9_supply_name[i];

	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(s5kgn9_supply_name),
				      s5kgn9->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	s5kgn9->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(s5kgn9->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(s5kgn9->reset_gpio),
				     "failed to get reset gpio\n");

	v4l2_i2c_subdev_init(&s5kgn9->sd, client, &s5kgn9_subdev_ops);
	s5kgn9->sd.internal_ops = &s5kgn9_internal_ops;

	ret = s5kgn9_power_on(s5kgn9->dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on\n");

	ret = s5kgn9_identify_module(s5kgn9);
	if (ret)
		goto err_power_off;

	ret = s5kgn9_init_controls(s5kgn9);
	if (ret)
		goto err_power_off;

	s5kgn9->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s5kgn9->pad.flags = MEDIA_PAD_FL_SOURCE;
	s5kgn9->sd.dev = dev;
	s5kgn9->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;

	ret = media_entity_pads_init(&s5kgn9->sd.entity, 1, &s5kgn9->pad);
	if (ret < 0)
		goto err_ctrls;

	s5kgn9->sd.state_lock = s5kgn9->ctrls.lock;
	ret = v4l2_subdev_init_finalize(&s5kgn9->sd);
	if (ret < 0)
		goto err_media;

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);
	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	ret = v4l2_async_register_subdev_sensor(&s5kgn9->sd);
	if (ret < 0)
		goto err_rpm;

	return 0;

err_rpm:
	pm_runtime_disable(dev);
	v4l2_subdev_cleanup(&s5kgn9->sd);
err_media:
	media_entity_cleanup(&s5kgn9->sd.entity);
err_ctrls:
	v4l2_ctrl_handler_free(&s5kgn9->ctrls);
err_power_off:
	s5kgn9_power_off(dev);
	return ret;
}

static void s5kgn9_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5kgn9 *s5kgn9 = to_s5kgn9(sd);

	v4l2_async_unregister_subdev(&s5kgn9->sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&s5kgn9->sd.entity);
	v4l2_ctrl_handler_free(&s5kgn9->ctrls);

	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		s5kgn9_power_off(s5kgn9->dev);
	pm_runtime_set_suspended(&client->dev);
}

static const struct of_device_id s5kgn9_of_match[] = {
	{ .compatible = "samsung,s5kgn9" },
	{}
};
MODULE_DEVICE_TABLE(of, s5kgn9_of_match);

static DEFINE_RUNTIME_DEV_PM_OPS(s5kgn9_pm_ops, s5kgn9_power_off, s5kgn9_power_on, NULL);

static struct i2c_driver s5kgn9_i2c_driver = {
	.driver = {
		.of_match_table = s5kgn9_of_match,
		.pm = pm_ptr(&s5kgn9_pm_ops),
		.name = "s5kgn9",
	},
	.probe = s5kgn9_probe,
	.remove = s5kgn9_remove,
};
module_i2c_driver(s5kgn9_i2c_driver);

MODULE_DESCRIPTION("Samsung S5KGN9SP sensor driver");
MODULE_LICENSE("GPL");
