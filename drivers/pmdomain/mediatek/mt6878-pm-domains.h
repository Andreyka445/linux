/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __PMDOMAIN_MEDIATEK_MT6878_PM_DOMAINS_H
#define __PMDOMAIN_MEDIATEK_MT6878_PM_DOMAINS_H

#include <dt-bindings/power/mediatek,mt6878-power.h>

#include "mtk-pm-domains.h"

#define MT6878_PERI_PROT_AUDIO		BIT(6)
#define MT6878_PERI_PROT_SET		0x0c84
#define MT6878_PERI_PROT_CLR		0x0c88
#define MT6878_PERI_PROT_STA		0x0c8c

static enum scpsys_bus_prot_block scpsys_bus_prot_blocks_mt6878[] = {
	BUS_PROT_BLOCK_INFRA,
};

static const struct scpsys_domain_data
scpsys_domain_data_mt6878[MT6878_POWER_DOMAIN_NR] = {
	[MT6878_POWER_DOMAIN_AUDIO] = {
		.name = "audio",
		.sta_mask = GENMASK(31, 30),
		.ctl_offs = 0x0e18,
		.pwr_sta_offs = 0x0e18,
		.pwr_sta2nd_offs = 0x0e18,
		.sram_pdn_bits = BIT(8),
		.sram_pdn_ack_bits = BIT(12),
		.bp_cfg = {
			BUS_PROT_WR_IGN(INFRA, MT6878_PERI_PROT_AUDIO,
					MT6878_PERI_PROT_SET,
					MT6878_PERI_PROT_CLR,
					MT6878_PERI_PROT_STA),
		},
		.caps = MTK_SCPD_STATUS_IN_CTL,
	},
};

static const struct scpsys_soc_data mt6878_scpsys_data = {
	.domains_data = scpsys_domain_data_mt6878,
	.num_domains = ARRAY_SIZE(scpsys_domain_data_mt6878),
	.bus_prot_blocks = scpsys_bus_prot_blocks_mt6878,
	.num_bus_prot_blocks = ARRAY_SIZE(scpsys_bus_prot_blocks_mt6878),
};

#endif /* __PMDOMAIN_MEDIATEK_MT6878_PM_DOMAINS_H */
