// SPDX-License-Identifier: GPL-2.0
/*
 * Driver for GalaxyCore GC02M1 image sensor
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

#define GC02M1_REG_PAGE			CCI_REG8(0xfe)
#define GC02M1_REG_STREAM		CCI_REG8(0x3e)
#define GC02M1_REG_FLIP			CCI_REG8(0x17)
#define GC02M1_FLIP_H_MASK		BIT(0)
#define GC02M1_FLIP_V_MASK		BIT(1)

#define GC02M1_REG_EXP			CCI_REG16(0x03)
#define GC02M1_EXP_MARGIN		16
#define GC02M1_EXP_MIN			4
#define GC02M1_EXP_STEP			1

#define GC02M1_REG_AGAIN_IDX		CCI_REG8(0xb6)
#define GC02M1_REG_DGAIN		CCI_REG16(0xb1)
#define GC02M1_AGAIN_MIN		64
#define GC02M1_AGAIN_MAX		(64 * 16)
#define GC02M1_AGAIN_STEP		1

#define GC02M1_REG_FRAME_LENGTH		CCI_REG16(0x41)
#define GC02M1_VTS_MAX			0x3fff

#define GC02M1_REG_CHIP_ID		CCI_REG16(0xf0)
#define GC02M1_CHIP_ID			0x02e0

#define GC02M1_NATIVE_WIDTH		1600
#define GC02M1_NATIVE_HEIGHT		1200
#define GC02M1_HTS			2192
#define GC02M1_VTS_DEF			1276

#define GC02M1_DEFAULT_CLK_FREQ		(24 * HZ_PER_MHZ)
#define GC02M1_MBUS_CODE		MEDIA_BUS_FMT_SRGGB10_1X10
#define GC02M1_DATA_LANES		1
#define GC02M1_RGB_DEPTH		10
#define GC02M1_SLEEP_US			(2 * USEC_PER_MSEC)

static const s64 gc02m1_link_freq_menu_items[] = {
	336 * HZ_PER_MHZ,
};

static const char *const gc02m1_supply_name[] = {
	"avdd",
	"dovdd",
};

struct gc02m1 {
	struct device *dev;
	struct regmap *regmap;
	struct v4l2_subdev sd;
	struct media_pad pad;

	struct clk *xclk;
	struct regulator_bulk_data supplies[ARRAY_SIZE(gc02m1_supply_name)];
	struct gpio_desc *reset_gpio;

	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *hblank;

	unsigned long link_freq_bitmap;
};

static const struct cci_reg_sequence gc02m1_init_regs[] = {
	{ CCI_REG8(0xfc), 0x01 },
	{ CCI_REG8(0xf4), 0x41 },
	{ CCI_REG8(0xf5), 0xe3 },
	{ CCI_REG8(0xf6), 0x44 },
	{ CCI_REG8(0xf8), 0x38 },
	{ CCI_REG8(0xf9), 0x82 },
	{ CCI_REG8(0xfa), 0x00 },
	{ CCI_REG8(0xfd), 0x80 },
	{ CCI_REG8(0xfc), 0x81 },
	{ CCI_REG8(0xfe), 0x03 },
	{ CCI_REG8(0x01), 0x0b },
	{ CCI_REG8(0xf7), 0x01 },
	{ CCI_REG8(0xfc), 0x80 },
	{ CCI_REG8(0xfc), 0x80 },
	{ CCI_REG8(0xfc), 0x80 },
	{ CCI_REG8(0xfc), 0x8e },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x87), 0x09 },
	{ CCI_REG8(0xee), 0x72 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x8c), 0x90 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x90), 0x00 },
	{ CCI_REG8(0x03), 0x04 },
	{ CCI_REG8(0x04), 0x7d },
	{ CCI_REG8(0x41), 0x04 },
	{ CCI_REG8(0x42), 0xf4 },
	{ CCI_REG8(0x05), 0x04 },
	{ CCI_REG8(0x06), 0x48 },
	{ CCI_REG8(0x07), 0x00 },
	{ CCI_REG8(0x08), 0x18 },
	{ CCI_REG8(0x9d), 0x18 },
	{ CCI_REG8(0x09), 0x00 },
	{ CCI_REG8(0x0a), 0x02 },
	{ CCI_REG8(0x0d), 0x04 },
	{ CCI_REG8(0x0e), 0xbc },
	{ CCI_REG8(0x17), 0x83 },
	{ CCI_REG8(0x19), 0x04 },
	{ CCI_REG8(0x24), 0x00 },
	{ CCI_REG8(0x56), 0x20 },
	{ CCI_REG8(0x5b), 0x00 },
	{ CCI_REG8(0x5e), 0x01 },
	{ CCI_REG8(0x21), 0x3c },
	{ CCI_REG8(0x44), 0x20 },
	{ CCI_REG8(0xcc), 0x01 },
	{ CCI_REG8(0x1a), 0x04 },
	{ CCI_REG8(0x1f), 0x11 },
	{ CCI_REG8(0x27), 0x30 },
	{ CCI_REG8(0x2b), 0x00 },
	{ CCI_REG8(0x33), 0x00 },
	{ CCI_REG8(0x53), 0x90 },
	{ CCI_REG8(0xe6), 0x50 },
	{ CCI_REG8(0x39), 0x07 },
	{ CCI_REG8(0x43), 0x04 },
	{ CCI_REG8(0x46), 0x4a },
	{ CCI_REG8(0x7c), 0xa0 },
	{ CCI_REG8(0xd0), 0xbe },
	{ CCI_REG8(0xd1), 0x60 },
	{ CCI_REG8(0xd2), 0x40 },
	{ CCI_REG8(0xd3), 0xf3 },
	{ CCI_REG8(0xde), 0x1d },
	{ CCI_REG8(0xcd), 0x05 },
	{ CCI_REG8(0xce), 0x6f },
	{ CCI_REG8(0xfc), 0x88 },
	{ CCI_REG8(0xfe), 0x10 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfc), 0x8e },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfc), 0x88 },
	{ CCI_REG8(0xfe), 0x10 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfc), 0x8e },
	{ CCI_REG8(0xfe), 0x04 },
	{ CCI_REG8(0xe0), 0x01 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x53), 0x54 },
	{ CCI_REG8(0x87), 0x53 },
	{ CCI_REG8(0x89), 0x03 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xb0), 0x74 },
	{ CCI_REG8(0xb1), 0x04 },
	{ CCI_REG8(0xb2), 0x00 },
	{ CCI_REG8(0xb6), 0x00 },
	{ CCI_REG8(0xfe), 0x04 },
	{ CCI_REG8(0xd8), 0x00 },
	{ CCI_REG8(0xc0), 0x40 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x60 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0xc0 },
	{ CCI_REG8(0xc0), 0x2a },
	{ CCI_REG8(0xc0), 0x80 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x40 },
	{ CCI_REG8(0xc0), 0xa0 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x90 },
	{ CCI_REG8(0xc0), 0x19 },
	{ CCI_REG8(0xc0), 0xc0 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0xD0 },
	{ CCI_REG8(0xc0), 0x2F },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x90 },
	{ CCI_REG8(0xc0), 0x39 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0x20 },
	{ CCI_REG8(0xc0), 0x04 },
	{ CCI_REG8(0xc0), 0x20 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x0f },
	{ CCI_REG8(0xc0), 0x40 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x1a },
	{ CCI_REG8(0xc0), 0x60 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0x20 },
	{ CCI_REG8(0xc0), 0x25 },
	{ CCI_REG8(0xc0), 0x80 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0xa0 },
	{ CCI_REG8(0xc0), 0x2c },
	{ CCI_REG8(0xc0), 0xa0 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x32 },
	{ CCI_REG8(0xc0), 0xc0 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0x20 },
	{ CCI_REG8(0xc0), 0x38 },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0x60 },
	{ CCI_REG8(0xc0), 0x3c },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x02 },
	{ CCI_REG8(0xc0), 0xa0 },
	{ CCI_REG8(0xc0), 0x40 },
	{ CCI_REG8(0xc0), 0x80 },
	{ CCI_REG8(0xc0), 0x02 },
	{ CCI_REG8(0xc0), 0x18 },
	{ CCI_REG8(0xc0), 0x5c },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x9f), 0x10 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x26), 0x20 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x40), 0x22 },
	{ CCI_REG8(0x46), 0x7f },
	{ CCI_REG8(0x49), 0x0f },
	{ CCI_REG8(0x4a), 0xf0 },
	{ CCI_REG8(0xfe), 0x04 },
	{ CCI_REG8(0x14), 0x80 },
	{ CCI_REG8(0x15), 0x80 },
	{ CCI_REG8(0x16), 0x80 },
	{ CCI_REG8(0x17), 0x80 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x41), 0x20 },
	{ CCI_REG8(0x4c), 0x00 },
	{ CCI_REG8(0x4d), 0x0c },
	{ CCI_REG8(0x44), 0x08 },
	{ CCI_REG8(0x48), 0x03 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x90), 0x01 },
	{ CCI_REG8(0x91), 0x00 },
	{ CCI_REG8(0x92), 0x06 },
	{ CCI_REG8(0x93), 0x00 },
	{ CCI_REG8(0x94), 0x06 },
	{ CCI_REG8(0x95), 0x04 },
	{ CCI_REG8(0x96), 0xb0 },
	{ CCI_REG8(0x97), 0x06 },
	{ CCI_REG8(0x98), 0x40 },
	{ CCI_REG8(0xfe), 0x03 },
	{ CCI_REG8(0x01), 0x23 },
	{ CCI_REG8(0x03), 0xce },
	{ CCI_REG8(0x04), 0x48 },
	{ CCI_REG8(0x15), 0x00 },
	{ CCI_REG8(0x21), 0x10 },
	{ CCI_REG8(0x22), 0x05 },
	{ CCI_REG8(0x23), 0x20 },
	{ CCI_REG8(0x25), 0x20 },
	{ CCI_REG8(0x26), 0x08 },
	{ CCI_REG8(0x29), 0x06 },
	{ CCI_REG8(0x2a), 0x0a },
	{ CCI_REG8(0x2b), 0x08 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x8c), 0x10 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x3e), 0x00 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x90), 0x01 },
	{ CCI_REG8(0x92), 0x06 },
	{ CCI_REG8(0x94), 0x06 },
	{ CCI_REG8(0x95), 0x04 },
	{ CCI_REG8(0x96), 0xb0 },
	{ CCI_REG8(0x97), 0x06 },
	{ CCI_REG8(0x98), 0x40 },
};

static const u16 gc02m1_agc_table[][2] = {
	{ 1024, 0 }, { 1536, 1 }, { 2035, 2 }, { 2519, 3 },
	{ 3165, 4 }, { 3626, 5 }, { 4147, 6 }, { 4593, 7 },
	{ 5095, 8 }, { 5697, 9 }, { 6270, 10 }, { 6714, 11 },
	{ 7210, 12 }, { 7686, 13 }, { 8214, 14 }, { 10337, 15 },
};

static inline struct gc02m1 *to_gc02m1(struct v4l2_subdev *sd)
{
	return container_of(sd, struct gc02m1, sd);
}

static int gc02m1_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc02m1 *gc02m1 = to_gc02m1(sd);
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(gc02m1_supply_name),
				    gc02m1->supplies);
	if (ret < 0) {
		dev_err(gc02m1->dev, "failed to enable regulators: %d\n", ret);
		return ret;
	}

	ret = clk_prepare_enable(gc02m1->xclk);
	if (ret < 0) {
		regulator_bulk_disable(ARRAY_SIZE(gc02m1_supply_name),
				       gc02m1->supplies);
		dev_err(gc02m1->dev, "clk prepare enable failed: %d\n", ret);
		return ret;
	}

	fsleep(GC02M1_SLEEP_US);
	gpiod_set_value_cansleep(gc02m1->reset_gpio, 0);
	fsleep(5 * USEC_PER_MSEC);

	return 0;
}

static int gc02m1_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc02m1 *gc02m1 = to_gc02m1(sd);

	gpiod_set_value_cansleep(gc02m1->reset_gpio, 1);
	clk_disable_unprepare(gc02m1->xclk);
	regulator_bulk_disable(ARRAY_SIZE(gc02m1_supply_name),
			       gc02m1->supplies);

	return 0;
}

static int gc02m1_set_gain(struct gc02m1 *gc02m1, u32 gain)
{
	u32 reg_gain = gain * 16;
	u32 temp_gain;
	int idx, ret;

	for (idx = ARRAY_SIZE(gc02m1_agc_table) - 1; idx >= 0; idx--)
		if (reg_gain >= gc02m1_agc_table[idx][0])
			break;
	if (idx < 0)
		idx = 0;

	temp_gain = (reg_gain * 0x400) / gc02m1_agc_table[idx][0];

	ret = cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, NULL);
	cci_write(gc02m1->regmap, GC02M1_REG_AGAIN_IDX, gc02m1_agc_table[idx][1], &ret);
	cci_write(gc02m1->regmap, GC02M1_REG_DGAIN, temp_gain & 0x1fff, &ret);
	return ret;
}

static int gc02m1_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct gc02m1 *gc02m1 = container_of(ctrl->handler, struct gc02m1, ctrls);
	int ret = 0;
	u64 val;

	if (ctrl->id == V4L2_CID_VBLANK) {
		s64 exposure_max = GC02M1_NATIVE_HEIGHT + ctrl->val - GC02M1_EXP_MARGIN;

		__v4l2_ctrl_modify_range(gc02m1->exposure,
					 gc02m1->exposure->minimum,
					 exposure_max, gc02m1->exposure->step,
					 exposure_max);
	}

	if (!pm_runtime_get_if_active(gc02m1->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		ret = cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, NULL);
		cci_write(gc02m1->regmap, GC02M1_REG_EXP, ctrl->val & 0x3fff, &ret);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		ret = gc02m1_set_gain(gc02m1, ctrl->val);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, NULL);
		cci_write(gc02m1->regmap, GC02M1_REG_FRAME_LENGTH,
			  (GC02M1_NATIVE_HEIGHT + ctrl->val) & 0x3fff, &ret);
		break;
	case V4L2_CID_HFLIP:
		ret = cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, NULL);
		cci_read(gc02m1->regmap, GC02M1_REG_FLIP, &val, &ret);
		cci_update_bits(gc02m1->regmap, GC02M1_REG_FLIP, GC02M1_FLIP_H_MASK,
				ctrl->val ? GC02M1_FLIP_H_MASK : 0, &ret);
		break;
	case V4L2_CID_VFLIP:
		ret = cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, NULL);
		cci_read(gc02m1->regmap, GC02M1_REG_FLIP, &val, &ret);
		cci_update_bits(gc02m1->regmap, GC02M1_REG_FLIP, GC02M1_FLIP_V_MASK,
				ctrl->val ? GC02M1_FLIP_V_MASK : 0, &ret);
		break;
	default:
		break;
	}

	pm_runtime_put(gc02m1->dev);
	return ret;
}

static const struct v4l2_ctrl_ops gc02m1_ctrl_ops = {
	.s_ctrl = gc02m1_set_ctrl,
};

static int gc02m1_s_stream(struct v4l2_subdev *sd, int enable)
{
	struct gc02m1 *gc02m1 = to_gc02m1(sd);
	struct v4l2_subdev_state *state;
	int ret;

	state = v4l2_subdev_lock_and_get_active_state(sd);

	if (enable) {
		ret = pm_runtime_resume_and_get(gc02m1->dev);
		if (ret < 0)
			goto unlock;

		ret = cci_multi_reg_write(gc02m1->regmap, gc02m1_init_regs,
					  ARRAY_SIZE(gc02m1_init_regs), NULL);
		if (ret)
			goto err_rpm_put;

		ret = __v4l2_ctrl_handler_setup(&gc02m1->ctrls);
		if (ret)
			goto err_rpm_put;

		ret = cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, NULL);
		cci_write(gc02m1->regmap, GC02M1_REG_STREAM, 0x90, &ret);
		if (ret)
			goto err_rpm_put;
	} else {
		ret = cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, NULL);
		cci_write(gc02m1->regmap, GC02M1_REG_STREAM, 0x00, &ret);
		pm_runtime_put(gc02m1->dev);
	}

unlock:
	v4l2_subdev_unlock_state(state);
	return ret;

err_rpm_put:
	pm_runtime_put(gc02m1->dev);
	goto unlock;
}

static int gc02m1_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;
	code->code = GC02M1_MBUS_CODE;
	return 0;
}

static int gc02m1_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index > 0 || fse->code != GC02M1_MBUS_CODE)
		return -EINVAL;
	fse->min_width = GC02M1_NATIVE_WIDTH;
	fse->max_width = GC02M1_NATIVE_WIDTH;
	fse->min_height = GC02M1_NATIVE_HEIGHT;
	fse->max_height = GC02M1_NATIVE_HEIGHT;
	return 0;
}

static void gc02m1_update_pad_format(struct v4l2_mbus_framefmt *fmt)
{
	fmt->width = GC02M1_NATIVE_WIDTH;
	fmt->height = GC02M1_NATIVE_HEIGHT;
	fmt->code = GC02M1_MBUS_CODE;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_MAP_YCBCR_ENC_DEFAULT(fmt->colorspace);
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int gc02m1_set_format(struct v4l2_subdev *sd,
			     const struct v4l2_subdev_client_info *ci,
			     struct v4l2_subdev_state *state,
			     struct v4l2_subdev_format *fmt)
{
	struct v4l2_mbus_framefmt *mbus_fmt;
	struct v4l2_rect *crop;

	crop = v4l2_subdev_state_get_crop(state, 0);
	crop->width = GC02M1_NATIVE_WIDTH;
	crop->height = GC02M1_NATIVE_HEIGHT;

	gc02m1_update_pad_format(&fmt->format);
	mbus_fmt = v4l2_subdev_state_get_format(state, 0);
	*mbus_fmt = fmt->format;

	return 0;
}

static int gc02m1_get_selection(struct v4l2_subdev *sd,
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
		sel->r.width = GC02M1_NATIVE_WIDTH;
		sel->r.height = GC02M1_NATIVE_HEIGHT;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int gc02m1_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.code = GC02M1_MBUS_CODE,
			.width = GC02M1_NATIVE_WIDTH,
			.height = GC02M1_NATIVE_HEIGHT,
		},
	};

	return gc02m1_set_format(sd, NULL, state, &fmt);
}

static const struct v4l2_subdev_video_ops gc02m1_video_ops = {
	.s_stream = gc02m1_s_stream,
};

static const struct v4l2_subdev_pad_ops gc02m1_subdev_pad_ops = {
	.enum_mbus_code = gc02m1_enum_mbus_code,
	.enum_frame_size = gc02m1_enum_frame_size,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = gc02m1_set_format,
	.get_selection = gc02m1_get_selection,
};

static const struct v4l2_subdev_ops gc02m1_subdev_ops = {
	.video = &gc02m1_video_ops,
	.pad = &gc02m1_subdev_pad_ops,
};

static const struct v4l2_subdev_internal_ops gc02m1_internal_ops = {
	.init_state = gc02m1_init_state,
};

static int gc02m1_parse_fwnode(struct gc02m1 *gc02m1)
{
	struct fwnode_handle *endpoint;
	struct v4l2_fwnode_endpoint bus_cfg = {
		.bus_type = V4L2_MBUS_CSI2_DPHY,
	};
	int ret;

	endpoint = fwnode_graph_get_endpoint_by_id(dev_fwnode(gc02m1->dev), 0, 0,
						   FWNODE_GRAPH_ENDPOINT_NEXT);
	if (!endpoint)
		return -EINVAL;

	ret = v4l2_fwnode_endpoint_alloc_parse(endpoint, &bus_cfg);
	if (!ret)
		ret = v4l2_link_freq_to_bitmap(gc02m1->dev,
					       bus_cfg.link_frequencies,
					       bus_cfg.nr_of_link_frequencies,
					       gc02m1_link_freq_menu_items,
					       ARRAY_SIZE(gc02m1_link_freq_menu_items),
					       &gc02m1->link_freq_bitmap);

	v4l2_fwnode_endpoint_free(&bus_cfg);
	fwnode_handle_put(endpoint);
	return ret;
}

static int gc02m1_init_controls(struct gc02m1 *gc02m1)
{
	struct i2c_client *client = v4l2_get_subdevdata(&gc02m1->sd);
	struct v4l2_ctrl_handler *ctrl_hdlr = &gc02m1->ctrls;
	struct v4l2_fwnode_device_properties props;
	s64 exposure_max, h_blank;
	u64 pixel_rate;
	int ret;

	ret = v4l2_ctrl_handler_init(ctrl_hdlr, 8);
	if (ret)
		return ret;

	v4l2_ctrl_new_std(ctrl_hdlr, &gc02m1_ctrl_ops, V4L2_CID_HFLIP, 0, 1, 1, 0);
	v4l2_ctrl_new_std(ctrl_hdlr, &gc02m1_ctrl_ops, V4L2_CID_VFLIP, 0, 1, 1, 1);

	gc02m1->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr, &gc02m1_ctrl_ops,
						   V4L2_CID_LINK_FREQ,
						   __fls(gc02m1->link_freq_bitmap), 0,
						   gc02m1_link_freq_menu_items);
	if (gc02m1->link_freq)
		gc02m1->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	pixel_rate = div_u64(gc02m1_link_freq_menu_items[0] * 2 * GC02M1_DATA_LANES,
			     GC02M1_RGB_DEPTH);
	gc02m1->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &gc02m1_ctrl_ops,
						V4L2_CID_PIXEL_RATE, 0,
						pixel_rate, 1, pixel_rate);

	gc02m1->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &gc02m1_ctrl_ops,
					    V4L2_CID_VBLANK,
					    GC02M1_VTS_DEF - GC02M1_NATIVE_HEIGHT,
					    GC02M1_VTS_MAX - GC02M1_NATIVE_HEIGHT,
					    1, GC02M1_VTS_DEF - GC02M1_NATIVE_HEIGHT);

	h_blank = GC02M1_HTS - GC02M1_NATIVE_WIDTH;
	gc02m1->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &gc02m1_ctrl_ops,
					    V4L2_CID_HBLANK, h_blank, h_blank,
					    1, h_blank);
	if (gc02m1->hblank)
		gc02m1->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	v4l2_ctrl_new_std(ctrl_hdlr, &gc02m1_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  GC02M1_AGAIN_MIN, GC02M1_AGAIN_MAX,
			  GC02M1_AGAIN_STEP, GC02M1_AGAIN_MIN);

	exposure_max = GC02M1_VTS_DEF - GC02M1_EXP_MARGIN;
	gc02m1->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &gc02m1_ctrl_ops,
					      V4L2_CID_EXPOSURE, GC02M1_EXP_MIN,
					      exposure_max, GC02M1_EXP_STEP,
					      exposure_max);

	ret = v4l2_fwnode_device_parse(&client->dev, &props);
	if (ret)
		goto error_ctrls;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &gc02m1_ctrl_ops, &props);
	if (ret)
		goto error_ctrls;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		goto error_ctrls;
	}

	gc02m1->sd.ctrl_handler = ctrl_hdlr;
	return 0;

error_ctrls:
	v4l2_ctrl_handler_free(ctrl_hdlr);
	return ret;
}

static int gc02m1_identify_module(struct gc02m1 *gc02m1)
{
	u64 val;
	int ret;

	ret = cci_read(gc02m1->regmap, GC02M1_REG_CHIP_ID, &val, NULL);
	if (ret) {
		dev_err(gc02m1->dev, "failed to read chip id: %d\n", ret);
		return ret;
	}

	if (val != GC02M1_CHIP_ID) {
		dev_err(gc02m1->dev, "chip id mismatch: 0x%04x != 0x%04llx\n",
			GC02M1_CHIP_ID, val);
		return -ENXIO;
	}

	dev_info(gc02m1->dev, "identified chip id 0x%04llx\n", val);
	return 0;
}

static int gc02m1_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gc02m1 *gc02m1;
	unsigned int i;
	int ret;

	gc02m1 = devm_kzalloc(dev, sizeof(*gc02m1), GFP_KERNEL);
	if (!gc02m1)
		return -ENOMEM;

	gc02m1->dev = dev;

	ret = gc02m1_parse_fwnode(gc02m1);
	if (ret)
		return ret;

	gc02m1->regmap = devm_cci_regmap_init_i2c(client, 8);
	if (IS_ERR(gc02m1->regmap))
		return dev_err_probe(dev, PTR_ERR(gc02m1->regmap),
				     "failed to init CCI\n");

	gc02m1->xclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(gc02m1->xclk))
		return dev_err_probe(dev, PTR_ERR(gc02m1->xclk),
				     "failed to get xclk\n");

	for (i = 0; i < ARRAY_SIZE(gc02m1_supply_name); i++)
		gc02m1->supplies[i].supply = gc02m1_supply_name[i];

	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(gc02m1_supply_name),
				      gc02m1->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	gc02m1->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(gc02m1->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(gc02m1->reset_gpio),
				     "failed to get reset gpio\n");

	v4l2_i2c_subdev_init(&gc02m1->sd, client, &gc02m1_subdev_ops);
	gc02m1->sd.internal_ops = &gc02m1_internal_ops;

	ret = gc02m1_power_on(gc02m1->dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on\n");

	ret = gc02m1_identify_module(gc02m1);
	if (ret)
		goto err_power_off;

	ret = gc02m1_init_controls(gc02m1);
	if (ret)
		goto err_power_off;

	gc02m1->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	gc02m1->pad.flags = MEDIA_PAD_FL_SOURCE;
	gc02m1->sd.dev = dev;
	gc02m1->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;

	ret = media_entity_pads_init(&gc02m1->sd.entity, 1, &gc02m1->pad);
	if (ret < 0)
		goto err_ctrls;

	gc02m1->sd.state_lock = gc02m1->ctrls.lock;
	ret = v4l2_subdev_init_finalize(&gc02m1->sd);
	if (ret < 0)
		goto err_media;

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);
	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	ret = v4l2_async_register_subdev_sensor(&gc02m1->sd);
	if (ret < 0)
		goto err_rpm;

	return 0;

err_rpm:
	pm_runtime_disable(dev);
	v4l2_subdev_cleanup(&gc02m1->sd);
err_media:
	media_entity_cleanup(&gc02m1->sd.entity);
err_ctrls:
	v4l2_ctrl_handler_free(&gc02m1->ctrls);
err_power_off:
	gc02m1_power_off(dev);
	return ret;
}

static void gc02m1_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct gc02m1 *gc02m1 = to_gc02m1(sd);

	v4l2_async_unregister_subdev(&gc02m1->sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&gc02m1->sd.entity);
	v4l2_ctrl_handler_free(&gc02m1->ctrls);

	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		gc02m1_power_off(gc02m1->dev);
	pm_runtime_set_suspended(&client->dev);
}

static const struct of_device_id gc02m1_of_match[] = {
	{ .compatible = "galaxycore,gc02m1" },
	{}
};
MODULE_DEVICE_TABLE(of, gc02m1_of_match);

static DEFINE_RUNTIME_DEV_PM_OPS(gc02m1_pm_ops, gc02m1_power_off, gc02m1_power_on, NULL);

static struct i2c_driver gc02m1_i2c_driver = {
	.driver = {
		.of_match_table = gc02m1_of_match,
		.pm = pm_ptr(&gc02m1_pm_ops),
		.name = "gc02m1",
	},
	.probe = gc02m1_probe,
	.remove = gc02m1_remove,
};
module_i2c_driver(gc02m1_i2c_driver);

MODULE_DESCRIPTION("GalaxyCore GC02M1 sensor driver");
MODULE_LICENSE("GPL");
