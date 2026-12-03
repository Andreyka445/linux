// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6878 device information NVMEM provider
 *
 * MediaTek LK exposes these read-only SoC registers through its devinfo ABI
 * (/chosen/atag,devinfo). Prefer the bootloader handoff when present because
 * eFuse MMIO (0x11f10000) can be protected by TrustZone/DevAPC on devices
 * such as Nothing Phone (3a) Lite (galaxian), falling back to sparse MMIO
 * reads otherwise.
 */

#include <linux/device.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/nvmem-provider.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#define MT6878_DEVINFO_WORDS		199
#define MT6878_DEVINFO_ATAG_MAX_WORDS	400

struct mt6878_devinfo_map {
	u16 index;
	u16 offset;
};

struct mt6878_devinfo {
	void __iomem *base;
	u32 *atag_data;
	unsigned int atag_words;
};

static const struct mt6878_devinfo_map mt6878_lvts_words[] = {
	{ 80, 0x1d0 }, { 81, 0x1d4 }, { 82, 0x1d8 }, { 83, 0x1dc },
	{ 84, 0x1e0 },
	{ 107, 0x19c }, { 108, 0x1a0 }, { 109, 0x1a4 }, { 110, 0x1a8 },
	{ 111, 0x1ac }, { 112, 0x1b0 }, { 113, 0x1b4 }, { 114, 0x1b8 },
	{ 115, 0x1bc }, { 116, 0x1c0 }, { 117, 0x1c4 }, { 118, 0x1c8 },
	{ 182, 0x304 },
	{ 196, 0x1e8 }, { 197, 0x1ec }, { 198, 0x1f0 },
};

static const struct mt6878_devinfo_map *mt6878_devinfo_find(unsigned int index)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(mt6878_lvts_words); i++)
		if (mt6878_lvts_words[i].index == index)
			return &mt6878_lvts_words[i];

	return NULL;
}

static int mt6878_devinfo_parse_atag(struct device *dev,
				     struct mt6878_devinfo *devinfo)
{
	struct device_node *chosen;
	const u8 *prop;
	u32 words;
	int len, ret = -ENOENT;
	unsigned int i;

	chosen = of_find_node_by_path("/chosen");
	if (!chosen)
		chosen = of_find_node_by_path("/chosen@0");
	if (!chosen)
		return -ENOENT;

	prop = of_get_property(chosen, "atag,devinfo", &len);
	if (!prop || len < sizeof(__le32))
		goto out_put;

	words = get_unaligned_le32(prop);
	if (!words || words > MT6878_DEVINFO_ATAG_MAX_WORDS ||
	    (size_t)len < (size_t)(words + 1) * sizeof(__le32)) {
		dev_warn(dev, "ignoring invalid atag,devinfo (words=%u len=%d)\n",
			 words, len);
		ret = -EINVAL;
		goto out_put;
	}

	devinfo->atag_data = devm_kcalloc(dev, words, sizeof(u32), GFP_KERNEL);
	if (!devinfo->atag_data) {
		ret = -ENOMEM;
		goto out_put;
	}

	for (i = 0; i < words; i++)
		devinfo->atag_data[i] =
			get_unaligned_le32(prop + (i + 1) * sizeof(__le32));

	devinfo->atag_words = words;
	ret = 0;

out_put:
	of_node_put(chosen);
	return ret;
}

static int mt6878_devinfo_read(void *context, unsigned int offset,
			       void *value, size_t bytes)
{
	struct mt6878_devinfo *devinfo = context;
	size_t max_bytes = devinfo->atag_data ?
			   devinfo->atag_words * sizeof(u32) :
			   MT6878_DEVINFO_WORDS * sizeof(u32);
	u8 *out = value;

	if (offset > max_bytes || bytes > max_bytes - offset)
		return -EINVAL;

	while (bytes) {
		unsigned int index = offset / sizeof(u32);
		unsigned int word_offset = offset % sizeof(u32);
		size_t chunk = min_t(size_t, bytes, sizeof(u32) - word_offset);
		u32 word;

		if (devinfo->atag_data) {
			word = devinfo->atag_data[index];
		} else {
			const struct mt6878_devinfo_map *map;

			map = mt6878_devinfo_find(index);
			if (!map)
				return -EINVAL;

			word = readl(devinfo->base + map->offset);
		}

		memcpy(out, (u8 *)&word + word_offset, chunk);
		offset += chunk;
		out += chunk;
		bytes -= chunk;
	}

	return 0;
}

static int mt6878_devinfo_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mt6878_devinfo *devinfo;
	struct nvmem_config config = {};
	struct nvmem_device *nvmem;
	int ret;

	devinfo = devm_kzalloc(dev, sizeof(*devinfo), GFP_KERNEL);
	if (!devinfo)
		return -ENOMEM;

	ret = mt6878_devinfo_parse_atag(dev, devinfo);
	if (ret == -ENOMEM)
		return ret;

	if (!devinfo->atag_data) {
		if (of_machine_is_compatible("nothing,galaxian"))
			return dev_err_probe(dev, -ENODEV,
					     "atag,devinfo missing; refusing unsafe eFuse MMIO on galaxian\n");
		devinfo->base = devm_platform_ioremap_resource(pdev, 0);
		if (IS_ERR(devinfo->base))
			return PTR_ERR(devinfo->base);
	}

	config.name = "mt6878-devinfo";
	config.dev = dev;
	config.owner = THIS_MODULE;
	config.read_only = true;
	config.root_only = true;
	config.stride = 1;
	config.word_size = 1;
	config.size = devinfo->atag_data ?
		      devinfo->atag_words * sizeof(u32) :
		      MT6878_DEVINFO_WORDS * sizeof(u32);
	config.reg_read = mt6878_devinfo_read;
	config.priv = devinfo;

	nvmem = devm_nvmem_register(dev, &config);
	if (IS_ERR(nvmem))
		return dev_err_probe(dev, PTR_ERR(nvmem),
				     "failed to register NVMEM provider\n");

	if (devinfo->atag_data)
		dev_info(dev, "registered read-only calibration cells from atag,devinfo (%u words)\n",
			 devinfo->atag_words);
	else
		dev_info(dev, "registered read-only LVTS calibration cells\n");

	return 0;
}

static const struct of_device_id mt6878_devinfo_of_match[] = {
	{ .compatible = "mediatek,mt6878-devinfo" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6878_devinfo_of_match);

static struct platform_driver mt6878_devinfo_driver = {
	.probe = mt6878_devinfo_probe,
	.driver = {
		.name = "mt6878-devinfo",
		.of_match_table = mt6878_devinfo_of_match,
	},
};
module_platform_driver(mt6878_devinfo_driver);

MODULE_AUTHOR("xxxvik-xakerxxx <19531907+xxxvik-xakerxxx@users.noreply.github.com>");
MODULE_DESCRIPTION("MediaTek MT6878 device information NVMEM provider");
MODULE_LICENSE("GPL");
