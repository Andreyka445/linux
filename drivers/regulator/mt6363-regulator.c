// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal regulator support for MediaTek MT6363 connectivity rails.
 */

#include <linux/mfd/mt6363/registers.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>

static const unsigned int mt6363_vcn13_voltages[] = {
	900000, 1000000, 1100000, 1200000,
	1300000, 1700000, 1800000, 1810000,
};

static const unsigned int mt6363_vrfio18_voltages[] = {
	600000, 700000, 800000, 900000,
	1000000, 1100000, 1200000, 1300000,
	1400000, 1500000, 1600000, 1700000,
	1800000, 1900000, 2000000, 2100000,
};

static const struct regulator_ops mt6363_ldo_ops = {
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
	.list_voltage = regulator_list_voltage_table,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
};

static const struct regulator_desc mt6363_regulators[] = {
	{
		.name = "vcn13",
		.of_match = "vcn13",
		.ops = &mt6363_ldo_ops,
		.type = REGULATOR_VOLTAGE,
		.owner = THIS_MODULE,
		.volt_table = mt6363_vcn13_voltages,
		.n_voltages = ARRAY_SIZE(mt6363_vcn13_voltages),
		.enable_reg = MT6363_VCN13_ENABLE,
		.enable_mask = BIT(0),
		.vsel_reg = MT6363_VCN13_VSEL,
		.vsel_mask = GENMASK(3, 0),
	},
	{
		.name = "vrfio18",
		.of_match = "vrfio18",
		.ops = &mt6363_ldo_ops,
		.type = REGULATOR_VOLTAGE,
		.owner = THIS_MODULE,
		.volt_table = mt6363_vrfio18_voltages,
		.n_voltages = ARRAY_SIZE(mt6363_vrfio18_voltages),
		.enable_reg = MT6363_VRFIO18_ENABLE,
		.enable_mask = BIT(0),
		.vsel_reg = MT6363_VRFIO18_VSEL,
		.vsel_mask = GENMASK(3, 0),
	},
};

static int mt6363_regulator_probe(struct platform_device *pdev)
{
	struct regulator_config config = {};
	struct regmap *regmap;
	unsigned int i;

	regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!regmap)
		return dev_err_probe(&pdev->dev, -ENODEV,
				     "failed to get parent regmap\n");

	config.dev = &pdev->dev;
	config.regmap = regmap;

	for (i = 0; i < ARRAY_SIZE(mt6363_regulators); i++) {
		struct regulator_dev *rdev;

		rdev = devm_regulator_register(&pdev->dev,
					      &mt6363_regulators[i], &config);
		if (IS_ERR(rdev))
			return dev_err_probe(&pdev->dev, PTR_ERR(rdev),
					     "failed to register %s\n",
					     mt6363_regulators[i].name);
	}

	return 0;
}

static const struct of_device_id mt6363_regulator_of_match[] = {
	{ .compatible = "mediatek,mt6363-regulator" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6363_regulator_of_match);

static struct platform_driver mt6363_regulator_driver = {
	.probe = mt6363_regulator_probe,
	.driver = {
		.name = "mt6363-regulator",
		.of_match_table = mt6363_regulator_of_match,
	},
};
module_platform_driver(mt6363_regulator_driver);

MODULE_DESCRIPTION("MediaTek MT6363 connectivity regulator driver");
MODULE_LICENSE("GPL");
