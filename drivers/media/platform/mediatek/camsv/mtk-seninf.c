// SPDX-License-Identifier: GPL-2.0-only
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_graph.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <media/media-entity.h>
#include <media/v4l2-async.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-subdev.h>

#include "mtk-seninf-regs.h"

static bool port3_b = true;
module_param(port3_b, bool, 0644);
static bool port3_nonsplit = true;
module_param(port3_nonsplit, bool, 0644);
static int tg_idx = 8;
module_param(tg_idx, int, 0644);

#define SENINF_TOP_RESET		0x0000
#define SENINF_MUX_CTRL_0		0x0d00
#define SENINF_MUX_CTRL_1		0x0d04
#define SENINF_MUX_OPT			0x0d08

#define SENINF_TESTMDL_CTRL		0x0220
#define SENINF_TM_CTL			0x0f08
#define SENINF_TM_SIZE			0x0f0c
#define SENINF_TM_CLK			0x0f10
#define SENINF_TM_DUM			0x0f18

#define SENINF_CAM_MUX_BASE		0x17000
#define SENINF_CAM_MUX_RESET		0x17f00

#define SENINF_NUM_PORTS		4
#define SENINF_CK_HZ			312000000ULL

enum {
	SENINF_PAD_SINK0 = 0,
	SENINF_PAD_SINK1,
	SENINF_PAD_SINK2,
	SENINF_PAD_SINK3,
	SENINF_PAD_SRC,
	SENINF_PAD_NUM,
};

struct mtk_seninf_port {
	u32 port_id;
	struct v4l2_subdev *sd;
	u32 num_data_lanes;
	bool is_cphy;
	u64 link_freq;
	bool bound;
};

struct mtk_seninf_async_conn {
	struct v4l2_async_connection asc;
	u32 port_id;
};

struct mtk_seninf {
	struct device *dev;
	void __iomem *base;
	void __iomem *ana_rx;
	struct clk_bulk_data *clks;
	int num_clks;
	struct dev_pm_domain_list *pd_list;

	struct v4l2_subdev sd;
	struct media_pad pads[SENINF_PAD_NUM];
	struct v4l2_mbus_framefmt fmt;
	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_async_notifier notifier;
	struct mtk_seninf_port ports[SENINF_NUM_PORTS];
	u32 active_port;
	int test_pattern;
	u32 seninf_idx;
	u32 mux_idx;
	u32 mux_vr;
	u32 tg_idx;
	bool streaming_csi;
};

static inline struct mtk_seninf *sd_to_seninf(struct v4l2_subdev *sd)
{
	return container_of(sd, struct mtk_seninf, sd);
}

static struct mtk_seninf_port *mtk_seninf_get_active_port(struct mtk_seninf *priv)
{
	struct media_pad *remote;
	u32 i;

	for (i = 0; i < SENINF_NUM_PORTS; i++) {
		remote = media_pad_remote_pad_first(&priv->pads[i]);
		if (remote && priv->ports[i].bound && priv->ports[i].sd) {
			priv->active_port = i;
			return &priv->ports[i];
		}
	}

	if (priv->active_port < SENINF_NUM_PORTS &&
	    priv->ports[priv->active_port].bound &&
	    priv->ports[priv->active_port].sd)
		return &priv->ports[priv->active_port];

	return NULL;
}

static void mtk_seninf_start_testmdl(struct mtk_seninf *priv, u32 width, u32 height)
{
	void __iomem *seninf = priv->base;
	void __iomem *s_base = seninf + priv->seninf_idx * 0x1000;
	void __iomem *m_base = seninf + priv->mux_idx * 0x1000;
	void __iomem *cammux = seninf + SENINF_CAM_MUX_BASE + priv->tg_idx * 0x40;
	const u32 pixmode_lg2 = 3;
	const u16 dummy_pxl = 0x80, h_margin = 0x100;
	const u8 clk_div_cnt = 15;
	const u16 dum_vsync = 0x100;
	u32 v;

	writel(0x3, seninf + SENINF_CAM_MUX_RESET);
	udelay(5);
	writel(0x0, seninf + SENINF_CAM_MUX_RESET);

	writel(0x4, m_base + SENINF_MUX_CTRL_0);
	udelay(5);
	writel(0x0, m_base + SENINF_MUX_CTRL_0);

	writel(0x1, seninf + SENINF_TOP_RESET);
	udelay(5);
	writel(0x0, seninf + SENINF_TOP_RESET);

	writel(((height + h_margin) << 16) | width, s_base + SENINF_TM_SIZE);
	writel(clk_div_cnt, s_base + SENINF_TM_CLK);
	writel((dum_vsync << 16) | dummy_pxl, s_base + SENINF_TM_DUM);
	writel((0xa0a << 12) | (0 << 4) | 0x1, s_base + SENINF_TM_CTL);
	writel(0x1, s_base + SENINF_TESTMDL_CTRL);
	writel(0x1, s_base + 0x0200);

	{
		void __iomem *top_mux = seninf + (priv->mux_idx < 4 ?
			SENINF_TOP_MUX_CTRL_0 : SENINF_TOP_MUX_CTRL_1);
		u32 shift = (priv->mux_idx & 0x3) * 8;

		v = readl(top_mux);
		v &= ~(0x1fU << shift);
		v |= (priv->seninf_idx & 0x1fU) << shift;
		writel(v, top_mux);
	}

	writel((0x1f << 16) | (pixmode_lg2 << 8) | 0x1, m_base + SENINF_MUX_CTRL_1);
	writel(0x1, m_base + SENINF_MUX_CTRL_0);
	writel(0x1 << 3, m_base + SENINF_MUX_OPT);

	{
		void __iomem *cammux_gcsr = seninf + SENINF_CAM_MUX_RESET;
		int i;

		for (i = 0; i < 2; i++) {
			SENINF_BITS(cammux_gcsr, SENINF_CAM_MUX_GCSR_DYN_CTRL,
				    RG_SENINF_CAM_MUX_GCSR_DYN_PAGE_SEL, i == 0 ? 1 : 0);
			v = readl(cammux + 0x04);
			v &= ~(0x7U << 24);
			writel(v, cammux + 0x04);

			v = readl(cammux + 0x20);
			v &= ~0xffU;
			v |= BIT(7) | 0;
			writel(v, cammux + 0x20);

			v = readl(cammux + 0x24);
			v &= ~0xffU;
			v |= BIT(7) | 0;
			writel(v, cammux + 0x24);

			SENINF_BITS(cammux, SENINF_CAM_MUX_PCSR_OPT, RG_SENINF_CAM_MUX_PCSR_VC_SEL_EN, 0);
			SENINF_BITS(cammux, SENINF_CAM_MUX_PCSR_OPT, RG_SENINF_CAM_MUX_PCSR_DT_SEL_EN, 0);

			v = readl(cammux + 0x00);
			v &= 0xffff7800U;
			v |= priv->mux_vr | (pixmode_lg2 << 8) | 0x80 | 0x8000;
			writel(v, cammux + 0x00);
		}
	}
}

static void csirx_phy_a_power(void __iomem *ana, bool en)
{
	SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_L0_T0AB_EQ_OS_CAL_EN, 0);
	SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_L1_T1AB_EQ_OS_CAL_EN, 0);
	SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_L2_T1BC_EQ_OS_CAL_EN, 0);
	SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_XX_T0BC_EQ_OS_CAL_EN, 0);
	SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_XX_T0CA_EQ_OS_CAL_EN, 0);
	SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_XX_T1CA_EQ_OS_CAL_EN, 0);
	SENINF_BITS(ana, CDPHY_RX_ANA_0, RG_CSI0_BG_LPF_EN, 0);
	SENINF_BITS(ana, CDPHY_RX_ANA_0, RG_CSI0_BG_CORE_EN, 0);
	udelay(200);

	if (en) {
		SENINF_BITS(ana, CDPHY_RX_ANA_0, RG_CSI0_BG_CORE_EN, 1);
		udelay(30);
		SENINF_BITS(ana, CDPHY_RX_ANA_0, RG_CSI0_BG_LPF_EN, 1);
		udelay(1);
		SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_L0_T0AB_EQ_OS_CAL_EN, 1);
		SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_L1_T1AB_EQ_OS_CAL_EN, 1);
		SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_L2_T1BC_EQ_OS_CAL_EN, 1);
		SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_XX_T0BC_EQ_OS_CAL_EN, 1);
		SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_XX_T0CA_EQ_OS_CAL_EN, 1);
		SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_XX_T1CA_EQ_OS_CAL_EN, 1);
		udelay(1);
	}
}

static void csirx_phy_a_init(void __iomem *ana)
{
	SENINF_BITS(ana, CDPHY_RX_ANA_1, RG_CSI0_BG_LPRX_VTL_SEL, 0x4);
	SENINF_BITS(ana, CDPHY_RX_ANA_1, RG_CSI0_BG_LPRX_VTH_SEL, 0x4);
	SENINF_BITS(ana, CDPHY_RX_ANA_2, RG_CSI0_BG_ALP_RX_VTL_SEL, 0x4);
	SENINF_BITS(ana, CDPHY_RX_ANA_2, RG_CSI0_BG_ALP_RX_VTH_SEL, 0x4);
	SENINF_BITS(ana, CDPHY_RX_ANA_1, RG_CSI0_BG_VREF_SEL, 0x8);
	SENINF_BITS(ana, CDPHY_RX_ANA_1, RG_CSI0_CDPHY_EQ_DES_VREF_SEL, 0x2);
	SENINF_BITS(ana, CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_BW, 0x1);
	SENINF_BITS(ana, CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_IS, 0x1);
	SENINF_BITS(ana, CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_DG0_EN, 0x0);
	SENINF_BITS(ana, CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_SR0, 0x0);

	SENINF_BITS(ana, CDPHY_RX_ANA_2, RG_CSI0_L0P_T0A_HSRT_CODE, 0x10);
	SENINF_BITS(ana, CDPHY_RX_ANA_2, RG_CSI0_L0N_T0B_HSRT_CODE, 0x10);
	SENINF_BITS(ana, CDPHY_RX_ANA_3, RG_CSI0_L1P_T0C_HSRT_CODE, 0x10);
	SENINF_BITS(ana, CDPHY_RX_ANA_3, RG_CSI0_L1N_T1A_HSRT_CODE, 0x10);
	SENINF_BITS(ana, CDPHY_RX_ANA_4, RG_CSI0_L2P_T1B_HSRT_CODE, 0x10);
	SENINF_BITS(ana, CDPHY_RX_ANA_4, RG_CSI0_L2N_T1C_HSRT_CODE, 0x10);

	SENINF_BITS(ana, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T0_CDR_FIRST_EDGE_EN, 0x0);
	SENINF_BITS(ana, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T1_CDR_FIRST_EDGE_EN, 0x0);
	SENINF_BITS(ana, CDPHY_RX_ANA_2, RG_CSI0_CPHY_T0_CDR_SELF_CAL_EN, 0x0);
	SENINF_BITS(ana, CDPHY_RX_ANA_2, RG_CSI0_CPHY_T1_CDR_SELF_CAL_EN, 0x0);
	SENINF_BITS(ana, CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_CK_DELAY, 0x4);
	SENINF_BITS(ana, CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_CK_DELAY, 0x4);
	SENINF_BITS(ana, CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_AB_WIDTH, 0xA);
	SENINF_BITS(ana, CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_BC_WIDTH, 0xA);
	SENINF_BITS(ana, CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_CA_WIDTH, 0xA);
	SENINF_BITS(ana, CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_AB_WIDTH, 0xA);
	SENINF_BITS(ana, CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_BC_WIDTH, 0xA);
	SENINF_BITS(ana, CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_CA_WIDTH, 0xA);
	SENINF_BITS(ana, CDPHY_RX_ANA_5, RG_CSI0_ULPS_IGNORE_EN, 0x1);
	SENINF_BITS(ana, CDPHY_RX_ANA_14, RG_CSI0_LDO_LP_EN, 0x1);
	SENINF_BITS(ana, CDPHY_RX_ANA_8, RG_CSI0_RESERVE, 0x1 << 8);
}

static void csirx_mac_csi_fixed_init(void __iomem *mac_csi)
{
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_OPT, RG_CSI2_ECC_EN, 1);
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_OPT, RG_CSI2_B2P_EN, 1);
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_OPT, RG_CSI2_IMG_PACKET_EN, 1);
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_OPT, RG_CSI2_SPEC_V2P0_SEL, 1);
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_OPT, RG_CSI2_MULTI_FRAME_VLD_EN, 1);
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL, RG_CSI2_RESYNC_CYCLE_CNT_OPT, 1);
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL, RG_CSI2_RESYNC_CYCLE_CNT, 0x1f);
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL2, RG_CSI2_DESKEW_BYPASS, 0);
	SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_RESYNC_MERGE_CTRL2, RG_CSI2_SYNC_INIT_DESKEW_EN, 0);
}

static int mtk_seninf_start_csi(struct mtk_seninf *priv, struct mtk_seninf_port *port)
{
	void __iomem *seninf = priv->base;
	void __iomem *ana_a = priv->ana_rx + port->port_id * 0x8000;
	void __iomem *ana_b = ana_a + 0x1000;
	void __iomem *dphy = ana_a + 0x2000;
	void __iomem *cphy = ana_a + 0x3000;
	void __iomem *mac_top = ana_a + 0x4000;
	void __iomem *mac_csi_a = ana_a + 0x5000;
	void __iomem *mac_csi_b = ana_a + 0x6000;
	u32 seninf_idx = port->port_id * 2 + ((port->port_id == 3 && port3_b && !port3_nonsplit) ? 1 : 0);
	void __iomem *s_ctrl = seninf + 0x0200 + seninf_idx * 0x1000;
	void __iomem *s_csi2 = seninf + 0x0a00 + seninf_idx * 0x1000;
	void __iomem *m_base = seninf + priv->mux_idx * 0x1000;
	void __iomem *cammux = seninf + SENINF_CAM_MUX_BASE + priv->tg_idx * 0x40;
	void __iomem *cammux_gcsr = seninf + SENINF_CAM_MUX_RESET;
	u64 settle_ns = port->is_cphy ? 70ULL : 100ULL;
	u32 settle_dt = (u32)(DIV_ROUND_UP(settle_ns * SENINF_CK_HZ, 1000000000ULL) - 6);
	u64 data_rate;
	u32 lanes = port->num_data_lanes ? port->num_data_lanes : 4;
	u32 v;
	int i, ret;

	if (!priv->ana_rx)
		return -ENODEV;

	/* Reset cammux, mux, seninf csi2, and csirx mac */
	writel(0x3, cammux_gcsr);
	udelay(5);
	writel(0x0, cammux_gcsr);

	writel(0x4, m_base + SENINF_MUX_CTRL_0);
	udelay(5);
	writel(0x0, m_base + SENINF_MUX_CTRL_0);

	SENINF_BITS(s_ctrl, SENINF_CSI2_CTRL, SENINF_CSI2_SW_RST, 1);
	udelay(1);
	SENINF_BITS(s_ctrl, SENINF_CSI2_CTRL, SENINF_CSI2_SW_RST, 0);

	SENINF_BITS(mac_top, CSIRX_MAC_TOP_CTRL, SENINF_TOP_SW_RST, 1);
	udelay(1);
	SENINF_BITS(mac_top, CSIRX_MAC_TOP_CTRL, SENINF_TOP_SW_RST, 0);

	/* PHY init */
	csirx_phy_a_init(ana_a);
	csirx_phy_a_init(ana_b);

	SENINF_BITS(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER,
		    RG_CDPHY_RX_LD0_TRIO0_HS_SETTLE_PARAMETER, settle_dt);
	SENINF_BITS(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER,
		    RG_CDPHY_RX_LD1_TRIO1_HS_SETTLE_PARAMETER, settle_dt);
	SENINF_BITS(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER,
		    RG_CDPHY_RX_LD2_TRIO2_HS_SETTLE_PARAMETER, settle_dt);
	SENINF_BITS(dphy, DPHY_RX_DATA_LANE3_HS_PARAMETER,
		    RG_CDPHY_RX_LD3_TRIO3_HS_SETTLE_PARAMETER, settle_dt);

	if (!port->is_cphy) {
		SENINF_BITS(dphy, DPHY_RX_DESKEW_CTRL, RG_DPHY_RX_DESKEW_EN, 1);
		SENINF_BITS(dphy, DPHY_RX_DESKEW_LANE0_CTRL, DPHY_RX_DESKEW_L0_DELAY_EN, 0);
		SENINF_BITS(dphy, DPHY_RX_DESKEW_LANE1_CTRL, DPHY_RX_DESKEW_L1_DELAY_EN, 0);
		SENINF_BITS(dphy, DPHY_RX_DESKEW_LANE2_CTRL, DPHY_RX_DESKEW_L2_DELAY_EN, 0);
		SENINF_BITS(dphy, DPHY_RX_DESKEW_LANE3_CTRL, DPHY_RX_DESKEW_L3_DELAY_EN, 0);

		SENINF_BITS(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_PREPARE_EN, 1);
		SENINF_BITS(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_PREPARE_EN, 1);
		SENINF_BITS(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_PREPARE_EN, 1);
		SENINF_BITS(dphy, DPHY_RX_DATA_LANE3_HS_PARAMETER, RG_CDPHY_RX_LD3_TRIO3_HS_PREPARE_EN, 1);
		SENINF_BITS(dphy, DPHY_RX_CLOCK_LANE0_HS_PARAMETER, RG_DPHY_RX_LC0_HS_PREPARE_EN, 1);
		SENINF_BITS(dphy, DPHY_RX_CLOCK_LANE1_HS_PARAMETER, RG_DPHY_RX_LC1_HS_PREPARE_EN, 1);
	} else {
		SENINF_BITS(dphy, DPHY_RX_DATA_LANE0_HS_PARAMETER, RG_CDPHY_RX_LD0_TRIO0_HS_TRAIL_EN, 0);
		SENINF_BITS(dphy, DPHY_RX_DATA_LANE1_HS_PARAMETER, RG_CDPHY_RX_LD1_TRIO1_HS_TRAIL_EN, 0);
		SENINF_BITS(dphy, DPHY_RX_DATA_LANE2_HS_PARAMETER, RG_CDPHY_RX_LD2_TRIO2_HS_TRAIL_EN, 0);
		SENINF_BITS(dphy, DPHY_RX_DATA_LANE3_HS_PARAMETER, RG_CDPHY_RX_LD3_TRIO3_HS_TRAIL_EN, 0);
		SENINF_BITS(dphy, DPHY_RX_CLOCK_LANE0_HS_PARAMETER, RG_DPHY_RX_LC0_HS_PREPARE_EN, 0);
		SENINF_BITS(dphy, DPHY_RX_CLOCK_LANE1_HS_PARAMETER, RG_DPHY_RX_LC1_HS_PREPARE_EN, 0);
		SENINF_BITS(cphy, CPHY_RX_DETECT_CTRL_POST, RG_CPHY_RX_DATA_VALID_POST_EN, 1);
	}

	/* MAC TOP */
	SENINF_BITS(mac_top, CSIRX_MAC_TOP_CTRL, RG_8PIX_SHARE_16PIX_DATA, (!port->is_cphy && lanes == 1 && !port3_nonsplit) ? 1 : 0);
	if (port->is_cphy) {
		SENINF_BITS(mac_top, CSIRX_MAC_TOP_PHY_CTRL_CSI0, PHY_SENINF_MUX0_DPHY_EN, 0);
		SENINF_BITS(mac_top, CSIRX_MAC_TOP_PHY_CTRL_CSI0, PHY_SENINF_MUX0_CPHY_EN, 1);
		SENINF_BITS(mac_top, CSIRX_MAC_TOP_PHY_CTRL_CSI0, RG_PHY_SENINF_MUX0_CPHY_MODE, 0);
	} else {
		SENINF_BITS(mac_top, CSIRX_MAC_TOP_PHY_CTRL_CSI0, PHY_SENINF_MUX0_CPHY_EN, 0);
		SENINF_BITS(mac_top, CSIRX_MAC_TOP_PHY_CTRL_CSI0, PHY_SENINF_MUX0_DPHY_EN, 1);
		SENINF_BITS(mac_top, CSIRX_MAC_TOP_PHY_CTRL_CSI0, RG_PHY_SENINF_MUX0_CPHY_MODE, 0);
	}

	/* MAC CSI2 */
	csirx_mac_csi_fixed_init(mac_csi_a);
	csirx_mac_csi_fixed_init(mac_csi_b);
	writel(0x80000000, mac_csi_a + 0x00c0);
	writel(readl(mac_csi_a + 0x00e0) | BIT(17), mac_csi_a + 0x00e0);
	writel(0x80000000, mac_csi_b + 0x00c0);
	writel(readl(mac_csi_b + 0x00e0) | BIT(17), mac_csi_b + 0x00e0);

	{
		static const u8 map_hdr_len[] = {0, 1, 2, 4, 5};
		void __iomem *mac_csi = (port->port_id == 3 && port3_b && !port3_nonsplit) ? mac_csi_b : mac_csi_a;
		bool is_split = (!port->is_cphy && lanes == 1 && !port3_nonsplit);

		SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_OPT, RG_CSI2_CPHY_SEL, port->is_cphy ? 1 : 0);
		SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_OPT, RG_CSI2_8_16_PIXEL_SEL, is_split ? 1 : 0);
		SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_EN, CSI2_LANE0_EN, (port->port_id == 3 && port3_b && is_split) ? 1 : (lanes >= 1));
		SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_EN, CSI2_LANE1_EN, (port->port_id == 3 && port3_b && is_split) ? 0 : (lanes >= 2));
		SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_EN, CSI2_LANE2_EN, (port->port_id == 3 && port3_b && is_split) ? 0 : (lanes >= 3));
		SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_EN, CSI2_LANE3_EN, (port->port_id == 3 && port3_b && is_split) ? 0 : (lanes >= 4));
		if (port->is_cphy) {
			SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_HDR_MODE_0, RG_CSI2_HEADER_MODE, 2);
			SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_HDR_MODE_0, RG_CSI2_HEADER_LEN, map_hdr_len[min_t(u32, lanes, 4)]);
		} else {
			SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_HDR_MODE_0, RG_CSI2_HEADER_MODE, 0);
			SENINF_BITS(mac_csi, CSIRX_MAC_CSI2_HDR_MODE_0, RG_CSI2_HEADER_LEN, 0);
		}
	}

	writel(0x002B0011, mac_csi_a + CSIRX_MAC_CSI2_SIZE_CHK_CTRL0);
	writel(0x002B0111, mac_csi_a + CSIRX_MAC_CSI2_SIZE_CHK_CTRL1);
	writel(0x002B0211, mac_csi_a + CSIRX_MAC_CSI2_SIZE_CHK_CTRL2);
	writel(0x002C0011, mac_csi_a + CSIRX_MAC_CSI2_SIZE_CHK_CTRL3);
	writel(0x002D0011, mac_csi_a + CSIRX_MAC_CSI2_SIZE_CHK_CTRL4);

	/* SENINF VC/DT (VC=0, DT=0x2B RAW10) */
	for (i = 0; i < 8; i++)
		writel(0, s_csi2 + SENINF_CSI2_S0_DI_CTRL + i * 4);
	for (i = 0; i < 4; i++)
		writel(0, s_csi2 + SENINF_CSI2_CH0_CTRL + i * 4);

	SENINF_BITS(s_csi2, SENINF_CSI2_S0_DI_CTRL, RG_CSI2_S0_DT_SEL, 0x2b);
	SENINF_BITS(s_csi2, SENINF_CSI2_S0_DI_CTRL, RG_CSI2_S0_VC_SEL, 0);
	SENINF_BITS(s_csi2, SENINF_CSI2_S0_DI_CTRL, RG_CSI2_S0_DT_INTERLEAVE_MODE, 1);
	SENINF_BITS(s_csi2, SENINF_CSI2_S0_DI_CTRL, RG_CSI2_S0_VC_INTERLEAVE_EN, 1);
	SENINF_BITS(s_csi2, SENINF_CSI2_CH0_CTRL, RG_CSI2_CH0_S0_GRP_EN, 1);

	/* Enable SENINF top_ctrl2, CSI2, and SENINF_EN */
	v = readl(seninf + SENINF_TOP_CTRL2);
	v |= BIT(port->port_id + ((!port->is_cphy && lanes == 1 && !port3_nonsplit && port->port_id == 3 && port3_b) ? 8 : 0));
	writel(v, seninf + SENINF_TOP_CTRL2);

	writel(0xffffffff, s_csi2 + 0x00c0);
	writel(0x1, s_csi2 + SENINF_CSI2_EN);
	SENINF_BITS(s_ctrl, SENINF_CSI2_CTRL, RG_SENINF_CSI2_EN, 1);
	SENINF_BITS(s_ctrl, SENINF_CTRL, SENINF_EN, 1);

	/* PHY A setting + power on */
	data_rate = port->link_freq ? (port->is_cphy ? port->link_freq : port->link_freq * 2) : 1000000000ULL;
	if (!port->is_cphy) {
		bool split_1d1c = (lanes == 1 && !port3_nonsplit);

		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_CSI0_ASYNC_OPTION, 0x4);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_NUM, split_1d1c ? 5 : 3);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_NUM, split_1d1c ? 5 : 3);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_EN, 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_PREPARE_NUM, 0);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_GAP_NUM, 3);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_GAP_NUM, 3);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_DESKEW_EN, 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_DESKEW_EN, 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_SPLIT_EN, split_1d1c ? 1 : 0);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_0, CSR_ASYNC_FIFO_GATING_SEL, 2);

		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_CPHY_EN, 0);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_CPHY_EN, 0);
		bool is_b = (split_1d1c && port->port_id == 3 && port3_b);

		if (is_b) {
			SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, RG_CSI0_ASYNC_OPTION, 0x4);
			SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_EN, 1);
			SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_PREPARE_NUM, 0);
			SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, RG_SPLIT_EN, 1);
			SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_0, CSR_ASYNC_FIFO_GATING_SEL, 2);
			SENINF_BITS(ana_b, CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_FLUSH_EN, 1);
		}

		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L0_CKMODE_EN, 0);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L1_CKMODE_EN, (split_1d1c && !is_b) ? 1 : 0);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L2_CKMODE_EN, split_1d1c ? 0 : 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L0_CKMODE_EN, 0);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L1_CKMODE_EN, is_b ? 1 : 0);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L2_CKMODE_EN, 0);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L0_CKSEL, split_1d1c ? 0 : 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L1_CKSEL, split_1d1c ? 0 : 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L2_CKSEL, split_1d1c ? 0 : 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L0_CKSEL, is_b ? 0 : 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L1_CKSEL, is_b ? 0 : 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_DPHY_L2_CKSEL, is_b ? 0 : 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T0_HSMODE_EN, 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T1_HSMODE_EN, 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T0_HSMODE_EN, 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T1_HSMODE_EN, 1);
		writel(readl(ana_a + CDPHY_RX_ANA_8) | 0x1, ana_a + CDPHY_RX_ANA_8);

		SENINF_BITS(dphy, CPHY_FSM_FLUSH_CTRL, CSI_DPHY_LN0_FLUSH_EN, 1);
		SENINF_BITS(dphy, CPHY_FSM_FLUSH_CTRL, CSI_DPHY_LN1_FLUSH_EN, 1);
		SENINF_BITS(dphy, CPHY_FSM_FLUSH_CTRL, CSI_DPHY_LN2_FLUSH_EN, 1);
		SENINF_BITS(dphy, CPHY_FSM_FLUSH_CTRL, CSI_DPHY_LN3_FLUSH_EN, 1);

		SENINF_BITS(dphy, DPHY_RX_LANE_EN, DPHY_RX_LC0_EN, is_b ? 0 : 1);
		SENINF_BITS(dphy, DPHY_RX_LANE_EN, DPHY_RX_LC1_EN, is_b ? 1 : 0);
		SENINF_BITS(dphy, DPHY_RX_LANE_EN, DPHY_RX_LD0_EN, is_b ? 0 : (lanes >= 1));
		SENINF_BITS(dphy, DPHY_RX_LANE_EN, DPHY_RX_LD1_EN, lanes >= 2);
		SENINF_BITS(dphy, DPHY_RX_LANE_EN, DPHY_RX_LD2_EN, is_b ? 1 : (lanes >= 3));
		SENINF_BITS(dphy, DPHY_RX_LANE_EN, DPHY_RX_LD3_EN, lanes >= 4);

		if (is_b) {
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LC0_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LC1_SEL, 4);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD0_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD1_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD2_SEL, 3);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD3_SEL, 0);
		} else if (split_1d1c) {
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LC0_SEL, 1);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LC1_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD0_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD1_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD2_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD3_SEL, 0);
		} else {
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LC0_SEL, 2);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LC1_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD0_SEL, 1);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD1_SEL, 3);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD2_SEL, 0);
			SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, RG_DPHY_RX_LD3_SEL, lanes >= 4 ? 4 : 0);
		}
		SENINF_BITS(dphy, DPHY_RX_LANE_SELECT, DPHY_RX_CK_DATA_MUX_EN, 1);
		SENINF_BITS(dphy, DPHY_RX_HS_RX_EN_SW, RG_DPHY_PHY_PN_SWAP_EN, 0);
		SENINF_BITS(dphy, DPHY_DPHYV21_CTRL, RG_DPHY_RX_SYNC_METH_SEL, 1);
		writel(0xf1, dphy + DPHY_RX_SPARE0);
		writel(0xf, dphy + DPHY_RX_IRQ_EN);
		writel(0xf, dphy + DPHY_RX_STATE_CHK_EN);

		SENINF_BITS(ana_a, CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_FLUSH_EN, 1);
		if (lanes >= 2)
			SENINF_BITS(ana_a, CDPHY_RX_ASYM_AFIFO_CTRL_0, L1_AFIFO_FLUSH_EN, 1);
		if (lanes >= 3)
			SENINF_BITS(ana_b, CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_FLUSH_EN, 1);
		if (lanes >= 4)
			SENINF_BITS(ana_b, CDPHY_RX_ASYM_AFIFO_CTRL_0, L1_AFIFO_FLUSH_EN, 1);
	} else {
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_CPHY_EN, 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_CPHY_EN, 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T0_HSMODE_EN, 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T1_HSMODE_EN, 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T0_HSMODE_EN, 1);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_0, RG_CSI0_CPHY_T1_HSMODE_EN, 1);

		writel(data_rate < 2500000000ULL ? 0x55 : 0x157, ana_a + CDPHY_RX_ANA_5);
		writel(data_rate < 2500000000ULL ? 0x55 : 0x157, ana_b + CDPHY_RX_ANA_5);
		writel(0x322, ana_a + CDPHY_RX_ANA_SETTING_0);
		writel(0x322, ana_b + CDPHY_RX_ANA_SETTING_0);

		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_EN, 1);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_CSI0_ASYNC_OPTION, 0xc);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_PREPARE_NUM, lanes > 1 ? 0x5 : 0x6);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_NUM, lanes > 1 ? 0x4 : 0x6);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, RG_AFIFO_DUMMY_VALID_NUM, lanes > 1 ? 0x4 : 0x6);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_GAP_NUM, 0x4);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_DESKEW_EN, 0);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_SETTING_1, AFIFO_DUMMY_VALID_DESKEW_EN, 0);
		SENINF_BITS(ana_a, CDPHY_RX_ANA_SETTING_0, CSR_ASYNC_FIFO_GATING_SEL, 0x2);

		SENINF_BITS(ana_a, CDPHY_RX_ANA_3, RG_CSI0_EQ_DES_VREF_SEL, 0x20);
		SENINF_BITS(ana_b, CDPHY_RX_ANA_3, RG_CSI0_EQ_DES_VREF_SEL, 0x20);
		{
			u32 eq_bw = data_rate < 2500000000ULL ? 0x1 : 0x3;
			u32 eq_dg0 = data_rate < 1500000000ULL ? 0x0 : 0x1;
			u32 eq_is = data_rate < 2500000000ULL ? 0x2 : 0x1;
			u32 eq_os_is = data_rate < 2500000000ULL ? 0x1 : 0x0;
			u32 cdr_dly = data_rate < 1500000000ULL ? 0x14 :
				      (data_rate < 2500000000ULL ? 0xc : 0x5);
			void __iomem *ab[2] = { ana_a, ana_b };
			int k;

			for (k = 0; k < 2; k++) {
				SENINF_BITS(ab[k], CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_BW, eq_bw);
				SENINF_BITS(ab[k], CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_DG0_EN, eq_dg0);
				SENINF_BITS(ab[k], CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_SR0, 0x0);
				SENINF_BITS(ab[k], CDPHY_RX_ANA_5, RG_CSI0_CDPHY_EQ_IS, eq_is);
				SENINF_BITS(ab[k], CDPHY_RX_ANA_14, RG_CSI0_CDPHY_EQ_OS_IS, eq_os_is);
				SENINF_BITS(ab[k], CDPHY_RX_ANA_6, RG_CSI0_CPHY_T0_CDR_CK_DELAY, cdr_dly);
				SENINF_BITS(ab[k], CDPHY_RX_ANA_7, RG_CSI0_CPHY_T1_CDR_CK_DELAY, cdr_dly);
			}
		}

		SENINF_BITS(ana_a, CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_FLUSH_EN, 1);
		SENINF_BITS(ana_a, CDPHY_RX_ASYM_AFIFO_CTRL_0, L2_AFIFO_FLUSH_EN, 1);
		SENINF_BITS(ana_b, CDPHY_RX_ASYM_AFIFO_CTRL_0, L0_AFIFO_FLUSH_EN, 1);

		SENINF_BITS(cphy, CPHY_VALID_PIPE_EN, CPHY_TRIO0_VALID_PIPE_EN, 1);
		SENINF_BITS(cphy, CPHY_VALID_PIPE_EN, CPHY_TRIO1_VALID_PIPE_EN, 1);
		SENINF_BITS(cphy, CPHY_VALID_PIPE_EN, CPHY_TRIO2_VALID_PIPE_EN, 1);
		SENINF_BITS(cphy, CPHY_RX_CTRL, CPHY_RX_TR0_LPRX_EN, 1);
		SENINF_BITS(cphy, CPHY_RX_CTRL, CPHY_RX_TR1_LPRX_EN, 1);
		SENINF_BITS(cphy, CPHY_RX_CTRL, CPHY_RX_TR2_LPRX_EN, 1);
		writel(0xf1, dphy + DPHY_RX_SPARE0);
	}

	csirx_phy_a_power(ana_a, true);
	csirx_phy_a_power(ana_b, true);

	/* Route seninf_idx -> SENINF_MUX5 (mux_idx=4) -> CAM_MUX32 (CAMSV5) */
	{
		void __iomem *top_mux = seninf + (priv->mux_idx < 4 ?
			SENINF_TOP_MUX_CTRL_0 : SENINF_TOP_MUX_CTRL_1);
		u32 shift = (priv->mux_idx & 0x3) * 8;

		v = readl(top_mux);
		v &= ~(0x1fU << shift);
		v |= (seninf_idx & 0x1fU) << shift;
		writel(v, top_mux);
	}

	writel((0x1f << 16) | (3 << 8), m_base + SENINF_MUX_CTRL_1);
	writel(0x1, m_base + SENINF_MUX_CTRL_0);
	writel(0x1 << 3, m_base + SENINF_MUX_OPT);

	for (i = 0; i < 2; i++) {
		SENINF_BITS(cammux_gcsr, SENINF_CAM_MUX_GCSR_DYN_CTRL,
			    RG_SENINF_CAM_MUX_GCSR_DYN_PAGE_SEL, i == 0 ? 1 : 0);
		v = readl(cammux + 0x04);
		v &= ~(0x7U << 24);
		writel(v, cammux + 0x04);

		v = readl(cammux + 0x20);
		v &= ~0xffU;
		v |= BIT(7) | 0;
		writel(v, cammux + 0x20);

		v = readl(cammux + 0x24);
		v &= ~0xffU;
		v |= BIT(7) | 0x2b;
		writel(v, cammux + 0x24);

		SENINF_BITS(cammux, SENINF_CAM_MUX_PCSR_OPT, RG_SENINF_CAM_MUX_PCSR_VC_SEL, 0);
		SENINF_BITS(cammux, SENINF_CAM_MUX_PCSR_OPT, RG_SENINF_CAM_MUX_PCSR_DT_SEL, 0x2b);
		SENINF_BITS(cammux, SENINF_CAM_MUX_PCSR_OPT, RG_SENINF_CAM_MUX_PCSR_VC_SEL_EN, 1);
		SENINF_BITS(cammux, SENINF_CAM_MUX_PCSR_OPT, RG_SENINF_CAM_MUX_PCSR_DT_SEL_EN, 1);

		v = readl(cammux + 0x00);
		v &= 0xffff7800U;
		v |= priv->mux_vr | 0x80 | (3U << 8) | 0x8000;
		writel(v, cammux + 0x00);
	}

	ret = v4l2_subdev_call(port->sd, video, s_stream, 1);
	if (ret) {
		dev_err(priv->dev, "sensor port%u s_stream(1) failed: %d\n",
			port->port_id, ret);
		csirx_phy_a_power(ana_a, false);
		csirx_phy_a_power(ana_b, false);
		return ret;
	}

	dev_info(priv->dev, "csi stream on: port%u seninf%u (%s, %u lanes)\n",
		 port->port_id, seninf_idx, port->is_cphy ? "CPHY" : "DPHY", lanes);
	return 0;
}

static void mtk_seninf_stop(struct mtk_seninf *priv)
{
	void __iomem *seninf = priv->base;
	void __iomem *s_base = seninf + priv->seninf_idx * 0x1000;
	void __iomem *m_base = seninf + priv->mux_idx * 0x1000;
	void __iomem *cammux = seninf + SENINF_CAM_MUX_BASE + priv->tg_idx * 0x40;

	if (priv->streaming_csi) {
		struct mtk_seninf_port *port = &priv->ports[priv->active_port];
		u32 seninf_idx = port->port_id * 2 + ((port->port_id == 3 && port3_b && !port3_nonsplit) ? 1 : 0);
		void __iomem *s_ctrl = seninf + 0x0200 + seninf_idx * 0x1000;
		void __iomem *s_csi2 = seninf + 0x0a00 + seninf_idx * 0x1000;
		void __iomem *ana_a = priv->ana_rx + port->port_id * 0x8000;
		void __iomem *ana_b = ana_a + 0x1000;

		{
			void __iomem *mac_csi_a = ana_a + 0x5000;
			void __iomem *dphy = ana_a + 0x2000;
			dev_info(priv->dev,
				 "csi stop port%u: mac_irq=0x%x pkt_cnt=0x%x sz_rcv0=0x%x csi2_irq=0x%x csi2_opt=0x%x mux_sz=0x%x cm_res=0x%x cm_irq=0x%x cammux=0x%x dphy_st0=0x%x dphy_lsel=0x%x\n",
				 port->port_id,
				 readl(mac_csi_a + 0x00c8),
				 readl(mac_csi_a + 0x00dc),
				 readl(mac_csi_a + 0x0308),
				 readl(s_csi2 + 0x00c8),
				 readl(s_csi2 + 0x0004),
				 readl(m_base + 0x0d30),
				 readl(cammux + 0x0018),
				 readl(cammux + 0x000c),
				 readl(cammux + 0x00),
				 readl(dphy + DPHY_RX_STATUS_0),
				 readl(dphy + DPHY_RX_LANE_SELECT));
		}
		if (port->sd)
			v4l2_subdev_call(port->sd, video, s_stream, 0);

		writel(readl(cammux + 0x00) & ~0x8000U, cammux + 0x00);
		writel(0x0, m_base + SENINF_MUX_CTRL_0);
		writel(0x0, s_csi2 + SENINF_CSI2_EN);
		writel(0x0, s_ctrl + SENINF_CTRL);
		csirx_phy_a_power(ana_a, false);
		csirx_phy_a_power(ana_b, false);
		priv->streaming_csi = false;
		return;
	}

	dev_info(priv->dev, "tmdl stop: top_mux0=0x%x mux_sz=0x%x cm_res=0x%x cm_irq=0x%x cammux=0x%x\n",
		 readl(seninf + SENINF_TOP_MUX_CTRL_0),
		 readl(m_base + 0x0d30),
		 readl(cammux + 0x0018),
		 readl(cammux + 0x000c),
		 readl(cammux + 0x00));
	writel(readl(cammux + 0x00) & ~0x8000U, cammux + 0x00);
	writel(0x0, m_base + SENINF_MUX_CTRL_0);
	writel(0x0, s_base + SENINF_TM_CTL);
	writel(0x0, s_base + SENINF_TESTMDL_CTRL);
	writel(0x0, s_base + 0x0200);
}

static int mtk_seninf_s_stream(struct v4l2_subdev *sd, int enable)
{
	struct mtk_seninf *priv = sd_to_seninf(sd);
	int ret;

	if (enable) {
		ret = pm_runtime_resume_and_get(priv->dev);
		if (ret < 0)
			return ret;

		ret = clk_bulk_prepare_enable(priv->num_clks, priv->clks);
		if (ret) {
			pm_runtime_put(priv->dev);
			return ret;
		}

		if (priv->test_pattern) {
			priv->streaming_csi = false;
			mtk_seninf_start_testmdl(priv, priv->fmt.width, priv->fmt.height);
		} else {
			struct mtk_seninf_port *port = mtk_seninf_get_active_port(priv);

			if (!port) {
				clk_bulk_disable_unprepare(priv->num_clks, priv->clks);
				pm_runtime_put(priv->dev);
				return -ENODEV;
			}
			ret = mtk_seninf_start_csi(priv, port);
			if (ret) {
				clk_bulk_disable_unprepare(priv->num_clks, priv->clks);
				pm_runtime_put(priv->dev);
				return ret;
			}
			priv->streaming_csi = true;
		}
	} else {
		mtk_seninf_stop(priv);
		clk_bulk_disable_unprepare(priv->num_clks, priv->clks);
		pm_runtime_put_sync(priv->dev);
	}

	return 0;
}

static int mtk_seninf_get_fmt(struct v4l2_subdev *sd,
			      struct v4l2_subdev_state *state,
			      struct v4l2_subdev_format *fmt)
{
	struct mtk_seninf *priv = sd_to_seninf(sd);

	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY) {
		struct v4l2_mbus_framefmt *try_fmt =
			v4l2_subdev_state_get_format(state, fmt->pad);
		fmt->format = *try_fmt;
	} else {
		fmt->format = priv->fmt;
	}
	return 0;
}

static int mtk_seninf_set_fmt(struct v4l2_subdev *sd,
			      const struct v4l2_subdev_client_info *ci,
			      struct v4l2_subdev_state *state,
			      struct v4l2_subdev_format *fmt)
{
	struct mtk_seninf *priv = sd_to_seninf(sd);

	fmt->format.width = clamp_t(u32, fmt->format.width, 64, 8192);
	fmt->format.height = clamp_t(u32, fmt->format.height, 64, 6144);
	fmt->format.field = V4L2_FIELD_NONE;
	if (!fmt->format.code)
		fmt->format.code = MEDIA_BUS_FMT_SRGGB10_1X10;

	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY) {
		struct v4l2_mbus_framefmt *try_fmt =
			v4l2_subdev_state_get_format(state, fmt->pad);
		*try_fmt = fmt->format;
		if (fmt->pad < SENINF_PAD_SRC) {
			struct v4l2_mbus_framefmt *src_fmt =
				v4l2_subdev_state_get_format(state, SENINF_PAD_SRC);
			*src_fmt = fmt->format;
		}
	} else {
		priv->fmt = fmt->format;
		if (!priv->test_pattern) {
			struct mtk_seninf_port *port = mtk_seninf_get_active_port(priv);

			if (port && port->sd) {
				struct v4l2_subdev_format sfmt = *fmt;

				sfmt.pad = 0;
				{
					struct v4l2_subdev_state *sd_state;

					sd_state = v4l2_subdev_get_unlocked_active_state(port->sd);
					if (sd_state)
						v4l2_subdev_lock_state(sd_state);
					v4l2_subdev_call(port->sd, pad, set_fmt, NULL, sd_state, &sfmt);
					if (sd_state)
						v4l2_subdev_unlock_state(sd_state);
				}
				priv->fmt = sfmt.format;
				fmt->format = sfmt.format;
			}
		}
	}
	return 0;
}

static int mtk_seninf_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct mtk_seninf *priv =
		container_of(ctrl->handler, struct mtk_seninf, ctrl_handler);

	if (ctrl->id == V4L2_CID_TEST_PATTERN)
		priv->test_pattern = ctrl->val;

	return 0;
}

static const struct v4l2_ctrl_ops mtk_seninf_ctrl_ops = {
	.s_ctrl = mtk_seninf_s_ctrl,
};

static const struct v4l2_subdev_video_ops mtk_seninf_video_ops = {
	.s_stream = mtk_seninf_s_stream,
};

static const struct v4l2_subdev_pad_ops mtk_seninf_pad_ops = {
	.get_fmt = mtk_seninf_get_fmt,
	.set_fmt = mtk_seninf_set_fmt,
};

static const struct v4l2_subdev_ops mtk_seninf_subdev_ops = {
	.video = &mtk_seninf_video_ops,
	.pad = &mtk_seninf_pad_ops,
};

static int mtk_seninf_link_setup(struct media_entity *entity,
				 const struct media_pad *local,
				 const struct media_pad *remote, u32 flags)
{
	struct v4l2_subdev *sd = media_entity_to_v4l2_subdev(entity);
	struct mtk_seninf *priv = sd_to_seninf(sd);

	if ((flags & MEDIA_LNK_FL_ENABLED) && local->index < SENINF_NUM_PORTS)
		priv->active_port = local->index;

	return 0;
}

static const struct media_entity_operations mtk_seninf_media_ops = {
	.link_setup = mtk_seninf_link_setup,
	.link_validate = v4l2_subdev_link_validate,
};

static int mtk_seninf_async_bound(struct v4l2_async_notifier *notifier,
				  struct v4l2_subdev *subdev,
				  struct v4l2_async_connection *asc)
{
	struct mtk_seninf *priv = container_of(notifier, struct mtk_seninf, notifier);
	struct mtk_seninf_async_conn *sconn =
		container_of(asc, struct mtk_seninf_async_conn, asc);
	u32 port_id = sconn->port_id;
	int ret;

	if (port_id >= SENINF_NUM_PORTS)
		return -EINVAL;

	priv->ports[port_id].sd = subdev;
	priv->ports[port_id].bound = true;

	ret = media_create_pad_link(&subdev->entity, 0,
				    &priv->sd.entity, port_id,
				    port_id == 0 ? MEDIA_LNK_FL_ENABLED : 0);
	if (ret)
		return ret;

	if (port_id == 0)
		priv->active_port = 0;

	dev_info(priv->dev, "bound sensor %s on port%u (%s, %u lanes)\n",
		 subdev->name, port_id,
		 priv->ports[port_id].is_cphy ? "CPHY" : "DPHY",
		 priv->ports[port_id].num_data_lanes);
	return 0;
}

static const struct v4l2_async_notifier_operations mtk_seninf_async_ops = {
	.bound = mtk_seninf_async_bound,
};

static int mtk_seninf_probe(struct platform_device *pdev)
{
	struct mtk_seninf *priv;
	u32 i;
	int ret;

	priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = &pdev->dev;
	priv->seninf_idx = 0;
	priv->mux_idx = 0;
	priv->mux_vr = 0;
	priv->tg_idx = tg_idx;
	priv->test_pattern = 0;

	priv->fmt.width = 640;
	priv->fmt.height = 480;
	priv->fmt.code = MEDIA_BUS_FMT_SRGGB10_1X10;
	priv->fmt.field = V4L2_FIELD_NONE;

	priv->base = devm_platform_ioremap_resource_byname(pdev, "base");
	if (IS_ERR(priv->base))
		return PTR_ERR(priv->base);

	priv->ana_rx = devm_platform_ioremap_resource_byname(pdev, "ana-rx");
	if (IS_ERR(priv->ana_rx))
		priv->ana_rx = NULL;

	priv->num_clks = devm_clk_bulk_get_all(&pdev->dev, &priv->clks);
	if (priv->num_clks < 0)
		return priv->num_clks;

	if (!pdev->dev.pm_domain) {
		ret = devm_pm_domain_attach_list(&pdev->dev, NULL, &priv->pd_list);
		if (ret < 0)
			return ret;
	}

	v4l2_subdev_init(&priv->sd, &mtk_seninf_subdev_ops);
	priv->sd.owner = THIS_MODULE;
	priv->sd.dev = &pdev->dev;
	strscpy(priv->sd.name, "mtk-seninf", sizeof(priv->sd.name));
	priv->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	priv->sd.entity.function = MEDIA_ENT_F_VID_IF_BRIDGE;
	priv->sd.entity.ops = &mtk_seninf_media_ops;

	for (i = 0; i < SENINF_NUM_PORTS; i++)
		priv->pads[i].flags = MEDIA_PAD_FL_SINK;
	priv->pads[SENINF_PAD_SRC].flags = MEDIA_PAD_FL_SOURCE;
	ret = media_entity_pads_init(&priv->sd.entity, SENINF_PAD_NUM, priv->pads);
	if (ret)
		return ret;

	v4l2_ctrl_handler_init(&priv->ctrl_handler, 1);
	static const char * const test_pattern_menu[] = {
		"Disabled",
		"Color Bar",
		NULL,
	};
	v4l2_ctrl_new_std_menu_items(&priv->ctrl_handler, &mtk_seninf_ctrl_ops,
				     V4L2_CID_TEST_PATTERN, 1, 0, 0,
				     test_pattern_menu);
	priv->sd.ctrl_handler = &priv->ctrl_handler;
	if (priv->ctrl_handler.error) {
		ret = priv->ctrl_handler.error;
		goto err_clean;
	}

	v4l2_async_subdev_nf_init(&priv->notifier, &priv->sd);
	for (i = 0; i < SENINF_NUM_PORTS; i++) {
		struct fwnode_handle *ep, *rep;
		struct v4l2_fwnode_endpoint vep = { .bus_type = V4L2_MBUS_UNKNOWN };
		struct mtk_seninf_async_conn *sconn;

		ep = fwnode_graph_get_endpoint_by_id(dev_fwnode(&pdev->dev), i, 0,
						     FWNODE_GRAPH_ENDPOINT_NEXT);
		if (!ep)
			continue;

		priv->ports[i].port_id = i;
		rep = fwnode_graph_get_remote_endpoint(ep);
		if (rep) {
			if (!v4l2_fwnode_endpoint_alloc_parse(rep, &vep)) {
				priv->ports[i].is_cphy =
					(vep.bus_type == V4L2_MBUS_CSI2_CPHY);
				priv->ports[i].num_data_lanes =
					vep.bus.mipi_csi2.num_data_lanes;
				if (vep.nr_of_link_frequencies > 0)
					priv->ports[i].link_freq =
						vep.link_frequencies[0];
				v4l2_fwnode_endpoint_free(&vep);
			}
			fwnode_handle_put(rep);
		}

		sconn = v4l2_async_nf_add_fwnode_remote(&priv->notifier, ep,
							struct mtk_seninf_async_conn);
		fwnode_handle_put(ep);
		if (!IS_ERR(sconn))
			sconn->port_id = i;
	}
	priv->notifier.ops = &mtk_seninf_async_ops;
	ret = v4l2_async_nf_register(&priv->notifier);
	if (ret)
		dev_warn(&pdev->dev, "seninf async_nf_register: %d\n", ret);

	platform_set_drvdata(pdev, priv);
	pm_runtime_enable(&pdev->dev);

	ret = v4l2_async_register_subdev(&priv->sd);
	if (ret)
		goto err_nf;

	dev_info(&pdev->dev, "mtk-seninf registered (csi + testmdl ready)\n");
	return 0;

err_nf:
	pm_runtime_disable(&pdev->dev);
	v4l2_async_nf_unregister(&priv->notifier);
	v4l2_async_nf_cleanup(&priv->notifier);
err_clean:
	v4l2_ctrl_handler_free(&priv->ctrl_handler);
	media_entity_cleanup(&priv->sd.entity);
	return ret;
}

static void mtk_seninf_remove(struct platform_device *pdev)
{
	struct mtk_seninf *priv = platform_get_drvdata(pdev);

	v4l2_async_unregister_subdev(&priv->sd);
	pm_runtime_disable(&pdev->dev);
	v4l2_async_nf_unregister(&priv->notifier);
	v4l2_async_nf_cleanup(&priv->notifier);
	v4l2_ctrl_handler_free(&priv->ctrl_handler);
	media_entity_cleanup(&priv->sd.entity);
}

static const struct of_device_id mtk_seninf_of_match[] = {
	{ .compatible = "mediatek,mt6878-seninf-core" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, mtk_seninf_of_match);

static struct platform_driver mtk_seninf_driver = {
	.probe = mtk_seninf_probe,
	.remove = mtk_seninf_remove,
	.driver = {
		.name = "mtk-seninf",
		.of_match_table = mtk_seninf_of_match,
	},
};
module_platform_driver(mtk_seninf_driver);

MODULE_DESCRIPTION("MediaTek MT6878 SENINF V4L2 subdev driver");
MODULE_LICENSE("GPL");
