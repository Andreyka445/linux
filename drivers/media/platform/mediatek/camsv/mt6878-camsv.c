// SPDX-License-Identifier: GPL-2.0-only
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/iommu.h>
#include <linux/io.h>
#include <linux/module.h>

static int fmt_tag1 = 0x11;
module_param(fmt_tag1, int, 0644);
static int burst_len;
module_param(burst_len, int, 0644);
static int fifo_full_sel = 0;
module_param(fifo_full_sel, int, 0644);
#include <linux/of.h>
#include <linux/of_graph.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/spinlock.h>
#include <media/media-device.h>
#include <media/v4l2-async.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-subdev.h>
#include <media/videobuf2-dma-contig.h>
#include <media/videobuf2-v4l2.h>

#define REG_CAMSVCENTRAL_DMA_EN_IMG		0x0040
#define REG_CAMSVCENTRAL_DCM_DIS		0x007c
#define REG_CAMSVCENTRAL_SEN_MODE		0x0140
#define REG_CAMSVCENTRAL_SUB_PERIOD		0x0144
#define REG_CAMSVCENTRAL_VF_CON			0x0148
#define REG_CAMSVCENTRAL_PATH_CFG		0x014c
#define REG_CAMSVCENTRAL_ERR_CTL		0x0170
#define REG_CAMSVCENTRAL_TIME_STAMP_CTL		0x018c
#define REG_CAMSVCENTRAL_MODULE_DB		0x01b4
#define REG_CAMSVCENTRAL_GROUP_TAG0		0x01b8
#define REG_CAMSVCENTRAL_LAST_TAG		0x01c8
#define REG_CAMSVCENTRAL_FIRST_TAG		0x01cc
#define REG_CAMSVCENTRAL_SW_CTL			0x01d0
#define REG_CAMSVCENTRAL_DONE_STATUS_EN		0x0344
#define REG_CAMSVCENTRAL_DONE_STATUS		0x0348
#define REG_CAMSVCENTRAL_ERR_STATUS_EN		0x034c
#define REG_CAMSVCENTRAL_ERR_STATUS		0x0350
#define REG_CAMSVCENTRAL_SOF_STATUS_EN		0x035c
#define REG_CAMSVCENTRAL_SOF_STATUS		0x0360
#define REG_CAMSVCENTRAL_FBC0_TAG1		0x0540
#define REG_CAMSVCENTRAL_GRAB_PXL_TAG1		0x0548
#define REG_CAMSVCENTRAL_GRAB_LIN_TAG1		0x054c
#define REG_CAMSVCENTRAL_FORMAT_TAG1		0x0554

#define REG_CAMSVDMATOP_CON1_IMG		0x0000
#define REG_CAMSVDMATOP_CON2_IMG		0x0004
#define REG_CAMSVDMATOP_CON3_IMG		0x0008
#define REG_CAMSVDMATOP_CON4_IMG		0x000c
#define REG_CAMSVDMATOP_SW_RST_CTL		0x0020
#define REG_CAMSVDMATOP_WDMA_BASE_ADDR_IMG1	0x0200
#define REG_CAMSVDMATOP_WDMA_BASE_ADDR_MSB_IMG1	0x0204
#define REG_CAMSVDMATOP_WDMA_BASIC_IMG1		0x0210
#define REG_CAMSVSTG1_EN_CTRL			0x0c00
#define REG_CAMSVSTG1_INIT_MODE_CTRL		0x0c04

#define REG_CAMSVCQTOP_SW_RST_CTL		0x0010

struct mtk_camsv_buf {
	struct vb2_v4l2_buffer vb;
	struct list_head list;
	dma_addr_t dma_addr;
};

struct mtk_camsv {
	struct device *dev;
	void __iomem *base;
	void __iomem *dma_base;
	void __iomem *scq_base;
	void __iomem *inner_base;

	void __iomem *cam_main;
	void __iomem *larb13;
	void __iomem *larb14;
	void __iomem *larb29;
	u32 camsv_id;
	void __iomem *smi_disp;
	void __iomem *smi_cv;
	void __iomem *smi_c0;
	void __iomem *smi_c1;

	struct clk_bulk_data *clks;
	int num_clks;
	int done_irq;

	struct media_device mdev;
	struct v4l2_device v4l2_dev;
	struct video_device vdev;
	struct media_pad pad;
	struct vb2_queue queue;
	struct mutex lock;

	struct v4l2_async_notifier notifier;
	struct v4l2_subdev *seninf_sd;
	u16 seninf_src_pad;

	struct v4l2_pix_format pix_fmt;
	spinlock_t irqlock;
	struct list_head buf_list;
	struct mtk_camsv_buf *active;
	u32 sequence;
	bool streaming;
};

static inline void camsv_toggle_db(struct mtk_camsv *sv)
{
	u32 v = readl(sv->base + REG_CAMSVCENTRAL_MODULE_DB);

	writel(v & ~BIT(30), sv->base + REG_CAMSVCENTRAL_MODULE_DB);
	writel(v | BIT(30), sv->base + REG_CAMSVCENTRAL_MODULE_DB);
}

static inline void camsv_toggle_tg_db(struct mtk_camsv *sv)
{
	u32 v = readl(sv->base + REG_CAMSVCENTRAL_PATH_CFG);

	writel(v | BIT(8), sv->base + REG_CAMSVCENTRAL_PATH_CFG);
	writel(v & ~BIT(8), sv->base + REG_CAMSVCENTRAL_PATH_CFG);
}

static void camsv_sw_reset(struct mtk_camsv *sv)
{
	int i;

	writel(0, sv->dma_base + REG_CAMSVDMATOP_SW_RST_CTL);
	writel(1, sv->dma_base + REG_CAMSVDMATOP_SW_RST_CTL);
	wmb();
	for (i = 0; i < 1000; i++) {
		if (readl(sv->dma_base + REG_CAMSVDMATOP_SW_RST_CTL) & 0x2)
			break;
		udelay(10);
	}
	writel(0, sv->base + REG_CAMSVCENTRAL_DCM_DIS);
	writel(0, sv->base + REG_CAMSVCENTRAL_SW_CTL);
	writel(1, sv->base + REG_CAMSVCENTRAL_SW_CTL);
	wmb();
	udelay(10);
	writel(0, sv->dma_base + REG_CAMSVDMATOP_SW_RST_CTL);
	writel(0, sv->base + REG_CAMSVCENTRAL_SW_CTL);
	wmb();

	if (sv->scq_base) {
		writel(0, sv->scq_base + REG_CAMSVCQTOP_SW_RST_CTL);
		writel(1, sv->scq_base + REG_CAMSVCQTOP_SW_RST_CTL);
		wmb();
		for (i = 0; i < 1000; i++) {
			if (readl(sv->scq_base + REG_CAMSVCQTOP_SW_RST_CTL) & 0x2)
				break;
			udelay(10);
		}
		writel(0, sv->scq_base + REG_CAMSVCQTOP_SW_RST_CTL);
		wmb();
	}
}

static void camsv_init_cam_fabric(struct mtk_camsv *sv)
{
	static const u8 larb29_bwl[10] = {
		0xc, 0xc, 0xc, 0xc, 0x28, 0x18, 0x8, 0x8, 0x1, 0x1
	};
	int i;

	if (sv->cam_main) {
		writel(0x7, sv->cam_main + 0x390);
		for (i = 0; i < 200; i++) {
			if ((readl(sv->cam_main + 0x42c) & 0x7) == 0x7)
				break;
			udelay(10);
		}
		writel(0xf0, sv->cam_main + 0x0f4);
	}

	if (sv->larb29) {
		writel(readl(sv->larb29 + 0x0c) & ~0x1U, sv->larb29 + 0x0c);
		writel(0x370256, sv->larb29 + 0x24);
		writel(0x1, sv->larb29 + 0x40);
		for (i = 0; i < ARRAY_SIZE(larb29_bwl); i++)
			writel(larb29_bwl[i], sv->larb29 + 0x200 + i * 4);
		writel(0x1, sv->larb29 + 0x380 + 6 * 4);
	}

	if (sv->larb13) {
		writel(readl(sv->larb13 + 0x0c) & ~0x1U, sv->larb13 + 0x0c);
		writel(0x370256, sv->larb13 + 0x24);
		writel(0x1, sv->larb13 + 0x40);
		for (i = 0; i < 8; i++)
			writel(0x20, sv->larb13 + 0x200 + i * 4);
		writel(0x1, sv->larb13 + 0x380 + 1 * 4);
	}

	if (sv->larb14) {
		writel(readl(sv->larb14 + 0x0c) & ~0x1U, sv->larb14 + 0x0c);
		writel(0x370256, sv->larb14 + 0x24);
		writel(0x1, sv->larb14 + 0x40);
		for (i = 0; i < 8; i++)
			writel(0x20, sv->larb14 + 0x200 + i * 4);
		writel(0x1, sv->larb14 + 0x380 + 1 * 4);
	}

	if (sv->smi_disp)
		writel(0xc0, sv->smi_disp + 0x3c8);
	if (sv->smi_cv) {
		writel(0xff, sv->smi_cv + 0x3c8);
		writel(0xa, sv->smi_cv + 0x100);
		writel(0x2146, sv->smi_cv + 0x244);
		writel(0x1, sv->smi_cv + 0x444);
	}
	if (sv->smi_c0) {
		writel(0xff, sv->smi_c0 + 0x3c8);
		writel(0xa, sv->smi_c0 + 0x100);
		writel(0x2146, sv->smi_c0 + 0x244);
		writel(0x1, sv->smi_c0 + 0x444);
	}
	if (sv->smi_c1) {
		writel(0xff, sv->smi_c1 + 0x3c8);
		writel(0xa, sv->smi_c1 + 0x100);
		writel(0x2146, sv->smi_c1 + 0x244);
		writel(0x1, sv->smi_c1 + 0x444);
	}
	if (sv->smi_disp) {
		writel(0x1, sv->smi_disp + 0x1a4);
		writel(0x0, sv->smi_disp + 0x1a4);
		writel(0x1, sv->smi_disp + 0x1a0);
	}
	wmb();
}

static void camsv_set_wdma_addr(struct mtk_camsv *sv, dma_addr_t addr)
{
	writel((u32)addr, sv->dma_base + REG_CAMSVDMATOP_WDMA_BASE_ADDR_IMG1);
	writel((u32)((u64)addr >> 32),
	       sv->dma_base + REG_CAMSVDMATOP_WDMA_BASE_ADDR_MSB_IMG1);
	camsv_toggle_db(sv);
}

static irqreturn_t mtk_camsv_done_isr(int irq, void *dev_id)
{
	struct mtk_camsv *sv = dev_id;
	struct mtk_camsv_buf *done_buf = NULL;
	unsigned long flags;
	u32 status;

	status = readl_relaxed(sv->base + REG_CAMSVCENTRAL_DONE_STATUS);
	if (!status)
		return IRQ_NONE;

	spin_lock_irqsave(&sv->irqlock, flags);
	if (sv->streaming && sv->active) {
		done_buf = sv->active;
		sv->active = NULL;
		if (!list_empty(&sv->buf_list)) {
			sv->active = list_first_entry(&sv->buf_list,
						      struct mtk_camsv_buf, list);
			list_del(&sv->active->list);
			camsv_set_wdma_addr(sv, sv->active->dma_addr);
		}
		done_buf->vb.vb2_buf.timestamp = ktime_get_ns();
		done_buf->vb.sequence = sv->sequence++;
		done_buf->vb.field = V4L2_FIELD_NONE;
		vb2_buffer_done(&done_buf->vb.vb2_buf, VB2_BUF_STATE_DONE);
	}
	spin_unlock_irqrestore(&sv->irqlock, flags);

	return IRQ_HANDLED;
}

static int camsv_queue_setup(struct vb2_queue *q, unsigned int *num_buffers,
			     unsigned int *num_planes, unsigned int sizes[],
			     struct device *alloc_devs[])
{
	struct mtk_camsv *sv = vb2_get_drv_priv(q);
	unsigned int size = sv->pix_fmt.sizeimage;

	if (*num_planes)
		return sizes[0] < size ? -EINVAL : 0;

	*num_planes = 1;
	sizes[0] = size;
	return 0;
}

static int camsv_buf_prepare(struct vb2_buffer *vb)
{
	struct mtk_camsv *sv = vb2_get_drv_priv(vb->vb2_queue);
	unsigned long size = sv->pix_fmt.sizeimage;

	if (vb2_plane_size(vb, 0) < size)
		return -EINVAL;

	vb2_set_plane_payload(vb, 0, size);
	return 0;
}

static void camsv_buf_queue(struct vb2_buffer *vb)
{
	struct mtk_camsv *sv = vb2_get_drv_priv(vb->vb2_queue);
	struct vb2_v4l2_buffer *vbuf = to_vb2_v4l2_buffer(vb);
	struct mtk_camsv_buf *buf = container_of(vbuf, struct mtk_camsv_buf, vb);
	unsigned long flags;

	buf->dma_addr = vb2_dma_contig_plane_dma_addr(vb, 0);

	spin_lock_irqsave(&sv->irqlock, flags);
	if (sv->streaming && !sv->active) {
		sv->active = buf;
		camsv_set_wdma_addr(sv, buf->dma_addr);
	} else {
		list_add_tail(&buf->list, &sv->buf_list);
	}
	spin_unlock_irqrestore(&sv->irqlock, flags);
}

static void camsv_return_all_buffers(struct mtk_camsv *sv, enum vb2_buffer_state state)
{
	struct mtk_camsv_buf *buf, *tmp;
	unsigned long flags;

	spin_lock_irqsave(&sv->irqlock, flags);
	if (sv->active) {
		vb2_buffer_done(&sv->active->vb.vb2_buf, state);
		sv->active = NULL;
	}
	list_for_each_entry_safe(buf, tmp, &sv->buf_list, list) {
		list_del(&buf->list);
		vb2_buffer_done(&buf->vb.vb2_buf, state);
	}
	spin_unlock_irqrestore(&sv->irqlock, flags);
}

struct camsv_bayer_fmt {
	u32 mbus_code;
	u32 pix_raw8;
	u32 pix_raw10p;
	u32 pix_raw10;
};

static const struct camsv_bayer_fmt camsv_bayer_fmts[] = {
	{ MEDIA_BUS_FMT_SRGGB10_1X10, V4L2_PIX_FMT_SRGGB8, V4L2_PIX_FMT_SRGGB10P, V4L2_PIX_FMT_SRGGB10 },
	{ MEDIA_BUS_FMT_SGRBG10_1X10, V4L2_PIX_FMT_SGRBG8, V4L2_PIX_FMT_SGRBG10P, V4L2_PIX_FMT_SGRBG10 },
	{ MEDIA_BUS_FMT_SGBRG10_1X10, V4L2_PIX_FMT_SGBRG8, V4L2_PIX_FMT_SGBRG10P, V4L2_PIX_FMT_SGBRG10 },
	{ MEDIA_BUS_FMT_SBGGR10_1X10, V4L2_PIX_FMT_SBGGR8, V4L2_PIX_FMT_SBGGR10P, V4L2_PIX_FMT_SBGGR10 },
};

static u32 camsv_bayer_pixfmt(const struct camsv_bayer_fmt *f)
{
	if (fmt_tag1 == 0x11)
		return f->pix_raw8;
	return (fmt_tag1 == 0x01) ? f->pix_raw10p : f->pix_raw10;
}

static const struct camsv_bayer_fmt *camsv_find_by_pix(u32 pixfmt)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(camsv_bayer_fmts); i++) {
		if (camsv_bayer_pixfmt(&camsv_bayer_fmts[i]) == pixfmt)
			return &camsv_bayer_fmts[i];
	}
	return NULL;
}

static int camsv_start_streaming(struct vb2_queue *q, unsigned int count)
{
	struct mtk_camsv *sv = vb2_get_drv_priv(q);
	struct v4l2_subdev_format sd_fmt = {
		.which = V4L2_SUBDEV_FORMAT_ACTIVE,
		.pad = sv->seninf_src_pad,
	};
	unsigned long flags;
	int ret;

	ret = pm_runtime_resume_and_get(sv->dev);
	if (ret < 0)
		goto err_bufs;

	ret = clk_bulk_prepare_enable(sv->num_clks, sv->clks);
	if (ret)
		goto err_pm;

	camsv_init_cam_fabric(sv);
	camsv_sw_reset(sv);

	if (sv->camsv_id == 0) {
		writel(0x880406AE, sv->dma_base + REG_CAMSVDMATOP_CON3_IMG);
		writel(0x15580402, sv->dma_base + REG_CAMSVDMATOP_CON2_IMG);
		writel(0x12AC0156, sv->dma_base + REG_CAMSVDMATOP_CON1_IMG);
		writel(0x81560000, sv->dma_base + REG_CAMSVDMATOP_CON4_IMG);
	} else if (sv->camsv_id == 1) {
		writel(0x856A0483, sv->dma_base + REG_CAMSVDMATOP_CON3_IMG);
		writel(0x139C02B5, sv->dma_base + REG_CAMSVDMATOP_CON2_IMG);
		writel(0x11CE00E7, sv->dma_base + REG_CAMSVDMATOP_CON1_IMG);
		writel(0x80E70000, sv->dma_base + REG_CAMSVDMATOP_CON4_IMG);
	} else {
		writel(0x80D800B4, sv->dma_base + REG_CAMSVDMATOP_CON3_IMG);
		writel(0x1090006C, sv->dma_base + REG_CAMSVDMATOP_CON2_IMG);
		writel(0x10480024, sv->dma_base + REG_CAMSVDMATOP_CON1_IMG);
		writel(0x80240000, sv->dma_base + REG_CAMSVDMATOP_CON4_IMG);
	}
	writel(0xfff, sv->dma_base + REG_CAMSVSTG1_EN_CTRL);
	writel(0xfff, sv->dma_base + REG_CAMSVSTG1_INIT_MODE_CTRL);

	writel(0x2, sv->base + REG_CAMSVCENTRAL_TIME_STAMP_CTL);
	writel(0x0, sv->base + REG_CAMSVCENTRAL_VF_CON);
	writel(0x0, sv->base + REG_CAMSVCENTRAL_PATH_CFG);
	writel(0x0, sv->base + REG_CAMSVCENTRAL_MODULE_DB);
	writel(0x0, sv->base + REG_CAMSVCENTRAL_SEN_MODE);
	writel(0x0, sv->base + REG_CAMSVCENTRAL_SUB_PERIOD);

	writel(BIT(0), sv->base + REG_CAMSVCENTRAL_GROUP_TAG0);
	writel(BIT(0), sv->base + REG_CAMSVCENTRAL_FIRST_TAG);
	writel(BIT(0), sv->base + REG_CAMSVCENTRAL_LAST_TAG);
	writel(BIT(0) | BIT(16), sv->base + REG_CAMSVCENTRAL_DONE_STATUS_EN);
	writel(BIT(5), sv->base + REG_CAMSVCENTRAL_ERR_CTL);

	writel(sv->pix_fmt.width << 16, sv->base + REG_CAMSVCENTRAL_GRAB_PXL_TAG1);
	writel(sv->pix_fmt.height << 16, sv->base + REG_CAMSVCENTRAL_GRAB_LIN_TAG1);
	writel(fmt_tag1, sv->base + REG_CAMSVCENTRAL_FORMAT_TAG1);
	writel(0xf, sv->base + REG_CAMSVCENTRAL_DMA_EN_IMG);
	writel((sv->pix_fmt.bytesperline << 16) | ((burst_len ? burst_len : (sv->pix_fmt.width == 3264 ? 0x8 : 0x10)) & 0x1f),
	       sv->dma_base + REG_CAMSVDMATOP_WDMA_BASIC_IMG1);

	writel(BIT(8), sv->base + REG_CAMSVCENTRAL_FBC0_TAG1);
	udelay(5);
	writel(0, sv->base + REG_CAMSVCENTRAL_FBC0_TAG1);

	writel(BIT(8) | BIT(9), sv->base + REG_CAMSVCENTRAL_ERR_STATUS_EN);
	writel(BIT(2), sv->base + REG_CAMSVCENTRAL_SOF_STATUS_EN);

	spin_lock_irqsave(&sv->irqlock, flags);
	sv->sequence = 0;
	sv->streaming = true;
	if (!list_empty(&sv->buf_list)) {
		sv->active = list_first_entry(&sv->buf_list,
					      struct mtk_camsv_buf, list);
		list_del(&sv->active->list);
		camsv_set_wdma_addr(sv, sv->active->dma_addr);
	}
	spin_unlock_irqrestore(&sv->irqlock, flags);

	camsv_toggle_tg_db(sv);

	if (sv->seninf_sd) {
		sd_fmt.format.width = sv->pix_fmt.width;
		sd_fmt.format.height = sv->pix_fmt.height;
		{
			const struct camsv_bayer_fmt *bf = camsv_find_by_pix(sv->pix_fmt.pixelformat);
			sd_fmt.format.code = bf ? bf->mbus_code : MEDIA_BUS_FMT_SRGGB10_1X10;
		}
		sd_fmt.format.field = V4L2_FIELD_NONE;
		v4l2_subdev_call(sv->seninf_sd, pad, set_fmt, NULL, &sd_fmt);
	}

	writel((fifo_full_sel ? BIT(15) : 0) | BIT(0), sv->base + REG_CAMSVCENTRAL_SEN_MODE);
	writel(BIT(0), sv->base + REG_CAMSVCENTRAL_VF_CON);
	camsv_toggle_tg_db(sv);

	if (sv->seninf_sd) {
		ret = v4l2_subdev_call(sv->seninf_sd, video, s_stream, 1);
		if (ret)
			goto err_clk;
	}

	return 0;

err_clk:
	writel(0, sv->base + REG_CAMSVCENTRAL_VF_CON);
	writel(0, sv->base + REG_CAMSVCENTRAL_SEN_MODE);
	camsv_toggle_tg_db(sv);
	sv->streaming = false;
	clk_bulk_disable_unprepare(sv->num_clks, sv->clks);
err_pm:
	pm_runtime_put(sv->dev);
err_bufs:
	camsv_return_all_buffers(sv, VB2_BUF_STATE_QUEUED);
	return ret;
}

static void camsv_stop_streaming(struct vb2_queue *q)
{
	struct mtk_camsv *sv = vb2_get_drv_priv(q);
	unsigned long flags;

	spin_lock_irqsave(&sv->irqlock, flags);
	sv->streaming = false;
	spin_unlock_irqrestore(&sv->irqlock, flags);

	dev_info(sv->dev, "camsv stop: done=0x%x sof=0x%x err=0x%x pxl=0x%x lin=0x%x fmt=0x%x fbc=0x%x wdma=0x%x path=0x%x db=0x%x seq=%u\n",
		 readl(sv->base + REG_CAMSVCENTRAL_DONE_STATUS),
		 readl(sv->base + REG_CAMSVCENTRAL_SOF_STATUS),
		 readl(sv->base + REG_CAMSVCENTRAL_ERR_STATUS),
		 readl(sv->base + REG_CAMSVCENTRAL_GRAB_PXL_TAG1),
		 readl(sv->base + REG_CAMSVCENTRAL_GRAB_LIN_TAG1),
		 readl(sv->base + REG_CAMSVCENTRAL_FORMAT_TAG1),
		 readl(sv->base + REG_CAMSVCENTRAL_FBC0_TAG1),
		 readl(sv->dma_base + REG_CAMSVDMATOP_WDMA_BASE_ADDR_IMG1),
		 readl(sv->base + REG_CAMSVCENTRAL_PATH_CFG),
		 readl(sv->base + REG_CAMSVCENTRAL_MODULE_DB),
		 sv->sequence);
	dev_info(sv->dev, "camsv dbg: larb13_st=0x%x smi_disp_440=0x%x vf=0x%x sen=0x%x dma_rst=0x%x\n",
		 sv->larb13 ? readl(sv->larb13 + 0x0) : 0,
		 sv->smi_disp ? readl(sv->smi_disp + 0x440) : 0,
		 readl(sv->base + REG_CAMSVCENTRAL_VF_CON),
		 readl(sv->base + REG_CAMSVCENTRAL_SEN_MODE),
		 readl(sv->dma_base + REG_CAMSVDMATOP_SW_RST_CTL));
	writel(0, sv->base + REG_CAMSVCENTRAL_VF_CON);
	writel(0, sv->base + REG_CAMSVCENTRAL_SEN_MODE);
	writel(0, sv->base + REG_CAMSVCENTRAL_DONE_STATUS_EN);
	camsv_toggle_tg_db(sv);

	if (sv->seninf_sd)
		v4l2_subdev_call(sv->seninf_sd, video, s_stream, 0);

	if (sv->larb13) {
		int i;
		for (i = 0; i < 50; i++) {
			if (readl(sv->larb13 + 0x0) == 0)
				break;
			usleep_range(1000, 1500);
		}
	}
	writel(0, sv->base + REG_CAMSVCENTRAL_DMA_EN_IMG);
	camsv_sw_reset(sv);
	camsv_return_all_buffers(sv, VB2_BUF_STATE_ERROR);
	clk_bulk_disable_unprepare(sv->num_clks, sv->clks);
	pm_runtime_put_sync(sv->dev);
}

static const struct vb2_ops camsv_vb2_ops = {
	.queue_setup = camsv_queue_setup,
	.buf_prepare = camsv_buf_prepare,
	.buf_queue = camsv_buf_queue,
	.start_streaming = camsv_start_streaming,
	.stop_streaming = camsv_stop_streaming,
	.wait_prepare = vb2_ops_wait_prepare,
	.wait_finish = vb2_ops_wait_finish,
};

static int camsv_querycap(struct file *file, void *priv,
			  struct v4l2_capability *cap)
{
	strscpy(cap->driver, "mt6878-camsv", sizeof(cap->driver));
	strscpy(cap->card, "MediaTek MT6878 CAMSV5", sizeof(cap->card));
	return 0;
}

static int camsv_enum_fmt(struct file *file, void *priv, struct v4l2_fmtdesc *f)
{
	size_t i;

	if (f->mbus_code) {
		if (f->index != 0)
			return -EINVAL;
		for (i = 0; i < ARRAY_SIZE(camsv_bayer_fmts); i++) {
			if (camsv_bayer_fmts[i].mbus_code == f->mbus_code) {
				f->pixelformat = camsv_bayer_pixfmt(&camsv_bayer_fmts[i]);
				return 0;
			}
		}
		return -EINVAL;
	}
	if (f->index >= ARRAY_SIZE(camsv_bayer_fmts))
		return -EINVAL;
	f->pixelformat = camsv_bayer_pixfmt(&camsv_bayer_fmts[f->index]);
	return 0;
}

static int camsv_enum_framesizes(struct file *file, void *priv,
				 struct v4l2_frmsizeenum *fsize)
{
	if (fsize->index != 0)
		return -EINVAL;
	if (!camsv_find_by_pix(fsize->pixel_format))
		return -EINVAL;
	fsize->type = V4L2_FRMSIZE_TYPE_STEPWISE;
	fsize->stepwise.min_width = 64;
	fsize->stepwise.max_width = 8192;
	fsize->stepwise.step_width = 2;
	fsize->stepwise.min_height = 64;
	fsize->stepwise.max_height = 6144;
	fsize->stepwise.step_height = 2;
	return 0;
}

static int camsv_g_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct mtk_camsv *sv = video_drvdata(file);

	f->fmt.pix = sv->pix_fmt;
	return 0;
}

static void camsv_fill_pixfmt(struct v4l2_pix_format *pix)
{
	if (!camsv_find_by_pix(pix->pixelformat))
		pix->pixelformat = camsv_bayer_pixfmt(&camsv_bayer_fmts[0]);
	pix->width = clamp_t(u32, pix->width, 64, 8192);
	pix->height = clamp_t(u32, pix->height, 64, 6144);
	pix->field = V4L2_FIELD_NONE;
	if (fmt_tag1 == 0x11)
		pix->bytesperline = ALIGN(pix->width, 4);
	else if (fmt_tag1 == 0x01)
		pix->bytesperline = ALIGN(DIV_ROUND_UP(pix->width * 10, 8), 4);
	else
		pix->bytesperline = ALIGN(pix->width * 2, 16);
	pix->sizeimage = PAGE_ALIGN(pix->bytesperline * pix->height);
	pix->colorspace = V4L2_COLORSPACE_RAW;
}

static int camsv_try_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	camsv_fill_pixfmt(&f->fmt.pix);
	return 0;
}

static int camsv_s_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct mtk_camsv *sv = video_drvdata(file);

	if (vb2_is_busy(&sv->queue))
		return -EBUSY;

	camsv_fill_pixfmt(&f->fmt.pix);
	sv->pix_fmt = f->fmt.pix;
	return 0;
}

static const struct v4l2_ioctl_ops camsv_ioctl_ops = {
	.vidioc_querycap = camsv_querycap,
	.vidioc_enum_fmt_vid_cap = camsv_enum_fmt,
	.vidioc_enum_framesizes = camsv_enum_framesizes,
	.vidioc_g_fmt_vid_cap = camsv_g_fmt,
	.vidioc_try_fmt_vid_cap = camsv_try_fmt,
	.vidioc_s_fmt_vid_cap = camsv_s_fmt,
	.vidioc_reqbufs = vb2_ioctl_reqbufs,
	.vidioc_querybuf = vb2_ioctl_querybuf,
	.vidioc_qbuf = vb2_ioctl_qbuf,
	.vidioc_dqbuf = vb2_ioctl_dqbuf,
	.vidioc_expbuf = vb2_ioctl_expbuf,
	.vidioc_streamon = vb2_ioctl_streamon,
	.vidioc_streamoff = vb2_ioctl_streamoff,
};

static const struct v4l2_file_operations camsv_fops = {
	.owner = THIS_MODULE,
	.open = v4l2_fh_open,
	.release = vb2_fop_release,
	.read = vb2_fop_read,
	.poll = vb2_fop_poll,
	.mmap = vb2_fop_mmap,
	.unlocked_ioctl = video_ioctl2,
};

static int camsv_async_bound(struct v4l2_async_notifier *notifier,
			     struct v4l2_subdev *subdev,
			     struct v4l2_async_connection *asc)
{
	struct mtk_camsv *sv = container_of(notifier, struct mtk_camsv, notifier);
	u16 i;

	sv->seninf_sd = subdev;
	sv->seninf_src_pad = 0;
	for (i = 0; i < subdev->entity.num_pads; i++) {
		if (subdev->entity.pads[i].flags & MEDIA_PAD_FL_SOURCE) {
			sv->seninf_src_pad = i;
			break;
		}
	}
	return media_create_pad_link(&subdev->entity, sv->seninf_src_pad,
				     &sv->vdev.entity, 0,
				     MEDIA_LNK_FL_ENABLED | MEDIA_LNK_FL_IMMUTABLE);
}

static int camsv_async_complete(struct v4l2_async_notifier *notifier)
{
	struct mtk_camsv *sv = container_of(notifier, struct mtk_camsv, notifier);

	return v4l2_device_register_subdev_nodes(&sv->v4l2_dev);
}

static const struct v4l2_async_notifier_operations camsv_async_ops = {
	.bound = camsv_async_bound,
	.complete = camsv_async_complete,
};

static int mtk_camsv_probe(struct platform_device *pdev)
{
	struct mtk_camsv *sv;
	struct fwnode_handle *ep;
	struct v4l2_async_connection *asc;
	int ret;

	if (of_property_present(pdev->dev.of_node, "iommus") &&
	    !device_iommu_mapped(&pdev->dev)) {
		dev_info(&pdev->dev, "IOMMU not ready yet, deferring probe\n");
		return -EPROBE_DEFER;
	}

	sv = devm_kzalloc(&pdev->dev, sizeof(*sv), GFP_KERNEL);
	if (!sv)
		return -ENOMEM;

	sv->dev = &pdev->dev;
	spin_lock_init(&sv->irqlock);
	INIT_LIST_HEAD(&sv->buf_list);
	mutex_init(&sv->lock);

	sv->pix_fmt.width = 640;
	sv->pix_fmt.height = 480;
	camsv_fill_pixfmt(&sv->pix_fmt);

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(34));
	if (ret)
		return ret;
	vb2_dma_contig_set_max_seg_size(&pdev->dev, DMA_BIT_MASK(32));

	sv->base = devm_platform_ioremap_resource_byname(pdev, "base");
	if (IS_ERR(sv->base))
		return PTR_ERR(sv->base);

	sv->dma_base = devm_platform_ioremap_resource_byname(pdev, "base_DMA");
	if (IS_ERR(sv->dma_base))
		return PTR_ERR(sv->dma_base);

	sv->scq_base = devm_platform_ioremap_resource_byname(pdev, "base_SCQ");
	if (IS_ERR(sv->scq_base))
		sv->scq_base = NULL;

	sv->inner_base = devm_platform_ioremap_resource_byname(pdev, "inner_base");
	if (IS_ERR(sv->inner_base))
		sv->inner_base = NULL;

	sv->cam_main = devm_ioremap(&pdev->dev, 0x1a000000, 0x1000);
	sv->camsv_id = 4;
	of_property_read_u32(pdev->dev.of_node, "mediatek,camsv-id", &sv->camsv_id);
	sv->larb13 = devm_ioremap(&pdev->dev, 0x1a001000, 0x1000);
	sv->larb14 = devm_ioremap(&pdev->dev, 0x1a002000, 0x1000);
	sv->larb29 = devm_ioremap(&pdev->dev, 0x1a004000, 0x1000);
	sv->smi_disp = devm_ioremap(&pdev->dev, 0x1e801000, 0x1000);
	sv->smi_cv = devm_ioremap(&pdev->dev, 0x1b203000, 0x1000);
	sv->smi_c0 = devm_ioremap(&pdev->dev, 0x1a005000, 0x1000);
	sv->smi_c1 = devm_ioremap(&pdev->dev, 0x1a006000, 0x1000);

	sv->num_clks = devm_clk_bulk_get_all(&pdev->dev, &sv->clks);
	if (sv->num_clks < 0)
		return sv->num_clks;

	sv->done_irq = platform_get_irq(pdev, 0);
	if (sv->done_irq < 0)
		return sv->done_irq;

	ret = devm_request_irq(&pdev->dev, sv->done_irq, mtk_camsv_done_isr,
			       0, dev_name(&pdev->dev), sv);
	if (ret)
		return ret;

	sv->mdev.dev = &pdev->dev;
	strscpy(sv->mdev.driver_name, "mtk-seninf", sizeof(sv->mdev.driver_name));
	strscpy(sv->mdev.model, "mt6878-camsv", sizeof(sv->mdev.model));
	media_device_init(&sv->mdev);
	sv->v4l2_dev.mdev = &sv->mdev;

	ret = v4l2_device_register(&pdev->dev, &sv->v4l2_dev);
	if (ret)
		goto err_mdev;

	sv->queue.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	sv->queue.io_modes = VB2_MMAP | VB2_DMABUF | VB2_READ;
	sv->queue.drv_priv = sv;
	sv->queue.buf_struct_size = sizeof(struct mtk_camsv_buf);
	sv->queue.ops = &camsv_vb2_ops;
	sv->queue.mem_ops = &vb2_dma_contig_memops;
	sv->queue.timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
	sv->queue.lock = &sv->lock;
	sv->queue.dev = &pdev->dev;
	ret = vb2_queue_init(&sv->queue);
	if (ret)
		goto err_v4l2;

	sv->pad.flags = MEDIA_PAD_FL_SINK;
	ret = media_entity_pads_init(&sv->vdev.entity, 1, &sv->pad);
	if (ret)
		goto err_v4l2;

	strscpy(sv->vdev.name, "mt6878-camsv5", sizeof(sv->vdev.name));
	sv->vdev.fops = &camsv_fops;
	sv->vdev.ioctl_ops = &camsv_ioctl_ops;
	sv->vdev.release = video_device_release_empty;
	sv->vdev.v4l2_dev = &sv->v4l2_dev;
	sv->vdev.queue = &sv->queue;
	sv->vdev.lock = &sv->lock;
	sv->vdev.device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING |
			       V4L2_CAP_READWRITE | V4L2_CAP_IO_MC;
	video_set_drvdata(&sv->vdev, sv);

	ret = video_register_device(&sv->vdev, VFL_TYPE_VIDEO, -1);
	if (ret)
		goto err_entity;

	v4l2_async_nf_init(&sv->notifier, &sv->v4l2_dev);
	ep = fwnode_graph_get_next_endpoint(dev_fwnode(&pdev->dev), NULL);
	if (ep) {
		asc = v4l2_async_nf_add_fwnode_remote(&sv->notifier, ep,
						      struct v4l2_async_connection);
		fwnode_handle_put(ep);
		if (!IS_ERR(asc)) {
			sv->notifier.ops = &camsv_async_ops;
			ret = v4l2_async_nf_register(&sv->notifier);
			if (ret)
				dev_warn(&pdev->dev, "async_nf_register: %d\n", ret);
		}
	}

	ret = media_device_register(&sv->mdev);
	if (ret)
		goto err_video;

	platform_set_drvdata(pdev, sv);
	pm_runtime_enable(&pdev->dev);
	dev_info(&pdev->dev, "mt6878-camsv registered as %s\n",
		 video_device_node_name(&sv->vdev));
	return 0;

err_video:
	v4l2_async_nf_unregister(&sv->notifier);
	v4l2_async_nf_cleanup(&sv->notifier);
	video_unregister_device(&sv->vdev);
err_entity:
	media_entity_cleanup(&sv->vdev.entity);
err_v4l2:
	v4l2_device_unregister(&sv->v4l2_dev);
err_mdev:
	media_device_cleanup(&sv->mdev);
	return ret;
}

static void mtk_camsv_remove(struct platform_device *pdev)
{
	struct mtk_camsv *sv = platform_get_drvdata(pdev);

	pm_runtime_disable(&pdev->dev);
	v4l2_async_nf_unregister(&sv->notifier);
	v4l2_async_nf_cleanup(&sv->notifier);
	media_device_unregister(&sv->mdev);
	video_unregister_device(&sv->vdev);
	media_entity_cleanup(&sv->vdev.entity);
	v4l2_device_unregister(&sv->v4l2_dev);
	media_device_cleanup(&sv->mdev);
}

static const struct of_device_id mtk_camsv_of_match[] = {
	{ .compatible = "mediatek,mt6878-camsv" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, mtk_camsv_of_match);

static struct platform_driver mtk_camsv_driver = {
	.probe = mtk_camsv_probe,
	.remove = mtk_camsv_remove,
	.driver = {
		.name = "mt6878-camsv",
		.of_match_table = mtk_camsv_of_match,
	},
};
module_platform_driver(mtk_camsv_driver);

MODULE_DESCRIPTION("MediaTek MT6878 CAMSV5 V4L2 capture driver");
MODULE_LICENSE("GPL");
