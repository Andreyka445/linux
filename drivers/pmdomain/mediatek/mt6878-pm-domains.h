/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __PMDOMAIN_MEDIATEK_MT6878_PM_DOMAINS_H
#define __PMDOMAIN_MEDIATEK_MT6878_PM_DOMAINS_H

#include <dt-bindings/power/mediatek,mt6878-power.h>

#include "mtk-pm-domains.h"

#define MT6878_PERI_PROT_AUDIO		BIT(6)
#define MT6878_MD_PROT_MFG0		BIT(4)
#define MT6878_INFRA_PROT_MFG0		BIT(9)
#define MT6878_PERI_PROT_SET		0x0c84
#define MT6878_PERI_PROT_CLR		0x0c88
#define MT6878_PERI_PROT_STA		0x0c8c
#define MT6878_MD_PROT_SET		0x0ca4
#define MT6878_MD_PROT_CLR		0x0ca8
#define MT6878_MD_PROT_STA		0x0cac
#define MT6878_INFRA_PROT_0_MD		BIT(11)
#define MT6878_INFRA_PROT_1_MD		BIT(9)
#define MT6878_INFRA_PROT_SET		0x0c44
#define MT6878_INFRA_PROT_CLR		0x0c48
#define MT6878_INFRA_PROT_STA		0x0c4c
#define MT6878_INFRA_PROT_1_SET		0x0c54
#define MT6878_INFRA_PROT_1_CLR		0x0c58
#define MT6878_INFRA_PROT_1_STA		0x0c5c
#define MT6878_NEMICFG_PROT_MD		(BIT(6) | BIT(7))
#define MT6878_NEMICFG_PROT_SET		0x0084
#define MT6878_NEMICFG_PROT_CLR		0x0088
#define MT6878_NEMICFG_PROT_STA		0x008c
#define MT6878_MMSYS_PROT_DISP		(BIT(0) | BIT(1) | BIT(18))
#define MT6878_MMSYS_PROT_SET		0x0c14
#define MT6878_MMSYS_PROT_CLR		0x0c18
#define MT6878_MMSYS_PROT_STA		0x0c1c
#define MT6878_MMSYS_PROT_1_SET		0x0c24
#define MT6878_MMSYS_PROT_1_CLR		0x0c28
#define MT6878_MMSYS_PROT_1_STA		0x0c2c
#define MT6878_MMSYS_PROT_CAM_MAIN	(BIT(29) | BIT(30))
#define MT6878_MMSYS_PROT_CAM_VCORE_0	BIT(31)
#define MT6878_MMSYS_PROT_CAM_VCORE_1	(BIT(9) | BIT(10))

static enum scpsys_bus_prot_block scpsys_bus_prot_blocks_mt6878[] = {
	BUS_PROT_BLOCK_INFRA,
	BUS_PROT_BLOCK_NEMICFG,
};

static const struct scpsys_domain_data
scpsys_domain_data_mt6878[MT6878_POWER_DOMAIN_NR] = {
	[MT6878_POWER_DOMAIN_MD] = {
		.name = "md",
		.sta_mask = BIT(30),
		.ctl_offs = 0x0e00,
		.pwr_sta_offs = 0x0e00,
		.pwr_sta2nd_offs = 0x0e00,
		.ext_buck_iso_offs = 0x0f24,
		.ext_buck_iso_mask = GENMASK(1, 0),
		.bp_cfg = {
			BUS_PROT_WR(INFRA, MT6878_INFRA_PROT_1_MD,
				    MT6878_INFRA_PROT_1_SET,
				    MT6878_INFRA_PROT_1_CLR,
				    MT6878_INFRA_PROT_1_STA),
			BUS_PROT_WR(INFRA, MT6878_INFRA_PROT_0_MD,
				    MT6878_INFRA_PROT_SET,
				    MT6878_INFRA_PROT_CLR,
				    MT6878_INFRA_PROT_STA),
			BUS_PROT_WR(NEMICFG, MT6878_NEMICFG_PROT_MD,
				    MT6878_NEMICFG_PROT_SET,
				    MT6878_NEMICFG_PROT_CLR,
				    MT6878_NEMICFG_PROT_STA),
		},
		.caps = MTK_SCPD_MODEM_PWRSEQ | MTK_SCPD_SKIP_RESET_B |
			MTK_SCPD_EXT_BUCK_ISO | MTK_SCPD_KEEP_DEFAULT_OFF |
			MTK_SCPD_STATUS_IN_CTL,
	},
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
	[MT6878_POWER_DOMAIN_MFG0_SHUTDOWN] = {
		.name = "mfg0-shutdown",
		.sta_mask = GENMASK(31, 30),
		.ctl_offs = 0x0eb4,
		.pwr_sta_offs = 0x0eb4,
		.pwr_sta2nd_offs = 0x0eb4,
		.sram_pdn_bits = BIT(8),
		.sram_pdn_ack_bits = BIT(12),
		.bp_cfg = {
			BUS_PROT_WR_IGN(INFRA, MT6878_MD_PROT_MFG0,
					MT6878_MD_PROT_SET,
					MT6878_MD_PROT_CLR,
					MT6878_MD_PROT_STA),
			BUS_PROT_WR_IGN(INFRA, MT6878_INFRA_PROT_MFG0,
					MT6878_INFRA_PROT_SET,
					MT6878_INFRA_PROT_CLR,
					MT6878_INFRA_PROT_STA),
		},
		.caps = MTK_SCPD_KEEP_DEFAULT_OFF | MTK_SCPD_SRAM_ISO |
			MTK_SCPD_STATUS_IN_CTL,
	},
	[MT6878_POWER_DOMAIN_MM_INFRA] = {
		.name = "mm-infra",
		.hwv_done_offs = 0x141c,
		.hwv_set_offs = 0x0198,
		.hwv_clr_offs = 0x019c,
		.hwv_en_offs = 0x1410,
		.hwv_set_sta_offs = 0x146c,
		.hwv_clr_sta_offs = 0x1470,
		.hwv_shift = 0,
		.caps = MTK_SCPD_HWV_OPS | MTK_SCPD_INFRA_REQ_OPT,
	},
	[MT6878_POWER_DOMAIN_DISP] = {
		.name = "disp",
		.sta_mask = GENMASK(31, 30),
		.ctl_offs = 0x0e70,
		.pwr_sta_offs = 0x0e70,
		.pwr_sta2nd_offs = 0x0e70,
		.sram_pdn_bits = BIT(8),
		.sram_pdn_ack_bits = BIT(12),
		.bp_cfg = {
			BUS_PROT_WR_IGN(INFRA, MT6878_MMSYS_PROT_DISP,
					MT6878_MMSYS_PROT_SET,
					MT6878_MMSYS_PROT_CLR,
					MT6878_MMSYS_PROT_STA),
		},
		.caps = MTK_SCPD_STATUS_IN_CTL | MTK_SCPD_ALWAYS_ON,
	},
	[MT6878_POWER_DOMAIN_CSI_RX] = {
		.name = "csi-rx",
		.sta_mask = GENMASK(31, 30),
		.ctl_offs = 0x0e9c,
		.pwr_sta_offs = 0x0e9c,
		.pwr_sta2nd_offs = 0x0e9c,
		.caps = MTK_SCPD_STATUS_IN_CTL,
	},
	[MT6878_POWER_DOMAIN_CAM_VCORE] = {
		.name = "cam-vcore",
		.sta_mask = GENMASK(31, 30),
		.ctl_offs = 0x0e5c,
		.pwr_sta_offs = 0x0e5c,
		.pwr_sta2nd_offs = 0x0e5c,
		.bp_cfg = {
			BUS_PROT_WR_IGN(INFRA, MT6878_MMSYS_PROT_CAM_VCORE_0,
					MT6878_MMSYS_PROT_SET,
					MT6878_MMSYS_PROT_CLR,
					MT6878_MMSYS_PROT_STA),
			BUS_PROT_WR_IGN(INFRA, MT6878_MMSYS_PROT_CAM_VCORE_1,
					MT6878_MMSYS_PROT_1_SET,
					MT6878_MMSYS_PROT_1_CLR,
					MT6878_MMSYS_PROT_1_STA),
		},
		.caps = MTK_SCPD_STATUS_IN_CTL | MTK_SCPD_ALWAYS_ON,
	},
	[MT6878_POWER_DOMAIN_CAM_MAIN] = {
		.name = "cam-main",
		.sta_mask = GENMASK(31, 30),
		.ctl_offs = 0x0e48,
		.pwr_sta_offs = 0x0e48,
		.pwr_sta2nd_offs = 0x0e48,
		.sram_pdn_bits = BIT(8),
		.sram_pdn_ack_bits = BIT(12),
		.bp_cfg = {
			BUS_PROT_WR_IGN(INFRA, MT6878_MMSYS_PROT_CAM_MAIN,
					MT6878_MMSYS_PROT_SET,
					MT6878_MMSYS_PROT_CLR,
					MT6878_MMSYS_PROT_STA),
		},
		.caps = MTK_SCPD_STATUS_IN_CTL | MTK_SCPD_ALWAYS_ON,
	},
};

static const struct scpsys_soc_data mt6878_scpsys_data = {
	.domains_data = scpsys_domain_data_mt6878,
	.num_domains = ARRAY_SIZE(scpsys_domain_data_mt6878),
	.bus_prot_blocks = scpsys_bus_prot_blocks_mt6878,
	.num_bus_prot_blocks = ARRAY_SIZE(scpsys_bus_prot_blocks_mt6878),
};

#endif /* __PMDOMAIN_MEDIATEK_MT6878_PM_DOMAINS_H */
