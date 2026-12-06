// SPDX-License-Identifier: GPL-2.0-only
/*
 * Raydium RM69220 AMOLED panel (Nothing Phone 3a Lite / galaxian)
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>

#include <drm/display/drm_dsc.h>
#include <drm/display/drm_dsc_helper.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>

#include <video/mipi_display.h>

#define RM69220_WIDTH		1080
#define RM69220_HEIGHT		2392
#define RM69220_MAX_BRIGHTNESS	4095

struct rm69220_cmd {
	bool gen;
	u8 len;
	u8 delay_ms;
	u8 data[16];
};

struct rm69220_variant {
	const struct drm_display_mode *mode_60;
	const struct drm_display_mode *mode_120;
	const struct rm69220_cmd *init_cmds;
	size_t num_init_cmds;
	unsigned long hs_rate;
};

struct rm69220 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct drm_dsc_config dsc;
	struct backlight_device *backlight;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *vddi_en_gpio;
	struct gpio_desc *dvdd_en_gpio;
	struct gpio_desc *vci_en_gpio;
	const struct rm69220_variant *variant;
	struct mutex lock;
	u32 refresh_rate;
	bool prepared;
	bool enabled;
};

static inline struct rm69220 *to_rm69220(struct drm_panel *panel)
{
	return container_of(panel, struct rm69220, panel);
}

static const struct rm69220_cmd rm69220_boe_init_cmds[] = {
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x76 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9a, 0x10 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9b, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x77 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9a, 0x10 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9b, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x78 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9a, 0x10 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9b, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x79 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9a, 0xf0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9b, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x74 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x1a, 0xe0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x1b, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xd0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9b, 0x9b } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xa0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x66, 0x06 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x49 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x87, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3f, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xa0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x04, 0x07 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4b, 0x40 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4d, 0x40 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x40 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xc0, 0x36 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xbf, 0x87 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xa1 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x58, 0x67 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x75, 0xa7 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xd0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0xad, 0x58 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0xae, 0x09 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x2f, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xd4 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x61, 0x08 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0xa2, 0x04 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfa, 0x01 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xd2 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x97, 0x08 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x36, 0x11 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x39, 0x89 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3a, 0x30 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3b, 0x80 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3d, 0x09 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3f, 0x58 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x40, 0x04 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x41, 0x38 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x42, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x43, 0x0d } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x44, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x45, 0x1c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x46, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x47, 0x1c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x48, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x49, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4a, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4b, 0x0e } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4d, 0x20 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4e, 0x01 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4f, 0x39 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x50, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x51, 0x07 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x53, 0x0c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x54, 0x08 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x55, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x56, 0x07 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x58, 0xd3 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x59, 0x18 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5a, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5b, 0x10 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5c, 0xf0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5d, 0x03 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5e, 0x0c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5f, 0x20 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x60, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x61, 0x06 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x62, 0x0b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x63, 0x0b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x64, 0x33 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x65, 0x0e } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x66, 0x1c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x67, 0x2a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x68, 0x38 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x69, 0x46 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6a, 0x54 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6b, 0x62 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6c, 0x69 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6d, 0x70 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6e, 0x77 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6f, 0x79 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x70, 0x7b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x71, 0x7d } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x72, 0x7e } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x73, 0x01 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x74, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x75, 0x01 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x76, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x77, 0x09 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x78, 0x40 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x79, 0x09 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7a, 0xbe } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7b, 0x19 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7c, 0xfc } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7d, 0x19 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7e, 0xfa } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7f, 0x19 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x80, 0xf8 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x81, 0x1a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x82, 0x38 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x83, 0x1a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x84, 0x78 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x85, 0x1a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x86, 0xb6 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x87, 0x2a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x88, 0xf6 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x89, 0x2b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8a, 0x34 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8b, 0x2b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8c, 0x74 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8d, 0x3b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8e, 0x74 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8f, 0x6b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x90, 0xf4 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x91, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x92, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x93, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x94, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x95, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x96, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xa0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x06, 0x76 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7c, 0x15 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xd0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x11, 0x75 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x92, 0x03 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x42 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x17, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xd4 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x40, 0x03 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xfd } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x80, 0x04 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x83, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xa1 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x74, 0x70 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xc3, 0x83 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xc4, 0xff } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xc5, 0x7f } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfa, 0x01 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xc1, 0x03 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xc2, 0x03 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x35, 0x00 } },
	{ .gen = false, .len = 3, .delay_ms = 0, .data = { 0x51, 0x00, 0x03 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x00 } },
	{ .gen = false, .len = 1, .delay_ms = 120, .data = { 0x11 } },
	{ .gen = false, .len = 1, .delay_ms = 0, .data = { 0x29 } },
};

static const struct rm69220_cmd rm69220_vxn_init_cmds[] = {
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xd0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x9b, 0x9b } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x2f, 0x07 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0xd2 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x97, 0x08 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x36, 0x11 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x39, 0x89 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3a, 0x30 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3b, 0x80 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3d, 0x09 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x3f, 0x58 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x40, 0x04 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x41, 0x38 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x42, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x43, 0x0d } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x44, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x45, 0x1c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x46, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x47, 0x1c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x48, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x49, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4a, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4b, 0x0e } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4d, 0x20 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4e, 0x01 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x4f, 0x39 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x50, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x51, 0x07 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x53, 0x0c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x54, 0x08 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x55, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x56, 0x07 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x58, 0xd3 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x59, 0x18 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5a, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5b, 0x10 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5c, 0xf0 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5d, 0x03 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5e, 0x0c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x5f, 0x20 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x60, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x61, 0x06 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x62, 0x0b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x63, 0x0b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x64, 0x33 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x65, 0x0e } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x66, 0x1c } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x67, 0x2a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x68, 0x38 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x69, 0x46 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6a, 0x54 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6b, 0x62 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6c, 0x69 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6d, 0x70 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6e, 0x77 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x6f, 0x79 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x70, 0x7b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x71, 0x7d } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x72, 0x7e } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x73, 0x01 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x74, 0x02 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x75, 0x01 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x76, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x77, 0x09 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x78, 0x40 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x79, 0x09 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7a, 0xbe } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7b, 0x19 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7c, 0xfc } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7d, 0x19 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7e, 0xfa } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x7f, 0x19 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x80, 0xf8 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x81, 0x1a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x82, 0x38 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x83, 0x1a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x84, 0x78 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x85, 0x1a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x86, 0xb6 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x87, 0x2a } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x88, 0xf6 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x89, 0x2b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8a, 0x34 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8b, 0x2b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8c, 0x74 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8d, 0x3b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8e, 0x74 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x8f, 0x6b } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x90, 0xf4 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x91, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x92, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x93, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x94, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x95, 0x00 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x96, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfa, 0x01 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xfe, 0x00 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xc1, 0x03 } },
	{ .gen = true, .len = 2, .delay_ms = 0, .data = { 0xc2, 0x03 } },
	{ .gen = false, .len = 2, .delay_ms = 0, .data = { 0x35, 0x00 } },
	{ .gen = false, .len = 1, .delay_ms = 120, .data = { 0x11 } },
	{ .gen = false, .len = 1, .delay_ms = 0, .data = { 0x29 } },
};

static const struct drm_display_mode rm69220_boe_mode_60 = {
	.clock = 342874,
	.hdisplay = 1080,
	.hsync_start = 1102,
	.hsync_end = 1106,
	.htotal = 1142,
	.vdisplay = 2392,
	.vsync_start = 4948,
	.vsync_end = 4952,
	.vtotal = 5004,
	.width_mm = 70,
	.height_mm = 155,
};

static const struct drm_display_mode rm69220_boe_mode_120 = {
	.clock = 345340,
	.hdisplay = 1080,
	.hsync_start = 1102,
	.hsync_end = 1106,
	.htotal = 1142,
	.vdisplay = 2392,
	.vsync_start = 2464,
	.vsync_end = 2468,
	.vtotal = 2520,
	.width_mm = 70,
	.height_mm = 155,
};

static const struct drm_display_mode rm69220_vxn_mode_60 = {
	.clock = 367718,
	.hdisplay = 1080,
	.hsync_start = 1188,
	.hsync_end = 1192,
	.htotal = 1216,
	.vdisplay = 2392,
	.vsync_start = 5020,
	.vsync_end = 5024,
	.vtotal = 5040,
	.width_mm = 70,
	.height_mm = 155,
};

static const struct drm_display_mode rm69220_vxn_mode_120 = {
	.clock = 367718,
	.hdisplay = 1080,
	.hsync_start = 1188,
	.hsync_end = 1192,
	.htotal = 1216,
	.vdisplay = 2392,
	.vsync_start = 2500,
	.vsync_end = 2504,
	.vtotal = 2520,
	.width_mm = 70,
	.height_mm = 155,
};

static const struct rm69220_variant rm69220_boe_variant = {
	.mode_60 = &rm69220_boe_mode_60,
	.mode_120 = &rm69220_boe_mode_120,
	.init_cmds = rm69220_boe_init_cmds,
	.num_init_cmds = ARRAY_SIZE(rm69220_boe_init_cmds),
	.hs_rate = 885000000,
};

static const struct rm69220_variant rm69220_vxn_variant = {
	.mode_60 = &rm69220_vxn_mode_60,
	.mode_120 = &rm69220_vxn_mode_120,
	.init_cmds = rm69220_vxn_init_cmds,
	.num_init_cmds = ARRAY_SIZE(rm69220_vxn_init_cmds),
	.hs_rate = 1038000000,
};

static void rm69220_power_off(struct rm69220 *ctx)
{
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(1000, 5000);
	gpiod_set_value_cansleep(ctx->vci_en_gpio, 0);
	usleep_range(1000, 5000);
	gpiod_set_value_cansleep(ctx->dvdd_en_gpio, 0);
	usleep_range(1000, 5000);
	gpiod_set_value_cansleep(ctx->vddi_en_gpio, 0);
}

static void rm69220_reset(struct rm69220 *ctx)
{
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(10000, 11000);
}

static int rm69220_set_brightness(struct rm69220 *ctx, u16 brightness)
{
	u8 cmd[3] = { 0x51, (brightness >> 8) & 0x0f, brightness & 0xff };
	int ret;

	ret = mipi_dsi_dcs_write_buffer(ctx->dsi, cmd, sizeof(cmd));
	return ret < 0 ? ret : 0;
}

static int rm69220_prepare(struct drm_panel *panel)
{
	struct rm69220 *ctx = to_rm69220(panel);
	size_t i;
	int ret;

	ctx->prepared = true; return 0;

	dev_info(&ctx->dsi->dev, "BISECT: wake-only (no reset/init)\n");
	mipi_dsi_dcs_exit_sleep_mode(ctx->dsi);
	msleep(120);
	mipi_dsi_dcs_set_display_on(ctx->dsi);
	rm69220_set_brightness(ctx, 1024);
	ctx->prepared = true;
	ctx->enabled = false;
	return 0;

	gpiod_set_value_cansleep(ctx->vddi_en_gpio, 1);
	usleep_range(1000, 5000);
	gpiod_set_value_cansleep(ctx->dvdd_en_gpio, 1);
	usleep_range(1000, 5000);
	gpiod_set_value_cansleep(ctx->vci_en_gpio, 1);
	usleep_range(5000, 10000);
	rm69220_reset(ctx);

	for (i = 0; i < ctx->variant->num_init_cmds; i++) {
		const struct rm69220_cmd *c = &ctx->variant->init_cmds[i];

		if (c->gen)
			ret = mipi_dsi_generic_write(ctx->dsi, c->data, c->len);
		else
			ret = mipi_dsi_dcs_write_buffer(ctx->dsi, c->data, c->len);
		if (ret < 0) {
			dev_err(&ctx->dsi->dev, "init cmd %zu failed: %d\n", i, ret);
			goto err_power_off;
		}
		if (c->delay_ms)
			msleep(c->delay_ms);
	}

	{
		u8 id[3] = { 0 };
		int id_ret = mipi_dsi_dcs_read(ctx->dsi, MIPI_DCS_GET_DISPLAY_ID, id, sizeof(id));
		dev_info(&ctx->dsi->dev, "rm69220 panel ID read (%d): %*ph\n", id_ret, 3, id);
	}
	rm69220_set_brightness(ctx, backlight_get_brightness(ctx->backlight));

	ctx->prepared = true;
	ctx->enabled = false;
	return 0;

err_power_off:
	rm69220_power_off(ctx);
	return ret;
}

static int rm69220_enable(struct drm_panel *panel)
{
	struct rm69220 *ctx = to_rm69220(panel);

	ctx->enabled = true; return 0;

	ctx->enabled = true;
	return backlight_enable(ctx->backlight);
}

static int rm69220_disable(struct drm_panel *panel)
{
	struct rm69220 *ctx = to_rm69220(panel);
	int ret;

	ctx->enabled = false; return 0;

	ret = backlight_disable(ctx->backlight);
	ctx->enabled = false;
	return ret;
}

static int rm69220_unprepare(struct drm_panel *panel)
{
	struct rm69220 *ctx = to_rm69220(panel);

	ctx->prepared = false; return 0;

	mipi_dsi_dcs_set_display_off(ctx->dsi);
	msleep(20);
	mipi_dsi_dcs_enter_sleep_mode(ctx->dsi);
	msleep(120);
	rm69220_power_off(ctx);
	ctx->prepared = false;
	return 0;
}

static int rm69220_get_modes(struct drm_panel *panel,
			     struct drm_connector *connector)
{
	struct rm69220 *ctx = to_rm69220(panel);
	const struct drm_display_mode *mode =
		ctx->refresh_rate == 120 ? ctx->variant->mode_120 : ctx->variant->mode_60;

	return drm_connector_helper_get_modes_fixed(connector, mode);
}

static const struct drm_panel_funcs rm69220_panel_funcs = {
	.prepare = rm69220_prepare,
	.enable = rm69220_enable,
	.disable = rm69220_disable,
	.unprepare = rm69220_unprepare,
	.get_modes = rm69220_get_modes,
};

static int rm69220_bl_update_status(struct backlight_device *backlight)
{
	struct rm69220 *ctx = bl_get_data(backlight);
	u16 brightness = backlight_get_brightness(backlight);
	int ret = 0;

	mutex_lock(&ctx->lock);
	if (ctx->prepared)
		ret = rm69220_set_brightness(ctx, brightness);
	mutex_unlock(&ctx->lock);

	return ret;
}

static const struct backlight_ops rm69220_bl_ops = {
	.update_status = rm69220_bl_update_status,
};

static int rm69220_init_dsc(struct rm69220 *ctx)
{
	struct drm_dsc_config *dsc = &ctx->dsc;
	int ret;

	dsc->dsc_version_major = 1;
	dsc->dsc_version_minor = 1;
	dsc->line_buf_depth = 9;
	dsc->bits_per_component = 8;
	dsc->convert_rgb = true;
	dsc->slice_count = 2;
	dsc->slice_width = 540;
	dsc->slice_height = 13;
	dsc->pic_width = RM69220_WIDTH;
	dsc->pic_height = RM69220_HEIGHT;
	dsc->bits_per_pixel = 8 << 4;
	dsc->block_pred_enable = true;

	drm_dsc_set_const_params(dsc);
	drm_dsc_set_rc_buf_thresh(dsc);
	ret = drm_dsc_setup_rc_params(dsc, DRM_DSC_1_1_PRE_SCR);
	if (ret)
		return ret;

	dsc->initial_xmit_delay = 512;
	dsc->initial_dec_delay = 526;
	dsc->initial_scale_value = 32;
	dsc->scale_increment_interval = 313;
	dsc->scale_decrement_interval = 7;
	dsc->first_line_bpg_offset = 12;
	dsc->nfl_bpg_offset = 2048;
	dsc->slice_bpg_offset = 2003;
	dsc->initial_offset = 6144;
	dsc->final_offset = 4336;
	dsc->slice_chunk_size = 540;

	return 0;
}

static int rm69220_probe(struct mipi_dsi_device *dsi)
{
	struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.max_brightness = RM69220_MAX_BRIGHTNESS,
		.brightness = 1023,
	};
	struct device *dev = &dsi->dev;
	struct rm69220 *ctx;
	u32 refresh_rate = 60;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct rm69220, panel,
				   &rm69220_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->variant = of_device_get_match_data(dev);
	if (!ctx->variant)
		return -ENODEV;

	ctx->dsi = dsi;
	mutex_init(&ctx->lock);

	of_property_read_u32(dev->of_node, "raydium,refresh-rate", &refresh_rate);
	ctx->refresh_rate = refresh_rate == 120 ? 120 : 60;

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio), "Failed to get reset-gpios\n");

	ctx->vddi_en_gpio = devm_gpiod_get(dev, "vddi-en", GPIOD_ASIS);
	if (IS_ERR(ctx->vddi_en_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->vddi_en_gpio), "Failed to get vddi-en-gpios\n");

	ctx->dvdd_en_gpio = devm_gpiod_get(dev, "dvdd-en", GPIOD_ASIS);
	if (IS_ERR(ctx->dvdd_en_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->dvdd_en_gpio), "Failed to get dvdd-en-gpios\n");

	ctx->vci_en_gpio = devm_gpiod_get(dev, "vci-en", GPIOD_ASIS);
	if (IS_ERR(ctx->vci_en_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->vci_en_gpio), "Failed to get vci-en-gpios\n");

	ret = rm69220_init_dsc(ctx);
	if (ret)
		return ret;

	ctx->backlight = devm_backlight_device_register(dev, dev_name(dev), dev,
							ctx, &rm69220_bl_ops, &props);
	if (IS_ERR(ctx->backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->backlight), "Failed to register backlight\n");

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
			  MIPI_DSI_MODE_LPM | MIPI_DSI_MODE_NO_EOT_PACKET;
	dsi->hs_rate = ctx->variant->hs_rate;
	dsi->dsc = &ctx->dsc;

	mipi_dsi_set_drvdata(dsi, ctx);
	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret) {
		drm_panel_remove(&ctx->panel);
		return ret;
	}

	return 0;
}

static void rm69220_remove(struct mipi_dsi_device *dsi)
{
	struct rm69220 *ctx = mipi_dsi_get_drvdata(dsi);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&ctx->panel);
}

static const struct of_device_id rm69220_of_match[] = {
	{ .compatible = "raydium,rm69220-boe", .data = &rm69220_boe_variant },
	{ .compatible = "raydium,rm69220-vxn", .data = &rm69220_vxn_variant },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, rm69220_of_match);

static struct mipi_dsi_driver rm69220_driver = {
	.probe = rm69220_probe,
	.remove = rm69220_remove,
	.driver = {
		.name = "panel-raydium-rm69220",
		.of_match_table = rm69220_of_match,
	},
};
module_mipi_dsi_driver(rm69220_driver);

MODULE_DESCRIPTION("Raydium RM69220 AMOLED DSI panel driver");
MODULE_LICENSE("GPL");
