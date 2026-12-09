// SPDX-License-Identifier: GPL-2.0-only
/*
 * MediaTek MT6685 SPMI Clock-IC RTC Driver
 */

#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/rtc.h>

#define MT6685_SCK_TOP_CKPDN_CON0_L_SET	0x515
#define MT6685_SCK_TOP_CKPDN_CON0_L_CLR	0x516
#define MT6685_RTC_MCLK_PDN_BIT		BIT(4)
#define MT6685_RTC_32K_CK_PDN_BIT	BIT(5)

#define RTC_DEFAULT_BASE		0x580
#define RTC_BBPU			0x08
#define RTC_TC_SEC			0x12
#define RTC_WRTGR			0x42

#define RTC_BBPU_KEY			0x4300
#define RTC_BBPU_CBUSY			BIT(6)
#define RTC_BBPU_RELOAD			BIT(5)

#define RTC_TC_SEC_MASK			0x3f
#define RTC_TC_MIN_MASK			0x3f
#define RTC_TC_HOU_MASK			0x1f
#define RTC_TC_DOM_MASK			0x1f
#define RTC_TC_MTH_MASK			0x0f
#define RTC_TC_YEA_MASK			0x7f

#define RTC_OFFSET_SEC			0
#define RTC_OFFSET_MIN			1
#define RTC_OFFSET_HOUR			2
#define RTC_OFFSET_DOM			3
#define RTC_OFFSET_DOW			4
#define RTC_OFFSET_MTH			5
#define RTC_OFFSET_YEAR			6
#define RTC_OFFSET_COUNT		7

#define RTC_MIN_YEAR			1968
#define RTC_BASE_YEAR			1900
#define RTC_MIN_YEAR_OFFSET		(RTC_MIN_YEAR - RTC_BASE_YEAR)

struct mt6685_rtc {
	struct device *dev;
	struct rtc_device *rtc_dev;
	struct regmap *regmap;
	struct mutex lock;
	u32 addr_base;
};

static void mt6685_rtc_clk_on(struct mt6685_rtc *rtc)
{
	regmap_write(rtc->regmap, MT6685_SCK_TOP_CKPDN_CON0_L_CLR,
		     MT6685_RTC_32K_CK_PDN_BIT | MT6685_RTC_MCLK_PDN_BIT);
	usleep_range(1000, 1500);
}

static void mt6685_rtc_clk_off(struct mt6685_rtc *rtc)
{
	regmap_write(rtc->regmap, MT6685_SCK_TOP_CKPDN_CON0_L_SET,
		     MT6685_RTC_32K_CK_PDN_BIT | MT6685_RTC_MCLK_PDN_BIT);
}

static int mt6685_rtc_read16(struct mt6685_rtc *rtc, u32 offset, u16 *val)
{
	__le16 raw = 0;
	int ret;

	ret = regmap_bulk_read(rtc->regmap, rtc->addr_base + offset, &raw, 2);
	if (ret)
		return ret;
	*val = le16_to_cpu(raw);
	return 0;
}

static int mt6685_rtc_write16(struct mt6685_rtc *rtc, u32 offset, u16 val)
{
	__le16 raw = cpu_to_le16(val);

	return regmap_bulk_write(rtc->regmap, rtc->addr_base + offset, &raw, 2);
}

static int mt6685_rtc_write_trigger(struct mt6685_rtc *rtc)
{
	unsigned long timeout = jiffies + HZ;
	u16 bbpu = 0;
	int ret;

	ret = mt6685_rtc_write16(rtc, RTC_WRTGR, 1);
	if (ret)
		return ret;

	while (1) {
		ret = mt6685_rtc_read16(rtc, RTC_BBPU, &bbpu);
		if (ret)
			return ret;
		if (!(bbpu & RTC_BBPU_CBUSY))
			return 0;
		if (time_after(jiffies, timeout))
			return -ETIMEDOUT;
		usleep_range(500, 1000);
	}
}

static int mt6685_rtc_read_once(struct mt6685_rtc *rtc, struct rtc_time *tm, int *sec_after)
{
	__le16 data[RTC_OFFSET_COUNT] = { 0 };
	u16 reload = 0, sec2 = 0;
	int ret, i;

	mt6685_rtc_clk_on(rtc);
	ret = mt6685_rtc_read16(rtc, RTC_BBPU, &reload);
	if (!ret) {
		reload |= RTC_BBPU_KEY | RTC_BBPU_RELOAD;
		ret = mt6685_rtc_write16(rtc, RTC_BBPU, reload);
		if (!ret)
			ret = mt6685_rtc_write_trigger(rtc);
	}
	mt6685_rtc_clk_off(rtc);
	if (ret)
		return ret;

	for (i = 0; i < RTC_OFFSET_COUNT; i++) {
		ret = regmap_bulk_read(rtc->regmap,
				       rtc->addr_base + RTC_TC_SEC + i * 2,
				       &data[i], 2);
		if (ret)
			return ret;
	}

	tm->tm_sec  = le16_to_cpu(data[RTC_OFFSET_SEC])  & RTC_TC_SEC_MASK;
	tm->tm_min  = le16_to_cpu(data[RTC_OFFSET_MIN])  & RTC_TC_MIN_MASK;
	tm->tm_hour = le16_to_cpu(data[RTC_OFFSET_HOUR]) & RTC_TC_HOU_MASK;
	tm->tm_mday = le16_to_cpu(data[RTC_OFFSET_DOM])  & RTC_TC_DOM_MASK;
	tm->tm_mon  = le16_to_cpu(data[RTC_OFFSET_MTH])  & RTC_TC_MTH_MASK;
	tm->tm_year = le16_to_cpu(data[RTC_OFFSET_YEAR]) & RTC_TC_YEA_MASK;

	ret = mt6685_rtc_read16(rtc, RTC_TC_SEC, &sec2);
	if (ret)
		return ret;
	*sec_after = sec2 & RTC_TC_SEC_MASK;
	return 0;
}

static int mt6685_rtc_read_time(struct device *dev, struct rtc_time *tm)
{
	struct mt6685_rtc *rtc = dev_get_drvdata(dev);
	int sec_after = 0, ret, tries = 0;

	mutex_lock(&rtc->lock);
	do {
		ret = mt6685_rtc_read_once(rtc, tm, &sec_after);
		if (ret)
			break;
		if (++tries > 5)
			break;
	} while (sec_after < tm->tm_sec);
	mutex_unlock(&rtc->lock);

	if (ret)
		return ret;

	tm->tm_year += RTC_MIN_YEAR_OFFSET;
	if (tm->tm_mon > 0)
		tm->tm_mon--;
	return rtc_valid_tm(tm);
}

static int mt6685_rtc_set_time(struct device *dev, struct rtc_time *tm)
{
	struct mt6685_rtc *rtc = dev_get_drvdata(dev);
	__le16 data[RTC_OFFSET_COUNT] = { 0 };
	int year_hw, ret, i;

	year_hw = tm->tm_year - RTC_MIN_YEAR_OFFSET;
	if (year_hw < 0 || year_hw > RTC_TC_YEA_MASK)
		return -EINVAL;

	data[RTC_OFFSET_SEC]  = cpu_to_le16(tm->tm_sec);
	data[RTC_OFFSET_MIN]  = cpu_to_le16(tm->tm_min);
	data[RTC_OFFSET_HOUR] = cpu_to_le16(tm->tm_hour);
	data[RTC_OFFSET_DOM]  = cpu_to_le16(tm->tm_mday);
	data[RTC_OFFSET_DOW]  = cpu_to_le16(tm->tm_wday + 1);
	data[RTC_OFFSET_MTH]  = cpu_to_le16(tm->tm_mon + 1);
	data[RTC_OFFSET_YEAR] = cpu_to_le16(year_hw);

	mutex_lock(&rtc->lock);
	mt6685_rtc_clk_on(rtc);
	for (i = 0; i < RTC_OFFSET_COUNT; i++) {
		ret = regmap_bulk_write(rtc->regmap,
					rtc->addr_base + RTC_TC_SEC + i * 2,
					&data[i], 2);
		if (ret)
			goto out;
	}
	ret = mt6685_rtc_write_trigger(rtc);
out:
	mt6685_rtc_clk_off(rtc);
	mutex_unlock(&rtc->lock);
	return ret;
}

static const struct rtc_class_ops mt6685_rtc_ops = {
	.read_time = mt6685_rtc_read_time,
	.set_time  = mt6685_rtc_set_time,
};

static int mt6685_rtc_probe(struct platform_device *pdev)
{
	struct mt6685_rtc *rtc;
	u32 base = RTC_DEFAULT_BASE;

	rtc = devm_kzalloc(&pdev->dev, sizeof(*rtc), GFP_KERNEL);
	if (!rtc)
		return -ENOMEM;

	rtc->dev = &pdev->dev;
	mutex_init(&rtc->lock);

	rtc->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!rtc->regmap)
		return -ENODEV;

	of_property_read_u32(pdev->dev.of_node, "base", &base);
	rtc->addr_base = base;

	platform_set_drvdata(pdev, rtc);

	rtc->rtc_dev = devm_rtc_allocate_device(&pdev->dev);
	if (IS_ERR(rtc->rtc_dev))
		return PTR_ERR(rtc->rtc_dev);

	rtc->rtc_dev->ops = &mt6685_rtc_ops;
	rtc->rtc_dev->range_min = mktime64(RTC_MIN_YEAR, 1, 1, 0, 0, 0);
	rtc->rtc_dev->range_max = mktime64(RTC_MIN_YEAR + RTC_TC_YEA_MASK, 12, 31, 23, 59, 59);

	return devm_rtc_register_device(rtc->rtc_dev);
}

static const struct of_device_id mt6685_rtc_of_match[] = {
	{ .compatible = "mediatek,mt6685-rtc" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6685_rtc_of_match);

static struct platform_driver mt6685_rtc_driver = {
	.probe = mt6685_rtc_probe,
	.driver = {
		.name = "mt6685-rtc",
		.of_match_table = mt6685_rtc_of_match,
	},
};
module_platform_driver(mt6685_rtc_driver);

MODULE_DESCRIPTION("MediaTek MT6685 RTC driver");
MODULE_LICENSE("GPL");
