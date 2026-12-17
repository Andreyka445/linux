// SPDX-License-Identifier: GPL-2.0-only
#include <linux/completion.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/mailbox_client.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>

#define GPUEB_GPR_PA		0x13c3fd1cULL
#define GPUEB_GPR_SIZE		0x64
#define GPUEB_GPR13_OFF		0x34

#define GPUEB_SHARED_PA		0x7fe70000ULL
#define GPUEB_SHARED_SIZE	0x4000
#define GPUEB_POWER_COUNT_OFF	0x1c
#define GPUEB_POWER_CTL_OFF	0xc4

#define GPUEB_WORDS		8

struct galaxian_gpueb_pd {
	struct device *dev;
	struct generic_pm_domain genpd;
	struct mbox_client client;
	struct mbox_chan *chan;
	struct completion rx_done;
	struct mutex lock;
	void __iomem *gpr;
	void __iomem *shared;
	u32 magic;
	u32 rx[GPUEB_WORDS];
	bool powered;
};

static void gpueb_rx_cb(struct mbox_client *cl, void *mssg)
{
	struct galaxian_gpueb_pd *gp =
		container_of(cl, struct galaxian_gpueb_pd, client);
	if (mssg)
		memcpy(gp->rx, mssg, sizeof(gp->rx));
	complete(&gp->rx_done);
}

static int gpueb_xfer_locked(struct galaxian_gpueb_pd *gp, const u32 *tx,
			     const char *tag)
{
	int ret;

	reinit_completion(&gp->rx_done);
	memset(gp->rx, 0, sizeof(gp->rx));
	ret = mbox_send_message(gp->chan, (void *)tx);
	if (ret < 0) {
		dev_err(gp->dev, "%s: mbox_send_message failed: %d\n", tag, ret);
		return ret;
	}
	if (!wait_for_completion_timeout(&gp->rx_done, msecs_to_jiffies(3000))) {
		dev_err(gp->dev, "%s: RX timeout\n", tag);
		return -ETIMEDOUT;
	}
	dev_info(gp->dev, "%s reply: %08x %08x %08x %08x %08x\n",
		 tag, gp->rx[0], gp->rx[1], gp->rx[2], gp->rx[3], gp->rx[4]);
	return 0;
}

static int gpueb_pd_set(struct generic_pm_domain *domain, bool on)
{
	struct galaxian_gpueb_pd *gp =
		container_of(domain, struct galaxian_gpueb_pd, genpd);
	u32 tx[GPUEB_WORDS] = {};
	int ret = 0;

	mutex_lock(&gp->lock);
	if (gp->powered == on)
		goto out;

	tx[0] = gp->magic;
	tx[1] = 6; /* POWER_CONTROL */
	tx[4] = on ? 1 : 0;
	ret = gpueb_xfer_locked(gp, tx, on ? "POWER_CONTROL(1)" : "POWER_CONTROL(0)");
	if (!ret)
		gp->powered = on;
out:
	mutex_unlock(&gp->lock);
	return ret;
}

static int gpueb_pd_power_on(struct generic_pm_domain *domain)
{
	return gpueb_pd_set(domain, true);
}

static int gpueb_pd_power_off(struct generic_pm_domain *domain)
{
	return gpueb_pd_set(domain, false);
}

static int gpueb_probe_drv(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct galaxian_gpueb_pd *gp;
	u32 tx[GPUEB_WORDS] = {};
	u32 gpr13, pctl;
	int ret;

	gp = devm_kzalloc(dev, sizeof(*gp), GFP_KERNEL);
	if (!gp)
		return -ENOMEM;

	gp->dev = dev;
	mutex_init(&gp->lock);
	init_completion(&gp->rx_done);
	gp->client.dev = dev;
	gp->client.rx_callback = gpueb_rx_cb;
	gp->client.tx_block = true;
	gp->client.tx_tout = 2000;

	gp->gpr = devm_ioremap(dev, GPUEB_GPR_PA, GPUEB_GPR_SIZE);
	gp->shared = devm_ioremap_wc(dev, GPUEB_SHARED_PA, GPUEB_SHARED_SIZE);
	if (!gp->gpr || !gp->shared)
		return -ENOMEM;

	gp->chan = mbox_request_channel_byname(&gp->client, "gpufreq");
	if (IS_ERR(gp->chan))
		return dev_err_probe(dev, PTR_ERR(gp->chan),
				     "mbox_request_channel_byname failed\n");

	gpr13 = readl(gp->gpr + GPUEB_GPR13_OFF);
	if (!gpr13) {
		dev_err(dev, "GPUEB GPR13=0 (handshake not armed)\n");
		mbox_free_channel(gp->chan);
		return -ENODEV;
	}
	gp->magic = gpr13;

	memset_io(gp->shared, 0, GPUEB_SHARED_SIZE);
	wmb();
	writel(0, gp->gpr + GPUEB_GPR13_OFF);
	wmb();

	tx[0] = gp->magic;
	tx[4] = lower_32_bits(GPUEB_SHARED_PA);
	tx[5] = upper_32_bits(GPUEB_SHARED_PA);
	tx[6] = GPUEB_SHARED_SIZE;
	ret = gpueb_xfer_locked(gp, tx, "INIT_SHARED_MEM");
	if (ret) {
		mbox_free_channel(gp->chan);
		return ret;
	}

	pctl = readl(gp->shared + GPUEB_POWER_CTL_OFF);
	dev_info(dev, "GPUEB ready: magic=0x%08x power_control=0x%08x\n",
		 gp->magic, pctl);
	if (!pctl) {
		mbox_free_channel(gp->chan);
		return -EACCES;
	}

	gp->genpd.name = "gpueb-mfg";
	gp->genpd.power_on = gpueb_pd_power_on;
	gp->genpd.power_off = gpueb_pd_power_off;
	ret = pm_genpd_init(&gp->genpd, NULL, true);
	if (ret) {
		mbox_free_channel(gp->chan);
		return ret;
	}

	ret = of_genpd_add_provider_simple(dev->of_node, &gp->genpd);
	if (ret) {
		pm_genpd_remove(&gp->genpd);
		mbox_free_channel(gp->chan);
		return ret;
	}

	platform_set_drvdata(pdev, gp);
	return 0;
}

static const struct of_device_id gpueb_probe_of_ids[] = {
	{ .compatible = "nothing,galaxian-gpueb-probe" },
	{ }
};
MODULE_DEVICE_TABLE(of, gpueb_probe_of_ids);

static struct platform_driver gpueb_probe_driver = {
	.probe = gpueb_probe_drv,
	.driver = {
		.name = "galaxian-gpueb-probe",
		.of_match_table = gpueb_probe_of_ids,
	},
};
builtin_platform_driver(gpueb_probe_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Galaxian GPUEB genpd power-domain provider");
