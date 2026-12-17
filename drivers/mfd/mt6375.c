// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal MT6375 multi-bank I2C regmap and interrupt controller.
 */

#include <linux/bits.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_platform.h>
#include <linux/regmap.h>
#include <linux/slab.h>

#define MT6375_SLAVEID_TCPC	0x4e
#define MT6375_SLAVEID_PMU	0x34
#define MT6375_SLAVEID_BM	0x1a
#define MT6375_SLAVEID_HK1	0x4a
#define MT6375_SLAVEID_HK2	0x64
#define MT6375_SLAVEID_TM	0x3f

#define MT6375_VID		0x70
#define MT6375_REG_DEV_INFO	0x0100
#define MT6375_REG_CHG_IRQ0	0x01d0
#define MT6375_REG_PD_EVT	0x01df
#define MT6375_REG_CHG_MSK0	0x01f0
#define MT6375_IRQ_REGS		(MT6375_REG_PD_EVT - MT6375_REG_CHG_IRQ0 + 1)
#define MT6375_GM30_EVT		104
#define MT6375_REG_HK2_END	0x04ff
#define MT6375_BANK_TCPC_RT2	0xf2
#define MT6375_REG_RT2_START	0xf200
#define MT6375_REG_RT2_END	0xf2ff

enum mt6375_slave {
	MT6375_SLAVE_TCPC,
	MT6375_SLAVE_PMU,
	MT6375_SLAVE_BM,
	MT6375_SLAVE_HK1,
	MT6375_SLAVE_HK2,
	MT6375_SLAVE_TM,
	MT6375_SLAVE_MAX,
};

struct mt6375 {
	struct i2c_client *clients[MT6375_SLAVE_MAX];
	struct regmap *regmap;
	struct irq_domain *domain;
	struct irq_chip irq_chip;
	struct mutex irq_lock;
	int irq;
	u8 irq_masks[MT6375_IRQ_REGS];
};

static const u8 mt6375_slave_addr[MT6375_SLAVE_MAX] = {
	MT6375_SLAVEID_TCPC,
	MT6375_SLAVEID_PMU,
	MT6375_SLAVEID_BM,
	MT6375_SLAVEID_HK1,
	MT6375_SLAVEID_HK2,
	MT6375_SLAVEID_TM,
};

static struct i2c_client *mt6375_bank_client(struct mt6375 *mt6375, u8 bank)
{
	if (bank == MT6375_BANK_TCPC_RT2)
		return mt6375->clients[MT6375_SLAVE_TCPC];
	if (bank >= MT6375_SLAVE_MAX)
		return NULL;
	return mt6375->clients[bank];
}

static int mt6375_regmap_write(void *context, const void *data, size_t count)
{
	struct mt6375 *mt6375 = context;
	const u8 *buf = data;
	struct i2c_client *client;
	int ret;

	if (count < 3)
		return -EINVAL;

	client = mt6375_bank_client(mt6375, buf[0]);
	if (!client)
		return -EINVAL;

	if (buf[0] == MT6375_BANK_TCPC_RT2) {
		ret = i2c_master_send(client, buf + 1, count - 1);
		return ret < 0 ? ret : ret == count - 1 ? 0 : -EIO;
	}

	return i2c_smbus_write_i2c_block_data(client, buf[1], count - 2,
					       buf + 2);
}

static int mt6375_regmap_read(void *context, const void *reg_buf,
			      size_t reg_size, void *val_buf, size_t val_size)
{
	struct mt6375 *mt6375 = context;
	const u8 *reg = reg_buf;
	struct i2c_client *client;
	int ret;

	if (reg_size != 2)
		return -EINVAL;

	client = mt6375_bank_client(mt6375, reg[0]);
	if (!client)
		return -EINVAL;

	if (reg[0] == MT6375_BANK_TCPC_RT2) {
		u8 addr = reg[1];
		struct i2c_msg msgs[] = {
			{
				.addr = client->addr,
				.len = sizeof(addr),
				.buf = &addr,
			}, {
				.addr = client->addr,
				.flags = I2C_M_RD,
				.len = val_size,
				.buf = val_buf,
			},
		};

		ret = i2c_transfer(client->adapter, msgs, ARRAY_SIZE(msgs));
		return ret < 0 ? ret : ret == ARRAY_SIZE(msgs) ? 0 : -EIO;
	}

	ret = i2c_smbus_read_i2c_block_data(client, reg[1], val_size,
					     val_buf);
	return ret < 0 ? ret : ret == val_size ? 0 : -EIO;
}

static const struct regmap_bus mt6375_regmap_bus = {
	.write = mt6375_regmap_write,
	.read = mt6375_regmap_read,
};

static bool mt6375_accessible_reg(struct device *dev, unsigned int reg)
{
	return reg <= MT6375_REG_HK2_END ||
	       (reg >= MT6375_REG_RT2_START && reg <= MT6375_REG_RT2_END);
}

static const struct regmap_config mt6375_regmap_config = {
	.reg_bits = 16,
	.val_bits = 8,
	.reg_format_endian = REGMAP_ENDIAN_BIG,
	.max_register = MT6375_REG_RT2_END,
	.readable_reg = mt6375_accessible_reg,
	.writeable_reg = mt6375_accessible_reg,
};

static void mt6375_irq_bus_lock(struct irq_data *data)
{
	struct mt6375 *mt6375 = irq_data_get_irq_chip_data(data);

	mutex_lock(&mt6375->irq_lock);
}

static void mt6375_irq_bus_sync_unlock(struct irq_data *data)
{
	struct mt6375 *mt6375 = irq_data_get_irq_chip_data(data);
	unsigned int idx = data->hwirq / 8;
	int ret;

	ret = regmap_write(mt6375->regmap, MT6375_REG_CHG_MSK0 + idx,
			   mt6375->irq_masks[idx]);
	if (ret)
		pr_warn("mt6375: failed to sync irq mask %u: %d\n", idx, ret);

	mutex_unlock(&mt6375->irq_lock);
}

static void mt6375_irq_enable(struct irq_data *data)
{
	struct mt6375 *mt6375 = irq_data_get_irq_chip_data(data);

	mt6375->irq_masks[data->hwirq / 8] &= ~BIT(data->hwirq % 8);
}

static void mt6375_irq_disable(struct irq_data *data)
{
	struct mt6375 *mt6375 = irq_data_get_irq_chip_data(data);

	mt6375->irq_masks[data->hwirq / 8] |= BIT(data->hwirq % 8);
}

static int mt6375_irq_map(struct irq_domain *domain, unsigned int virq,
			  irq_hw_number_t hwirq)
{
	struct mt6375 *mt6375 = domain->host_data;

	irq_set_chip_data(virq, mt6375);
	if (hwirq == MT6375_GM30_EVT)
		irq_set_chip_and_handler(virq, &mt6375->irq_chip,
					 handle_simple_irq);
	else {
		irq_set_chip(virq, &mt6375->irq_chip);
		irq_set_nested_thread(virq, true);
	}
	irq_set_parent(virq, mt6375->irq);
	irq_set_noprobe(virq);

	return 0;
}

static const struct irq_domain_ops mt6375_irq_domain_ops = {
	.map = mt6375_irq_map,
	.xlate = irq_domain_xlate_onetwocell,
};

static irqreturn_t mt6375_irq_handler(int irq, void *data)
{
	struct mt6375 *mt6375 = data;
	unsigned int virq;

	virq = irq_find_mapping(mt6375->domain, MT6375_GM30_EVT);
	if (virq)
		generic_handle_irq(virq);

	return IRQ_WAKE_THREAD;
}

static irqreturn_t mt6375_irq_thread(int irq, void *data)
{
	struct mt6375 *mt6375 = data;
	u8 events[MT6375_IRQ_REGS];
	bool handled = false;
	unsigned int i;
	int bit;
	int ret;

	ret = regmap_bulk_read(mt6375->regmap, MT6375_REG_CHG_IRQ0, events,
			       MT6375_IRQ_REGS);
	if (ret)
		return IRQ_HANDLED;

	for (i = 0; i < MT6375_IRQ_REGS; i++)
		events[i] &= ~mt6375->irq_masks[i];

	ret = regmap_bulk_write(mt6375->regmap, MT6375_REG_CHG_IRQ0, events,
				MT6375_IRQ_REGS);
	if (ret)
		pr_warn("mt6375: failed to ack irq status: %d\n", ret);

	for (i = 0; i < MT6375_IRQ_REGS; i++) {
		if (!events[i] || i == MT6375_GM30_EVT / 8)
			continue;

		for (bit = 0; bit < 8; bit++) {
			unsigned int virq = irq_find_mapping(mt6375->domain,
							     i * 8 + bit);

			if (!(events[i] & BIT(bit)))
				continue;

			if (virq) {
				handle_nested_irq(virq);
				handled = true;
			}
		}
	}

	return handled ? IRQ_HANDLED : IRQ_NONE;
}

static void mt6375_irq_domain_remove(void *data)
{
	irq_domain_remove(data);
}

static int mt6375_add_irq_chip(struct i2c_client *client, struct mt6375 *mt6375)
{
	int ret;

	if (client->irq <= 0)
		return dev_err_probe(&client->dev, -EINVAL,
				     "missing parent irq\n");
	mt6375->irq = client->irq;

	memset(mt6375->irq_masks, 0xff, sizeof(mt6375->irq_masks));

	ret = regmap_bulk_write(mt6375->regmap, MT6375_REG_CHG_MSK0,
				mt6375->irq_masks, MT6375_IRQ_REGS);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "failed to mask interrupts\n");

	ret = regmap_bulk_write(mt6375->regmap, MT6375_REG_CHG_IRQ0,
				mt6375->irq_masks, MT6375_IRQ_REGS);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "failed to clear interrupts\n");

	mt6375->irq_chip.name = dev_name(&client->dev);
	mt6375->irq_chip.irq_bus_lock = mt6375_irq_bus_lock;
	mt6375->irq_chip.irq_bus_sync_unlock = mt6375_irq_bus_sync_unlock;
	mt6375->irq_chip.irq_enable = mt6375_irq_enable;
	mt6375->irq_chip.irq_disable = mt6375_irq_disable;
	mt6375->irq_chip.flags = IRQCHIP_SKIP_SET_WAKE;

	mt6375->domain = irq_domain_create_linear(of_fwnode_handle(client->dev.of_node),
					       MT6375_IRQ_REGS * 8,
					       &mt6375_irq_domain_ops,
					       mt6375);
	if (!mt6375->domain)
		return -ENOMEM;

	ret = devm_add_action_or_reset(&client->dev, mt6375_irq_domain_remove,
				       mt6375->domain);
	if (ret)
		return ret;

	return devm_request_threaded_irq(&client->dev, client->irq,
					 mt6375_irq_handler,
					 mt6375_irq_thread, IRQF_ONESHOT,
					 dev_name(&client->dev), mt6375);
}

static int mt6375_probe(struct i2c_client *client)
{
	struct mt6375 *mt6375;
	unsigned int id;
	unsigned int i;
	int ret;

	mt6375 = devm_kzalloc(&client->dev, sizeof(*mt6375), GFP_KERNEL);
	if (!mt6375)
		return -ENOMEM;
	mutex_init(&mt6375->irq_lock);

	for (i = 0; i < MT6375_SLAVE_MAX; i++) {
		if (i == MT6375_SLAVE_PMU) {
			mt6375->clients[i] = client;
			continue;
		}

		mt6375->clients[i] =
			devm_i2c_new_dummy_device(&client->dev, client->adapter,
						  mt6375_slave_addr[i]);
		if (IS_ERR(mt6375->clients[i]))
			return dev_err_probe(&client->dev,
					     PTR_ERR(mt6375->clients[i]),
					     "failed to claim bank 0x%02x\n",
					     mt6375_slave_addr[i]);
	}

	mt6375->regmap = devm_regmap_init(&client->dev, &mt6375_regmap_bus,
					  mt6375, &mt6375_regmap_config);
	if (IS_ERR(mt6375->regmap))
		return PTR_ERR(mt6375->regmap);

	ret = regmap_read(mt6375->regmap, MT6375_REG_DEV_INFO, &id);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "failed to read device ID\n");
	if ((id & 0xf0) != MT6375_VID)
		return dev_err_probe(&client->dev, -ENODEV,
				     "unexpected device ID 0x%02x\n", id);

	i2c_set_clientdata(client, mt6375);
	ret = mt6375_add_irq_chip(client, mt6375);
	if (ret)
		return ret;

	dev_info(&client->dev, "MT6375 revision %u initialized\n", id & 0x0f);

	return devm_of_platform_populate(&client->dev);
}

static const struct of_device_id mt6375_of_match[] = {
	{ .compatible = "mediatek,mt6375" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6375_of_match);

static struct i2c_driver mt6375_driver = {
	.probe = mt6375_probe,
	.driver = {
		.name = "mt6375",
		.of_match_table = mt6375_of_match,
	},
};
module_i2c_driver(mt6375_driver);

MODULE_DESCRIPTION("MediaTek MT6375 telemetry-only PMIC core");
MODULE_LICENSE("GPL");
