// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright 2004-2007 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright 2008 Sascha Hauer, kernel@pengutronix.de
 */

#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/rawnand.h>
#include <linux/mtd/partitions.h>
#include <linux/interrupt.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/completion.h>
#include <linux/of.h>
#include <linux/bitfield.h>
#include <linux/iopoll.h>
#include <linux/log2.h>
#include <linux/sizes.h>

#define DRIVER_NAME "mxc_nand"

/* Addresses for NFC registers */
#define NFC_V1_V2_BUF_SIZE		(host->regs + 0x00)
#define NFC_V1_V2_BUF_ADDR		(host->regs + 0x04)
#define NFC_V1_V2_FLASH_ADDR		(host->regs + 0x06)
#define NFC_V1_V2_FLASH_CMD		(host->regs + 0x08)
#define NFC_V1_V2_CONFIG		(host->regs + 0x0a)
#define NFC_V1_V2_ECC_STATUS_RESULT	(host->regs + 0x0c)
#define NFC_V1_V2_RSLTMAIN_AREA		(host->regs + 0x0e)
#define NFC_V21_RSLTSPARE_AREA		(host->regs + 0x10)
#define NFC_V1_V2_WRPROT		(host->regs + 0x12)
#define NFC_V1_UNLOCKSTART_BLKADDR	(host->regs + 0x14)
#define NFC_V1_UNLOCKEND_BLKADDR	(host->regs + 0x16)
#define NFC_V21_UNLOCKSTART_BLKADDR0	(host->regs + 0x20)
#define NFC_V21_UNLOCKSTART_BLKADDR1	(host->regs + 0x24)
#define NFC_V21_UNLOCKSTART_BLKADDR2	(host->regs + 0x28)
#define NFC_V21_UNLOCKSTART_BLKADDR3	(host->regs + 0x2c)
#define NFC_V21_UNLOCKEND_BLKADDR0	(host->regs + 0x22)
#define NFC_V21_UNLOCKEND_BLKADDR1	(host->regs + 0x26)
#define NFC_V21_UNLOCKEND_BLKADDR2	(host->regs + 0x2a)
#define NFC_V21_UNLOCKEND_BLKADDR3	(host->regs + 0x2e)
#define NFC_V1_V2_NF_WRPRST		(host->regs + 0x18)
#define NFC_V1_V2_CONFIG1		(host->regs + 0x1a)
#define NFC_V1_V2_CONFIG2		(host->regs + 0x1c)

#define NFC_V1_V2_ECC_STATUS_RESULT_ERM GENMASK(3, 2)

#define NFC_V2_CONFIG1_ECC_MODE_4	(1 << 0)
#define NFC_V1_V2_CONFIG1_SP_EN		(1 << 2)
#define NFC_V1_V2_CONFIG1_ECC_EN	(1 << 3)
#define NFC_V1_V2_CONFIG1_INT_MSK	(1 << 4)
#define NFC_V1_V2_CONFIG1_BIG		(1 << 5)
#define NFC_V1_V2_CONFIG1_RST		(1 << 6)
#define NFC_V1_V2_CONFIG1_CE		(1 << 7)
#define NFC_V2_CONFIG1_ONE_CYCLE	(1 << 8)
#define NFC_V2_CONFIG1_PPB(x)		(((x) & 0x3) << 9)
#define NFC_V2_CONFIG1_FP_INT		(1 << 11)

#define NFC_V1_V2_CONFIG2_INT		(1 << 15)

/*
 * Operation modes for the NFC. Valid for v1, v2 and v3
 * type controllers.
 */
#define NFC_CMD				(1 << 0)
#define NFC_ADDR			(1 << 1)
#define NFC_INPUT			(1 << 2)
#define NFC_OUTPUT			(1 << 3)
#define NFC_ID				(1 << 4)
#define NFC_STATUS			(1 << 5)

#define NFC_V3_FLASH_CMD		(host->regs_axi + 0x00)
#define NFC_V3_FLASH_ADDR0		(host->regs_axi + 0x04)
#define NFC_V3_FLASH_ADDR8		(host->regs_axi + 0x24)

#define NFC_V3_CONFIG1			(host->regs_axi + 0x34)
#define NFC_V3_CONFIG1_SP_EN		(1 << 0)
#define NFC_V3_CONFIG1_RBA(x)		(((x) & 0x7 ) << 4)
#define NFC_V3_CONFIG1_ACTIVE_CS(x)	(((x) & 0x7) << 12)

#define NFC_V3_ECC_STATUS_RESULT	(host->regs_axi + 0x38)

#define NFC_V3_LAUNCH			(host->regs_axi + 0x40)
#define NFC_V3_LAUNCH_AUTO_PROG		(1 << 6)
#define NFC_V3_LAUNCH_AUTO_READ		(1 << 7)
#define NFC_V3_LAUNCH_AUTO_ERASE	(1 << 9)
#define NFC_V3_LAUNCH_AUTO_STATE	(1 << 12)

#define NFC_V3_WRPROT			(host->regs_ip + 0x0)
#define NFC_V3_WRPROT_LOCK_TIGHT	(1 << 0)
#define NFC_V3_WRPROT_LOCK		(1 << 1)
#define NFC_V3_WRPROT_UNLOCK		(1 << 2)
#define NFC_V3_WRPROT_BLS_UNLOCK	(2 << 6)

#define NFC_V3_WRPROT_UNLOCK_BLK_ADD0   (host->regs_ip + 0x04)

#define NFC_V3_CONFIG2			(host->regs_ip + 0x24)
#define NFC_V3_CONFIG2_PS_512			(0 << 0)
#define NFC_V3_CONFIG2_PS_2048			(1 << 0)
#define NFC_V3_CONFIG2_PS_4096			(2 << 0)
#define NFC_V3_CONFIG2_ONE_CYCLE		(1 << 2)
#define NFC_V3_CONFIG2_ECC_EN			(1 << 3)
#define NFC_V3_CONFIG2_2CMD_PHASES		(1 << 4)
#define NFC_V3_CONFIG2_NUM_ADDR_PHASE0		(1 << 5)
#define NFC_V3_CONFIG2_ECC_MODE_8		(1 << 6)
#define NFC_V3_CONFIG2_PPB(x, shift)		(((x) & 0x3) << shift)
#define NFC_V3_CONFIG2_NUM_ADDR_PHASE1(x)	(((x) & 0x3) << 12)
#define NFC_V3_CONFIG2_INT_MSK			(1 << 15)
#define NFC_V3_CONFIG2_ST_CMD(x)		(((x) & 0xff) << 24)
#define NFC_V3_CONFIG2_SPAS(x)			(((x) & 0xff) << 16)

#define NFC_V3_CONFIG3				(host->regs_ip + 0x28)
#define NFC_V3_CONFIG3_ADD_OP(x)		(((x) & 0x3) << 0)
#define NFC_V3_CONFIG3_FW8			(1 << 3)
#define NFC_V3_CONFIG3_SBB(x)			(((x) & 0x7) << 8)
#define NFC_V3_CONFIG3_NUM_OF_DEVICES(x)	(((x) & 0x7) << 12)
#define NFC_V3_CONFIG3_RBB_MODE			(1 << 15)
#define NFC_V3_CONFIG3_FMP(x)			(((x) & 0xf) << 16)
#define NFC_V3_CONFIG3_NO_SDMA			(1 << 20)

#define NFC_V3_IPC			(host->regs_ip + 0x2C)
#define NFC_V3_IPC_CREQ			(1 << 0)
#define NFC_V3_IPC_RB			(1 << 28)
#define NFC_V3_IPC_AUTO_PROG_DONE	(1 << 30)
#define NFC_V3_IPC_INT			(1 << 31)

#define NFC_V3_DELAY_LINE		(host->regs_ip + 0x34)

struct mxc_nand_host;

struct mxc_nand_devtype_data {
	void (*preset)(struct mtd_info *);
	int (*read_page)(struct nand_chip *chip);
	void (*send_cmd)(struct mxc_nand_host *, uint16_t, int);
	void (*send_addr)(struct mxc_nand_host *, uint16_t, int);
	void (*send_page)(struct mtd_info *, unsigned int);
	void (*send_read_id)(struct mxc_nand_host *);
	uint16_t (*get_dev_status)(struct mxc_nand_host *);
	int (*check_int)(struct mxc_nand_host *);
	void (*irq_control)(struct mxc_nand_host *, int);
	u32 (*get_ecc_status)(struct nand_chip *);
	const struct mtd_ooblayout_ops *ooblayout;
	void (*select_chip)(struct nand_chip *chip, int cs);
	int (*setup_interface)(struct nand_chip *chip, int csline,
			       const struct nand_interface_config *conf);
	void (*enable_hwecc)(struct nand_chip *chip, bool enable);

	/*
	 * On i.MX21 the CONFIG2:INT bit cannot be read if interrupts are masked
	 * (CONFIG1:INT_MSK is set). To handle this the driver uses
	 * enable_irq/disable_irq_nosync instead of CONFIG1:INT_MSK
	 */
	int irqpending_quirk;
	int needs_ip;

	size_t regs_offset;
	size_t spare0_offset;
	size_t axi_offset;

	int spare_len;
	int eccbytes;
	int eccsize;
	int ppb_shift;
};

struct mxc_nand_host {
	struct nand_chip	nand;
	struct device		*dev;

	void __iomem		*spare0;
	void __iomem		*main_area0;

	void __iomem		*base;
	void __iomem		*regs;
	void __iomem		*regs_axi;
	void __iomem		*regs_ip;
	int			status_request;
	struct clk		*clk;
	int			clk_act;
	int			irq;
	int			eccsize;
	int			used_oobsize;
	int			active_cs;
	unsigned int		ecc_stats_v1;

	/* Sharp NetWalker "page striping" (two CS presented as one chip) */
	bool			stripe;
	bool			stripe_active;
	bool			stripe_wr;		/* write window valid */
	int			stripe_wr_first;	/* logical blocks */
	int			stripe_wr_end;		/* exclusive */
	u32			stripe_wr_dt[2];	/* DT offset, size */
	u8			*stripe_wbuf;
	int			(*stripe_core_write_oob)(struct mtd_info *mtd,
					loff_t to, struct mtd_oob_ops *ops);

	struct completion	op_completion;

	void			*data_buf;

	const struct mxc_nand_devtype_data *devtype_data;
};

static const char * const part_probes[] = {
	"cmdlinepart", "RedBoot", "ofpart", NULL };

static void memcpy32_fromio(void *trg, const void __iomem  *src, size_t size)
{
	int i;
	u32 *t = trg;
	const __iomem u32 *s = src;

	for (i = 0; i < (size >> 2); i++)
		*t++ = __raw_readl(s++);
}

static void memcpy16_fromio(void *trg, const void __iomem  *src, size_t size)
{
	int i;
	u16 *t = trg;
	const __iomem u16 *s = src;

	/* We assume that src (IO) is always 32bit aligned */
	if (PTR_ALIGN(trg, 4) == trg && IS_ALIGNED(size, 4)) {
		memcpy32_fromio(trg, src, size);
		return;
	}

	for (i = 0; i < (size >> 1); i++)
		*t++ = __raw_readw(s++);
}

static inline void memcpy32_toio(void __iomem *trg, const void *src, int size)
{
	/* __iowrite32_copy use 32bit size values so divide by 4 */
	__iowrite32_copy(trg, src, size / 4);
}

static void memcpy16_toio(void __iomem *trg, const void *src, int size)
{
	int i;
	__iomem u16 *t = trg;
	const u16 *s = src;

	/* We assume that trg (IO) is always 32bit aligned */
	if (PTR_ALIGN(src, 4) == src && IS_ALIGNED(size, 4)) {
		memcpy32_toio(trg, src, size);
		return;
	}

	for (i = 0; i < (size >> 1); i++)
		__raw_writew(*s++, t++);
}

/*
 * The controller splits a page into data chunks of 512 bytes + partial oob.
 * There are writesize / 512 such chunks, the size of the partial oob parts is
 * oobsize / #chunks rounded down to a multiple of 2. The last oob chunk then
 * contains additionally the byte lost by rounding (if any).
 * This function handles the needed shuffling between host->data_buf (which
 * holds a page in natural order, i.e. writesize bytes data + oobsize bytes
 * spare) and the NFC buffer.
 */
static void copy_spare(struct mtd_info *mtd, bool bfrom, void *buf)
{
	struct nand_chip *this = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(this);
	u16 i, oob_chunk_size;
	u16 num_chunks = mtd->writesize / 512;

	u8 *d = buf;
	u8 __iomem *s = host->spare0;
	u16 sparebuf_size = host->devtype_data->spare_len;

	/* size of oob chunk for all but possibly the last one */
	oob_chunk_size = (host->used_oobsize / num_chunks) & ~1;

	if (bfrom) {
		for (i = 0; i < num_chunks - 1; i++)
			memcpy16_fromio(d + i * oob_chunk_size,
					s + i * sparebuf_size,
					oob_chunk_size);

		/* the last chunk */
		memcpy16_fromio(d + i * oob_chunk_size,
				s + i * sparebuf_size,
				host->used_oobsize - i * oob_chunk_size);
	} else {
		for (i = 0; i < num_chunks - 1; i++)
			memcpy16_toio(&s[i * sparebuf_size],
				      &d[i * oob_chunk_size],
				      oob_chunk_size);

		/* the last chunk */
		memcpy16_toio(&s[i * sparebuf_size],
			      &d[i * oob_chunk_size],
			      host->used_oobsize - i * oob_chunk_size);
	}
}

static int check_int_v3(struct mxc_nand_host *host)
{
	uint32_t tmp;

	tmp = readl(NFC_V3_IPC);
	if (!(tmp & NFC_V3_IPC_INT))
		return 0;

	tmp &= ~NFC_V3_IPC_INT;
	writel(tmp, NFC_V3_IPC);

	return 1;
}

static int check_int_v1_v2(struct mxc_nand_host *host)
{
	uint32_t tmp;

	tmp = readw(NFC_V1_V2_CONFIG2);
	if (!(tmp & NFC_V1_V2_CONFIG2_INT))
		return 0;

	if (!host->devtype_data->irqpending_quirk)
		writew(tmp & ~NFC_V1_V2_CONFIG2_INT, NFC_V1_V2_CONFIG2);

	return 1;
}

static void irq_control_v1_v2(struct mxc_nand_host *host, int activate)
{
	uint16_t tmp;

	tmp = readw(NFC_V1_V2_CONFIG1);

	if (activate)
		tmp &= ~NFC_V1_V2_CONFIG1_INT_MSK;
	else
		tmp |= NFC_V1_V2_CONFIG1_INT_MSK;

	writew(tmp, NFC_V1_V2_CONFIG1);
}

static void irq_control_v3(struct mxc_nand_host *host, int activate)
{
	uint32_t tmp;

	tmp = readl(NFC_V3_CONFIG2);

	if (activate)
		tmp &= ~NFC_V3_CONFIG2_INT_MSK;
	else
		tmp |= NFC_V3_CONFIG2_INT_MSK;

	writel(tmp, NFC_V3_CONFIG2);
}

static void irq_control(struct mxc_nand_host *host, int activate)
{
	if (host->devtype_data->irqpending_quirk) {
		if (activate)
			enable_irq(host->irq);
		else
			disable_irq_nosync(host->irq);
	} else {
		host->devtype_data->irq_control(host, activate);
	}
}

static u32 get_ecc_status_v1(struct nand_chip *chip)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	unsigned int ecc_stats, max_bitflips = 0;
	int no_subpages, i;

	no_subpages = mtd->writesize >> 9;

	ecc_stats = host->ecc_stats_v1;

	for (i = 0; i < no_subpages; i++) {
		switch (ecc_stats & 0x3) {
		case 0:
		default:
			break;
		case 1:
			mtd->ecc_stats.corrected++;
			max_bitflips = 1;
			break;
		case 2:
			mtd->ecc_stats.failed++;
			break;
		}

		ecc_stats >>= 2;
	}

	return max_bitflips;
}

static u32 get_ecc_status_v2_v3(struct nand_chip *chip, unsigned int ecc_stat)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	u8 ecc_bit_mask, err_limit;
	unsigned int max_bitflips = 0;
	int no_subpages, err;

	ecc_bit_mask = (host->eccsize == 4) ? 0x7 : 0xf;
	err_limit = (host->eccsize == 4) ? 0x4 : 0x8;

	no_subpages = mtd->writesize >> 9;

	do {
		err = ecc_stat & ecc_bit_mask;
		if (err > err_limit) {
			mtd->ecc_stats.failed++;
		} else {
			mtd->ecc_stats.corrected += err;
			max_bitflips = max_t(unsigned int, max_bitflips, err);
		}

		ecc_stat >>= 4;
	} while (--no_subpages);

	return max_bitflips;
}

static u32 get_ecc_status_v2(struct nand_chip *chip)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);

	u32 ecc_stat = readl(NFC_V1_V2_ECC_STATUS_RESULT);

	return get_ecc_status_v2_v3(chip, ecc_stat);
}

static u32 get_ecc_status_v3(struct nand_chip *chip)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);

	u32 ecc_stat = readl(NFC_V3_ECC_STATUS_RESULT);

	return get_ecc_status_v2_v3(chip, ecc_stat);
}

static irqreturn_t mxc_nfc_irq(int irq, void *dev_id)
{
	struct mxc_nand_host *host = dev_id;

	if (!host->devtype_data->check_int(host))
		return IRQ_NONE;

	irq_control(host, 0);

	complete(&host->op_completion);

	return IRQ_HANDLED;
}

/* This function polls the NANDFC to wait for the basic operation to
 * complete by checking the INT bit of config2 register.
 */
static int wait_op_done(struct mxc_nand_host *host, int useirq)
{
	int ret = 0;

	/*
	 * If operation is already complete, don't bother to setup an irq or a
	 * loop.
	 */
	if (host->devtype_data->check_int(host))
		return 0;

	if (useirq) {
		unsigned long time_left;

		reinit_completion(&host->op_completion);

		irq_control(host, 1);

		time_left = wait_for_completion_timeout(&host->op_completion, HZ);
		if (!time_left && !host->devtype_data->check_int(host)) {
			dev_dbg(host->dev, "timeout waiting for irq\n");
			ret = -ETIMEDOUT;
		}
	} else {
		int max_retries = 8000;
		int done;

		do {
			udelay(1);

			done = host->devtype_data->check_int(host);
			if (done)
				break;

		} while (--max_retries);

		if (!done) {
			dev_dbg(host->dev, "timeout polling for completion\n");
			ret = -ETIMEDOUT;
		}
	}

	WARN_ONCE(ret < 0, "timeout! useirq=%d\n", useirq);

	return ret;
}

static void send_cmd_v3(struct mxc_nand_host *host, uint16_t cmd, int useirq)
{
	/* fill command */
	writel(cmd, NFC_V3_FLASH_CMD);

	/* send out command */
	writel(NFC_CMD, NFC_V3_LAUNCH);

	/* Wait for operation to complete */
	wait_op_done(host, useirq);
}

/* This function issues the specified command to the NAND device and
 * waits for completion. */
static void send_cmd_v1_v2(struct mxc_nand_host *host, uint16_t cmd, int useirq)
{
	dev_dbg(host->dev, "send_cmd(host, 0x%x, %d)\n", cmd, useirq);

	writew(cmd, NFC_V1_V2_FLASH_CMD);
	writew(NFC_CMD, NFC_V1_V2_CONFIG2);

	if (host->devtype_data->irqpending_quirk && (cmd == NAND_CMD_RESET)) {
		int max_retries = 100;
		/* Reset completion is indicated by NFC_CONFIG2 */
		/* being set to 0 */
		while (max_retries-- > 0) {
			if (readw(NFC_V1_V2_CONFIG2) == 0) {
				break;
			}
			udelay(1);
		}
		if (max_retries < 0)
			dev_dbg(host->dev, "%s: RESET failed\n", __func__);
	} else {
		/* Wait for operation to complete */
		wait_op_done(host, useirq);
	}
}

static void send_addr_v3(struct mxc_nand_host *host, uint16_t addr, int islast)
{
	/* fill address */
	writel(addr, NFC_V3_FLASH_ADDR0);

	/* send out address */
	writel(NFC_ADDR, NFC_V3_LAUNCH);

	wait_op_done(host, 0);
}

/* This function sends an address (or partial address) to the
 * NAND device. The address is used to select the source/destination for
 * a NAND command. */
static void send_addr_v1_v2(struct mxc_nand_host *host, uint16_t addr, int islast)
{
	dev_dbg(host->dev, "send_addr(host, 0x%x %d)\n", addr, islast);

	writew(addr, NFC_V1_V2_FLASH_ADDR);
	writew(NFC_ADDR, NFC_V1_V2_CONFIG2);

	/* Wait for operation to complete */
	wait_op_done(host, islast);
}

static void send_page_v3(struct mtd_info *mtd, unsigned int ops)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(nand_chip);
	uint32_t tmp;

	tmp = readl(NFC_V3_CONFIG1);
	tmp &= ~(7 << 4);
	writel(tmp, NFC_V3_CONFIG1);

	/* transfer data from NFC ram to nand */
	writel(ops, NFC_V3_LAUNCH);

	wait_op_done(host, false);
}

static void send_page_v2(struct mtd_info *mtd, unsigned int ops)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(nand_chip);

	/* NANDFC buffer 0 is used for page read/write */
	writew(host->active_cs << 4, NFC_V1_V2_BUF_ADDR);

	writew(ops, NFC_V1_V2_CONFIG2);

	/* Wait for operation to complete */
	wait_op_done(host, true);
}

static void send_page_v1(struct mtd_info *mtd, unsigned int ops)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(nand_chip);
	int bufs, i;

	if (mtd->writesize > 512)
		bufs = 4;
	else
		bufs = 1;

	for (i = 0; i < bufs; i++) {

		/* NANDFC buffer 0 is used for page read/write */
		writew((host->active_cs << 4) | i, NFC_V1_V2_BUF_ADDR);

		writew(ops, NFC_V1_V2_CONFIG2);

		/* Wait for operation to complete */
		wait_op_done(host, true);
	}
}

static void send_read_id_v3(struct mxc_nand_host *host)
{
	/* Read ID into main buffer */
	writel(NFC_ID, NFC_V3_LAUNCH);

	wait_op_done(host, true);

	memcpy32_fromio(host->data_buf, host->main_area0, 16);
}

/* Request the NANDFC to perform a read of the NAND device ID. */
static void send_read_id_v1_v2(struct mxc_nand_host *host)
{
	/* NANDFC buffer 0 is used for device ID output */
	writew(host->active_cs << 4, NFC_V1_V2_BUF_ADDR);

	writew(NFC_ID, NFC_V1_V2_CONFIG2);

	/* Wait for operation to complete */
	wait_op_done(host, true);

	memcpy32_fromio(host->data_buf, host->main_area0, 16);
}

static uint16_t get_dev_status_v3(struct mxc_nand_host *host)
{
	writew(NFC_STATUS, NFC_V3_LAUNCH);
	wait_op_done(host, true);

	return readl(NFC_V3_CONFIG1) >> 16;
}

/* This function requests the NANDFC to perform a read of the
 * NAND device status and returns the current status. */
static uint16_t get_dev_status_v1_v2(struct mxc_nand_host *host)
{
	void __iomem *main_buf = host->main_area0;
	uint32_t store;
	uint16_t ret;

	writew(host->active_cs << 4, NFC_V1_V2_BUF_ADDR);

	/*
	 * The device status is stored in main_area0. To
	 * prevent corruption of the buffer save the value
	 * and restore it afterwards.
	 */
	store = readl(main_buf);

	writew(NFC_STATUS, NFC_V1_V2_CONFIG2);
	wait_op_done(host, true);

	ret = readw(main_buf);

	writel(store, main_buf);

	return ret;
}

static void mxc_nand_enable_hwecc_v1_v2(struct nand_chip *chip, bool enable)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	uint16_t config1;

	if (chip->ecc.engine_type != NAND_ECC_ENGINE_TYPE_ON_HOST)
		return;

	config1 = readw(NFC_V1_V2_CONFIG1);

	if (enable)
		config1 |= NFC_V1_V2_CONFIG1_ECC_EN;
	else
		config1 &= ~NFC_V1_V2_CONFIG1_ECC_EN;

	writew(config1, NFC_V1_V2_CONFIG1);
}

static void mxc_nand_enable_hwecc_v3(struct nand_chip *chip, bool enable)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	uint32_t config2;

	if (chip->ecc.engine_type != NAND_ECC_ENGINE_TYPE_ON_HOST)
		return;

	config2 = readl(NFC_V3_CONFIG2);

	if (enable)
		config2 |= NFC_V3_CONFIG2_ECC_EN;
	else
		config2 &= ~NFC_V3_CONFIG2_ECC_EN;

	writel(config2, NFC_V3_CONFIG2);
}

static int mxc_nand_read_page_v1(struct nand_chip *chip)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int no_subpages;
	int i;
	unsigned int ecc_stats = 0;

	if (mtd->writesize)
		no_subpages = mtd->writesize >> 9;
	else
		/* READ PARAMETER PAGE is called when mtd->writesize is not yet set */
		no_subpages = 1;

	for (i = 0; i < no_subpages; i++) {
		/* NANDFC buffer 0 is used for page read/write */
		writew((host->active_cs << 4) | i, NFC_V1_V2_BUF_ADDR);

		writew(NFC_OUTPUT, NFC_V1_V2_CONFIG2);

		/* Wait for operation to complete */
		wait_op_done(host, true);

		ecc_stats |= FIELD_GET(NFC_V1_V2_ECC_STATUS_RESULT_ERM,
				       readw(NFC_V1_V2_ECC_STATUS_RESULT)) << i * 2;
	}

	host->ecc_stats_v1 = ecc_stats;

	return 0;
}

static int mxc_nand_read_page_v2_v3(struct nand_chip *chip)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);

	host->devtype_data->send_page(mtd, NFC_OUTPUT);

	return 0;
}

static int mxc_nand_read_page(struct nand_chip *chip, uint8_t *buf,
			      int oob_required, int page)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int ret;

	host->devtype_data->enable_hwecc(chip, true);

	ret = nand_read_page_op(chip, page, 0, buf, mtd->writesize);

	host->devtype_data->enable_hwecc(chip, false);

	if (ret)
		return ret;

	if (oob_required)
		copy_spare(mtd, true, chip->oob_poi);

	return host->devtype_data->get_ecc_status(chip);
}

static int mxc_nand_read_page_raw(struct nand_chip *chip, uint8_t *buf,
				  int oob_required, int page)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	int ret;

	ret = nand_read_page_op(chip, page, 0, buf, mtd->writesize);
	if (ret)
		return ret;

	if (oob_required)
		copy_spare(mtd, true, chip->oob_poi);

	return 0;
}

static int mxc_nand_read_oob(struct nand_chip *chip, int page)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int ret;

	ret = nand_read_page_op(chip, page, 0, host->data_buf, mtd->writesize);
	if (ret)
		return ret;

	copy_spare(mtd, true, chip->oob_poi);

	return 0;
}

static int mxc_nand_write_page_ecc(struct nand_chip *chip, const uint8_t *buf,
				   int oob_required, int page)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int ret;

	copy_spare(mtd, false, chip->oob_poi);

	host->devtype_data->enable_hwecc(chip, true);

	ret = nand_prog_page_op(chip, page, 0, buf, mtd->writesize);

	host->devtype_data->enable_hwecc(chip, false);

	return ret;
}

static int mxc_nand_write_page_raw(struct nand_chip *chip, const uint8_t *buf,
				   int oob_required, int page)
{
	struct mtd_info *mtd = nand_to_mtd(chip);

	copy_spare(mtd, false, chip->oob_poi);

	return nand_prog_page_op(chip, page, 0, buf, mtd->writesize);
}

static int mxc_nand_write_oob(struct nand_chip *chip, int page)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);

	memset(host->data_buf, 0xff, mtd->writesize);
	copy_spare(mtd, false, chip->oob_poi);

	return nand_prog_page_op(chip, page, 0, host->data_buf, mtd->writesize);
}

/* This function is used by upper layer for select and
 * deselect of the NAND chip */
static void mxc_nand_select_chip_v1_v3(struct nand_chip *nand_chip, int chip)
{
	struct mxc_nand_host *host = nand_get_controller_data(nand_chip);

	if (chip == -1) {
		/* Disable the NFC clock */
		if (host->clk_act) {
			clk_disable_unprepare(host->clk);
			host->clk_act = 0;
		}
		return;
	}

	if (!host->clk_act) {
		/* Enable the NFC clock */
		clk_prepare_enable(host->clk);
		host->clk_act = 1;
	}
}

static void mxc_nand_select_chip_v2(struct nand_chip *nand_chip, int chip)
{
	struct mxc_nand_host *host = nand_get_controller_data(nand_chip);

	if (chip == -1) {
		/* Disable the NFC clock */
		if (host->clk_act) {
			clk_disable_unprepare(host->clk);
			host->clk_act = 0;
		}
		return;
	}

	if (!host->clk_act) {
		/* Enable the NFC clock */
		clk_prepare_enable(host->clk);
		host->clk_act = 1;
	}

	host->active_cs = chip;
	writew(host->active_cs << 4, NFC_V1_V2_BUF_ADDR);
}

#define MXC_V1_ECCBYTES		5

static int mxc_v1_ooblayout_ecc(struct mtd_info *mtd, int section,
				struct mtd_oob_region *oobregion)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);

	if (section >= nand_chip->ecc.steps)
		return -ERANGE;

	oobregion->offset = (section * 16) + 6;
	oobregion->length = MXC_V1_ECCBYTES;

	return 0;
}

static int mxc_v1_ooblayout_free(struct mtd_info *mtd, int section,
				 struct mtd_oob_region *oobregion)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);

	if (section > nand_chip->ecc.steps)
		return -ERANGE;

	if (!section) {
		if (mtd->writesize <= 512) {
			oobregion->offset = 0;
			oobregion->length = 5;
		} else {
			oobregion->offset = 2;
			oobregion->length = 4;
		}
	} else {
		oobregion->offset = ((section - 1) * 16) + MXC_V1_ECCBYTES + 6;
		if (section < nand_chip->ecc.steps)
			oobregion->length = (section * 16) + 6 -
					    oobregion->offset;
		else
			oobregion->length = mtd->oobsize - oobregion->offset;
	}

	return 0;
}

static const struct mtd_ooblayout_ops mxc_v1_ooblayout_ops = {
	.ecc = mxc_v1_ooblayout_ecc,
	.free = mxc_v1_ooblayout_free,
};

static int mxc_v2_ooblayout_ecc(struct mtd_info *mtd, int section,
				struct mtd_oob_region *oobregion)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);
	int stepsize = nand_chip->ecc.bytes == 9 ? 16 : 26;

	if (section >= nand_chip->ecc.steps)
		return -ERANGE;

	oobregion->offset = (section * stepsize) + 7;
	oobregion->length = nand_chip->ecc.bytes;

	return 0;
}

static int mxc_v2_ooblayout_free(struct mtd_info *mtd, int section,
				 struct mtd_oob_region *oobregion)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);
	int stepsize = nand_chip->ecc.bytes == 9 ? 16 : 26;

	if (section >= nand_chip->ecc.steps)
		return -ERANGE;

	if (!section) {
		if (mtd->writesize <= 512) {
			oobregion->offset = 0;
			oobregion->length = 5;
		} else {
			oobregion->offset = 2;
			oobregion->length = 4;
		}
	} else {
		oobregion->offset = section * stepsize;
		oobregion->length = 7;
	}

	return 0;
}

static const struct mtd_ooblayout_ops mxc_v2_ooblayout_ops = {
	.ecc = mxc_v2_ooblayout_ecc,
	.free = mxc_v2_ooblayout_free,
};

/*
 * v2 and v3 type controllers can do 4bit or 8bit ecc depending
 * on how much oob the nand chip has. For 8bit ecc we need at least
 * 26 bytes of oob data per 512 byte block.
 */
static int get_eccsize(struct mtd_info *mtd)
{
	int oobbytes_per_512 = 0;

	oobbytes_per_512 = mtd->oobsize * 512 / mtd->writesize;

	if (oobbytes_per_512 < 26)
		return 4;
	else
		return 8;
}

static void preset_v1(struct mtd_info *mtd)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(nand_chip);
	uint16_t config1 = 0;

	if (nand_chip->ecc.engine_type == NAND_ECC_ENGINE_TYPE_ON_HOST &&
	    mtd->writesize)
		config1 |= NFC_V1_V2_CONFIG1_ECC_EN;

	if (!host->devtype_data->irqpending_quirk)
		config1 |= NFC_V1_V2_CONFIG1_INT_MSK;

	host->eccsize = 1;

	writew(config1, NFC_V1_V2_CONFIG1);
	/* preset operation */

	/* Unlock the internal RAM Buffer */
	writew(0x2, NFC_V1_V2_CONFIG);

	/* Blocks to be unlocked */
	writew(0x0, NFC_V1_UNLOCKSTART_BLKADDR);
	writew(0xffff, NFC_V1_UNLOCKEND_BLKADDR);

	/* Unlock Block Command for given address range */
	writew(0x4, NFC_V1_V2_WRPROT);
}

static int mxc_nand_v2_setup_interface(struct nand_chip *chip, int csline,
				       const struct nand_interface_config *conf)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int tRC_min_ns, tRC_ps, ret;
	unsigned long rate, rate_round;
	const struct nand_sdr_timings *timings;
	u16 config1;

	timings = nand_get_sdr_timings(conf);
	if (IS_ERR(timings))
		return -ENOTSUPP;

	config1 = readw(NFC_V1_V2_CONFIG1);

	tRC_min_ns = timings->tRC_min / 1000;
	rate = 1000000000 / tRC_min_ns;

	/*
	 * For tRC < 30ns we have to use EDO mode. In this case the controller
	 * does one access per clock cycle. Otherwise the controller does one
	 * access in two clock cycles, thus we have to double the rate to the
	 * controller.
	 */
	if (tRC_min_ns < 30) {
		rate_round = clk_round_rate(host->clk, rate);
		config1 |= NFC_V2_CONFIG1_ONE_CYCLE;
		tRC_ps = 1000000000 / (rate_round / 1000);
	} else {
		rate *= 2;
		rate_round = clk_round_rate(host->clk, rate);
		config1 &= ~NFC_V2_CONFIG1_ONE_CYCLE;
		tRC_ps = 1000000000 / (rate_round / 1000 / 2);
	}

	/*
	 * The timing values compared against are from the i.MX25 Automotive
	 * datasheet, Table 50. NFC Timing Parameters
	 */
	if (timings->tCLS_min > tRC_ps - 1000 ||
	    timings->tCLH_min > tRC_ps - 2000 ||
	    timings->tCS_min > tRC_ps - 1000 ||
	    timings->tCH_min > tRC_ps - 2000 ||
	    timings->tWP_min > tRC_ps - 1500 ||
	    timings->tALS_min > tRC_ps ||
	    timings->tALH_min > tRC_ps - 3000 ||
	    timings->tDS_min > tRC_ps ||
	    timings->tDH_min > tRC_ps - 5000 ||
	    timings->tWC_min > 2 * tRC_ps ||
	    timings->tWH_min > tRC_ps - 2500 ||
	    timings->tRR_min > 6 * tRC_ps ||
	    timings->tRP_min > 3 * tRC_ps / 2 ||
	    timings->tRC_min > 2 * tRC_ps ||
	    timings->tREH_min > (tRC_ps / 2) - 2500) {
		dev_dbg(host->dev, "Timing out of bounds\n");
		return -EINVAL;
	}

	if (csline == NAND_DATA_IFACE_CHECK_ONLY)
		return 0;

	ret = clk_set_rate(host->clk, rate);
	if (ret)
		return ret;

	writew(config1, NFC_V1_V2_CONFIG1);

	dev_dbg(host->dev, "Setting rate to %ldHz, %s mode\n", rate_round,
		config1 & NFC_V2_CONFIG1_ONE_CYCLE ? "One cycle (EDO)" :
		"normal");

	return 0;
}

static void preset_v2(struct mtd_info *mtd)
{
	struct nand_chip *nand_chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(nand_chip);
	uint16_t config1 = 0;

	config1 |= NFC_V2_CONFIG1_FP_INT;

	if (!host->devtype_data->irqpending_quirk)
		config1 |= NFC_V1_V2_CONFIG1_INT_MSK;

	if (mtd->writesize) {
		uint16_t pages_per_block = mtd->erasesize / mtd->writesize;

		if (nand_chip->ecc.engine_type == NAND_ECC_ENGINE_TYPE_ON_HOST)
			config1 |= NFC_V1_V2_CONFIG1_ECC_EN;

		host->eccsize = get_eccsize(mtd);
		if (host->eccsize == 4)
			config1 |= NFC_V2_CONFIG1_ECC_MODE_4;

		config1 |= NFC_V2_CONFIG1_PPB(ffs(pages_per_block) - 6);
	} else {
		host->eccsize = 1;
	}

	writew(config1, NFC_V1_V2_CONFIG1);
	/* preset operation */

	/* spare area size in 16-bit half-words */
	writew(mtd->oobsize / 2, NFC_V21_RSLTSPARE_AREA);

	/* Unlock the internal RAM Buffer */
	writew(0x2, NFC_V1_V2_CONFIG);

	/* Blocks to be unlocked */
	writew(0x0, NFC_V21_UNLOCKSTART_BLKADDR0);
	writew(0x0, NFC_V21_UNLOCKSTART_BLKADDR1);
	writew(0x0, NFC_V21_UNLOCKSTART_BLKADDR2);
	writew(0x0, NFC_V21_UNLOCKSTART_BLKADDR3);
	writew(0xffff, NFC_V21_UNLOCKEND_BLKADDR0);
	writew(0xffff, NFC_V21_UNLOCKEND_BLKADDR1);
	writew(0xffff, NFC_V21_UNLOCKEND_BLKADDR2);
	writew(0xffff, NFC_V21_UNLOCKEND_BLKADDR3);

	/* Unlock Block Command for given address range */
	writew(0x4, NFC_V1_V2_WRPROT);
}

static void preset_v3(struct mtd_info *mtd)
{
	struct nand_chip *chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	uint32_t config2, config3;
	int i, addr_phases;

	writel(NFC_V3_CONFIG1_RBA(0), NFC_V3_CONFIG1);
	writel(NFC_V3_IPC_CREQ, NFC_V3_IPC);

	/* Unlock the internal RAM Buffer */
	writel(NFC_V3_WRPROT_BLS_UNLOCK | NFC_V3_WRPROT_UNLOCK,
			NFC_V3_WRPROT);

	/* Blocks to be unlocked */
	for (i = 0; i < NAND_MAX_CHIPS; i++)
		writel(0xffff << 16, NFC_V3_WRPROT_UNLOCK_BLK_ADD0 + (i << 2));

	writel(0, NFC_V3_IPC);

	config2 = NFC_V3_CONFIG2_ONE_CYCLE |
		NFC_V3_CONFIG2_2CMD_PHASES |
		NFC_V3_CONFIG2_SPAS(mtd->oobsize >> 1) |
		NFC_V3_CONFIG2_ST_CMD(0x70) |
		NFC_V3_CONFIG2_INT_MSK |
		NFC_V3_CONFIG2_NUM_ADDR_PHASE0;

	addr_phases = fls(chip->pagemask) >> 3;

	if (mtd->writesize == 2048) {
		config2 |= NFC_V3_CONFIG2_PS_2048;
		config2 |= NFC_V3_CONFIG2_NUM_ADDR_PHASE1(addr_phases);
	} else if (mtd->writesize == 4096) {
		config2 |= NFC_V3_CONFIG2_PS_4096;
		config2 |= NFC_V3_CONFIG2_NUM_ADDR_PHASE1(addr_phases);
	} else {
		config2 |= NFC_V3_CONFIG2_PS_512;
		config2 |= NFC_V3_CONFIG2_NUM_ADDR_PHASE1(addr_phases - 1);
	}

	if (mtd->writesize) {
		if (chip->ecc.engine_type == NAND_ECC_ENGINE_TYPE_ON_HOST)
			config2 |= NFC_V3_CONFIG2_ECC_EN;

		config2 |= NFC_V3_CONFIG2_PPB(
				ffs(mtd->erasesize / mtd->writesize) - 6,
				host->devtype_data->ppb_shift);
		host->eccsize = get_eccsize(mtd);
		if (host->eccsize == 8)
			config2 |= NFC_V3_CONFIG2_ECC_MODE_8;
	}

	writel(config2, NFC_V3_CONFIG2);

	config3 = NFC_V3_CONFIG3_NUM_OF_DEVICES(0) |
			NFC_V3_CONFIG3_NO_SDMA |
			NFC_V3_CONFIG3_RBB_MODE |
			NFC_V3_CONFIG3_SBB(6) | /* Reset default */
			NFC_V3_CONFIG3_ADD_OP(0);

	if (!(chip->options & NAND_BUSWIDTH_16))
		config3 |= NFC_V3_CONFIG3_FW8;

	writel(config3, NFC_V3_CONFIG3);

	writel(0, NFC_V3_DELAY_LINE);
}

/*
 * The generic flash bbt descriptors overlap with our ecc
 * hardware, so define some i.MX specific ones.
 */
static uint8_t bbt_pattern[] = { 'B', 'b', 't', '0' };
static uint8_t mirror_pattern[] = { '1', 't', 'b', 'B' };

static struct nand_bbt_descr bbt_main_descr = {
	.options = NAND_BBT_LASTBLOCK | NAND_BBT_CREATE | NAND_BBT_WRITE
	    | NAND_BBT_2BIT | NAND_BBT_VERSION | NAND_BBT_PERCHIP,
	.offs = 0,
	.len = 4,
	.veroffs = 4,
	.maxblocks = 4,
	.pattern = bbt_pattern,
};

static struct nand_bbt_descr bbt_mirror_descr = {
	.options = NAND_BBT_LASTBLOCK | NAND_BBT_CREATE | NAND_BBT_WRITE
	    | NAND_BBT_2BIT | NAND_BBT_VERSION | NAND_BBT_PERCHIP,
	.offs = 0,
	.len = 4,
	.veroffs = 4,
	.maxblocks = 4,
	.pattern = mirror_pattern,
};

/* v1 + irqpending_quirk: i.MX21 */
static const struct mxc_nand_devtype_data imx21_nand_devtype_data = {
	.preset = preset_v1,
	.read_page = mxc_nand_read_page_v1,
	.send_cmd = send_cmd_v1_v2,
	.send_addr = send_addr_v1_v2,
	.send_page = send_page_v1,
	.send_read_id = send_read_id_v1_v2,
	.get_dev_status = get_dev_status_v1_v2,
	.check_int = check_int_v1_v2,
	.irq_control = irq_control_v1_v2,
	.get_ecc_status = get_ecc_status_v1,
	.ooblayout = &mxc_v1_ooblayout_ops,
	.select_chip = mxc_nand_select_chip_v1_v3,
	.enable_hwecc = mxc_nand_enable_hwecc_v1_v2,
	.irqpending_quirk = 1,
	.needs_ip = 0,
	.regs_offset = 0xe00,
	.spare0_offset = 0x800,
	.spare_len = 16,
	.eccbytes = 3,
	.eccsize = 1,
};

/* v1 + !irqpending_quirk: i.MX27, i.MX31 */
static const struct mxc_nand_devtype_data imx27_nand_devtype_data = {
	.preset = preset_v1,
	.read_page = mxc_nand_read_page_v1,
	.send_cmd = send_cmd_v1_v2,
	.send_addr = send_addr_v1_v2,
	.send_page = send_page_v1,
	.send_read_id = send_read_id_v1_v2,
	.get_dev_status = get_dev_status_v1_v2,
	.check_int = check_int_v1_v2,
	.irq_control = irq_control_v1_v2,
	.get_ecc_status = get_ecc_status_v1,
	.ooblayout = &mxc_v1_ooblayout_ops,
	.select_chip = mxc_nand_select_chip_v1_v3,
	.enable_hwecc = mxc_nand_enable_hwecc_v1_v2,
	.irqpending_quirk = 0,
	.needs_ip = 0,
	.regs_offset = 0xe00,
	.spare0_offset = 0x800,
	.axi_offset = 0,
	.spare_len = 16,
	.eccbytes = 3,
	.eccsize = 1,
};

/* v21: i.MX25, i.MX35 */
static const struct mxc_nand_devtype_data imx25_nand_devtype_data = {
	.preset = preset_v2,
	.read_page = mxc_nand_read_page_v2_v3,
	.send_cmd = send_cmd_v1_v2,
	.send_addr = send_addr_v1_v2,
	.send_page = send_page_v2,
	.send_read_id = send_read_id_v1_v2,
	.get_dev_status = get_dev_status_v1_v2,
	.check_int = check_int_v1_v2,
	.irq_control = irq_control_v1_v2,
	.get_ecc_status = get_ecc_status_v2,
	.ooblayout = &mxc_v2_ooblayout_ops,
	.select_chip = mxc_nand_select_chip_v2,
	.setup_interface = mxc_nand_v2_setup_interface,
	.enable_hwecc = mxc_nand_enable_hwecc_v1_v2,
	.irqpending_quirk = 0,
	.needs_ip = 0,
	.regs_offset = 0x1e00,
	.spare0_offset = 0x1000,
	.axi_offset = 0,
	.spare_len = 64,
	.eccbytes = 9,
	.eccsize = 0,
};

/* v3.2a: i.MX51 */
static const struct mxc_nand_devtype_data imx51_nand_devtype_data = {
	.preset = preset_v3,
	.read_page = mxc_nand_read_page_v2_v3,
	.send_cmd = send_cmd_v3,
	.send_addr = send_addr_v3,
	.send_page = send_page_v3,
	.send_read_id = send_read_id_v3,
	.get_dev_status = get_dev_status_v3,
	.check_int = check_int_v3,
	.irq_control = irq_control_v3,
	.get_ecc_status = get_ecc_status_v3,
	.ooblayout = &mxc_v2_ooblayout_ops,
	.select_chip = mxc_nand_select_chip_v1_v3,
	.enable_hwecc = mxc_nand_enable_hwecc_v3,
	.irqpending_quirk = 0,
	.needs_ip = 1,
	.regs_offset = 0,
	.spare0_offset = 0x1000,
	.axi_offset = 0x1e00,
	.spare_len = 64,
	.eccbytes = 0,
	.eccsize = 0,
	.ppb_shift = 7,
};

/* v3.2b: i.MX53 */
static const struct mxc_nand_devtype_data imx53_nand_devtype_data = {
	.preset = preset_v3,
	.read_page = mxc_nand_read_page_v2_v3,
	.send_cmd = send_cmd_v3,
	.send_addr = send_addr_v3,
	.send_page = send_page_v3,
	.send_read_id = send_read_id_v3,
	.get_dev_status = get_dev_status_v3,
	.check_int = check_int_v3,
	.irq_control = irq_control_v3,
	.get_ecc_status = get_ecc_status_v3,
	.ooblayout = &mxc_v2_ooblayout_ops,
	.select_chip = mxc_nand_select_chip_v1_v3,
	.enable_hwecc = mxc_nand_enable_hwecc_v3,
	.irqpending_quirk = 0,
	.needs_ip = 1,
	.regs_offset = 0,
	.spare0_offset = 0x1000,
	.axi_offset = 0x1e00,
	.spare_len = 64,
	.eccbytes = 0,
	.eccsize = 0,
	.ppb_shift = 8,
};

static inline int is_imx21_nfc(struct mxc_nand_host *host)
{
	return host->devtype_data == &imx21_nand_devtype_data;
}

static inline int is_imx27_nfc(struct mxc_nand_host *host)
{
	return host->devtype_data == &imx27_nand_devtype_data;
}

static inline int is_imx25_nfc(struct mxc_nand_host *host)
{
	return host->devtype_data == &imx25_nand_devtype_data;
}

static const struct of_device_id mxcnd_dt_ids[] = {
	{ .compatible = "fsl,imx21-nand", .data = &imx21_nand_devtype_data, },
	{ .compatible = "fsl,imx27-nand", .data = &imx27_nand_devtype_data, },
	{ .compatible = "fsl,imx25-nand", .data = &imx25_nand_devtype_data, },
	{ .compatible = "fsl,imx51-nand", .data = &imx51_nand_devtype_data, },
	{ .compatible = "fsl,imx53-nand", .data = &imx53_nand_devtype_data, },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, mxcnd_dt_ids);

/*
 * Sharp page striping (Sharp PC-Z1 "NetWalker", DT property
 * "fsl,sharp-page-striping", i.MX51 only)
 *
 * Sharp's vendor driver (mxc_nd2.c, num_of_interleave = 2) drives the two
 * identical chips on CS0 and CS1 as one device with twice the page, OOB and
 * eraseblock size:
 *
 *   logical page P   = page P of CS0 (data 0..4095, OOB 0..127)
 *                    + page P of CS1 (data 4096..8191, OOB 128..255)
 *   logical block B  = eraseblock B of CS0 + eraseblock B of CS1
 *
 * The per-chip page format is the normal one of this NFC (8 x 512 byte
 * sectors with 16 spare bytes each, 4-bit RS ECC). For a read the vendor
 * driver sets CONFIG3 ADD_OP=1 / NUM_OF_DEVICES=1 and issues two AUTO_READ
 * operations at rows 2P and 2P + 1; the row LSB selects the chip
 * (auto_cmd_interleave()). This mode programs the NFC with the register
 * values of the running stock kernel (CONFIG2 0x7040a13a, CONFIG3
 * 0x00121609) and issues the same two AUTO_READs, so the data is read
 * exactly the way the stock kernel reads it.
 *
 * Program and erase are only possible inside an optional DT write window
 * (see below) and only through the AUTO_PROG/AUTO_ERASE code here; without
 * the window the device is read-only. No program, erase or other modifying
 * opcode ever goes through exec_op. No BBT is ever written: the bad block
 * table is taken read-only from Sharp's on-flash BBT, blocks marked bad at
 * run time are marked in memory only.
 */
#define STRIPE_NCS		2
#define STRIPE_PHYS_PAGE	4096
#define STRIPE_PHYS_OOB		128
#define STRIPE_SECTORS		(STRIPE_PHYS_PAGE / 512)
#define STRIPE_SPARE_CHUNK	(STRIPE_PHYS_OOB / STRIPE_SECTORS)

/* NFC setup of the stock kernel with the 4096+128 byte page geometry */
#define STRIPE_CONFIG2		0x7040a13a
#define STRIPE_CONFIG3		(NFC_V3_CONFIG3_ADD_OP(1) | NFC_V3_CONFIG3_FW8 | \
				 NFC_V3_CONFIG3_SBB(6) |			\
				 NFC_V3_CONFIG3_NUM_OF_DEVICES(1) |		\
				 NFC_V3_CONFIG3_FMP(2) | NFC_V3_CONFIG3_NO_SDMA)

/*
 * Sharp's on-flash BBT (nand_bbt.c with CONFIG_MACH_MX51_ERDOS): one table
 * for the whole logical device, 2 bits per block, in the 3rd page of one of
 * the last 4 blocks below block 4094 (the stock MTD device has 4095 blocks),
 * pattern "Bbt0" (mirror "1tbB") at OOB[0..3], version at OOB[4]. The table
 * read by the stock kernel covers (4095 * 2) >> 3 bytes, i.e. blocks 0..4091.
 * On flash: 3 = good, 0 = factory bad, 1/2 = worn out.
 */
#define SHARP_BBT_LAST		4094
#define SHARP_BBT_FIRST		4091
#define SHARP_BBT_ENTRIES	4092
#define SHARP_BBT_MAX_BAD	200

/* in-memory BBT encoding, as in nand_bbt.c */
#define STRIPE_BBT_WORN		0x1
#define STRIPE_BBT_RESERVED	0x2
#define STRIPE_BBT_FACTORY_BAD	0x3

static const char * const stripe_part_probes[] = { "ofpart", NULL };

static void mxcnd_stripe_set_cs(struct mxc_nand_host *host, int cs)
{
	u32 tmp = readl(NFC_V3_CONFIG1);

	tmp &= ~NFC_V3_CONFIG1_ACTIVE_CS(7);
	tmp |= NFC_V3_CONFIG1_ACTIVE_CS(cs);
	writel(tmp, NFC_V3_CONFIG1);
}

/*
 * Before nand_scan(): identify on CS0 in plain single-device addressing,
 * whatever the boot loader (or an earlier probe) left in CONFIG1/CONFIG3.
 */
static void mxcnd_stripe_pre_scan(struct mxc_nand_host *host)
{
	u32 tmp = readl(NFC_V3_CONFIG3);

	tmp &= ~(NFC_V3_CONFIG3_ADD_OP(3) | NFC_V3_CONFIG3_NUM_OF_DEVICES(7));
	writel(tmp, NFC_V3_CONFIG3);
	mxcnd_stripe_set_cs(host, 0);
}

static void mxcnd_stripe_bbt_mark(struct nand_chip *chip, int block, u8 code)
{
	chip->bbt[block >> 2] |= code << ((block & 3) * 2);
}

/* One half (CS0 or CS1) of logical page @page into host->data_buf */
static int mxcnd_stripe_read_half(struct nand_chip *chip, int page, int cs,
				  bool ecc, unsigned int *max_bitflips)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	u8 *data = host->data_buf + cs * STRIPE_PHYS_PAGE;
	u8 *oob = host->data_buf + mtd->writesize + cs * STRIPE_PHYS_OOB;
	u32 row = ((u32)page << 1) | cs;
	u32 tmp;
	int i, ret;

	/* column 0, row in ADDR0[31:16] and ADDR8[15:0] (mxc_do_addr_cycle()) */
	writel((row & 0xffff) << 16, NFC_V3_FLASH_ADDR0);
	tmp = readl(NFC_V3_FLASH_ADDR8) & 0xffff0000;
	writel(tmp | (row >> 16), NFC_V3_FLASH_ADDR8);

	writel(NAND_CMD_READ0 | (NAND_CMD_READSTART << 8), NFC_V3_FLASH_CMD);

	/* RAM buffer 0 */
	tmp = readl(NFC_V3_CONFIG1);
	tmp &= ~NFC_V3_CONFIG1_RBA(7);
	writel(tmp, NFC_V3_CONFIG1);

	writel(readl(NFC_V3_IPC) & ~NFC_V3_IPC_INT, NFC_V3_IPC);
	writel(NFC_V3_LAUNCH_AUTO_READ, NFC_V3_LAUNCH);
	ret = wait_op_done(host, false);
	if (ret)
		return ret;

	if (ecc) {
		u32 stat = readl(NFC_V3_ECC_STATUS_RESULT);

		/* 4-bit ECC: per sector 0..4 corrected bits, more = failure */
		for (i = 0; i < STRIPE_SECTORS; i++, stat >>= 4) {
			unsigned int err = stat & 0x7;

			if (err > 4) {
				mtd->ecc_stats.failed++;
			} else {
				mtd->ecc_stats.corrected += err;
				*max_bitflips = max(*max_bitflips, err);
			}
		}
	}

	memcpy32_fromio(data, host->main_area0, STRIPE_PHYS_PAGE);
	for (i = 0; i < STRIPE_SECTORS; i++)
		memcpy32_fromio(oob + i * STRIPE_SPARE_CHUNK,
				host->spare0 + i * host->devtype_data->spare_len,
				STRIPE_SPARE_CHUNK);

	return 0;
}

static int mxcnd_stripe_read(struct nand_chip *chip, int page, bool ecc,
			     unsigned int *max_bitflips)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int cs, ret = 0;

	host->devtype_data->enable_hwecc(chip, ecc);
	for (cs = 0; cs < STRIPE_NCS && !ret; cs++)
		ret = mxcnd_stripe_read_half(chip, page, cs, ecc, max_bitflips);
	host->devtype_data->enable_hwecc(chip, false);

	return ret;
}

static int mxcnd_stripe_read_page_common(struct nand_chip *chip, uint8_t *buf,
					 int oob_required, int page, bool ecc)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	unsigned int max_bitflips = 0;
	int ret;

	ret = mxcnd_stripe_read(chip, page, ecc, &max_bitflips);
	if (ret)
		return ret;

	memcpy(buf, host->data_buf, mtd->writesize);
	if (oob_required)
		memcpy(chip->oob_poi, host->data_buf + mtd->writesize,
		       mtd->oobsize);

	return max_bitflips;
}

static int mxcnd_stripe_read_page(struct nand_chip *chip, uint8_t *buf,
				  int oob_required, int page)
{
	return mxcnd_stripe_read_page_common(chip, buf, oob_required, page, true);
}

static int mxcnd_stripe_read_page_raw(struct nand_chip *chip, uint8_t *buf,
				      int oob_required, int page)
{
	return mxcnd_stripe_read_page_common(chip, buf, oob_required, page, false);
}

static int mxcnd_stripe_read_oob(struct nand_chip *chip, int page)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	unsigned int max_bitflips = 0;
	int ret;

	ret = mxcnd_stripe_read(chip, page, false, &max_bitflips);
	if (ret)
		return ret;

	memcpy(chip->oob_poi, host->data_buf + mtd->writesize, mtd->oobsize);

	return 0;
}

/*
 * Writing (DT "fsl,sharp-striping-writable" = <offset size>)
 *
 * Program and erase are allowed only for logical eraseblocks inside that
 * window, never for blocks the (Sharp) BBT marks bad or reserved and never
 * at or above the BBT area (block 4091). Every entry point checks this:
 * the MTD erase/write/markbad hooks and again the ECC write_page hook and
 * the low-level erase. Without the property the device stays read-only.
 *
 * Register sequences as in Sharp's auto_cmd_interleave() / get_dev_status():
 * AUTO_PROG / AUTO_ERASE at rows 2R and 2R + 1 with the ADD_OP=1 setup and
 * the hardware 4-bit ECC enabled, then AUTO_STATE on each chip (ACTIVE_CS)
 * until ready, failing on NAND_STATUS_FAIL. The OOB is never taken from the
 * caller: the spare buffer is all 0xff, so on flash it holds only 0xff and
 * the ECC bytes the NFC inserts - what the stock driver writes for every
 * MTD/UBI write (the core fills oob_poi with 0xff).
 */
static bool mxcnd_stripe_blk_writable(struct mxc_nand_host *host, int block)
{
	struct nand_chip *chip = &host->nand;
	u8 e;

	if (!host->stripe_wr || !chip->bbt || block < 0 ||
	    block >= SHARP_BBT_FIRST ||
	    block < host->stripe_wr_first || block >= host->stripe_wr_end)
		return false;

	e = (chip->bbt[block >> 2] >> ((block & 3) * 2)) & 0x3;

	return e == 0;	/* good */
}

static bool mxcnd_stripe_range_writable(struct mxc_nand_host *host,
					loff_t ofs, u64 len)
{
	struct nand_chip *chip = &host->nand;
	int shift = chip->phys_erase_shift;
	loff_t end = ofs + len;
	int b;

	if (ofs < 0 || !len || end < ofs)
		return false;

	for (b = ofs >> shift; b <= (end - 1) >> shift; b++)
		if (!mxcnd_stripe_blk_writable(host, b))
			return false;

	return true;
}

static void mxcnd_stripe_get_device(struct nand_chip *chip)
{
	/* as nand_get_device() */
	while (1) {
		mutex_lock(&chip->lock);
		if (!chip->suspended) {
			mutex_lock(&chip->controller->lock);
			return;
		}
		mutex_unlock(&chip->lock);
		wait_event(chip->resume_wq, !chip->suspended);
	}
}

static void mxcnd_stripe_release_device(struct nand_chip *chip)
{
	mutex_unlock(&chip->controller->lock);
	mutex_unlock(&chip->lock);
}

static int mxcnd_stripe_poll_ipc(struct mxc_nand_host *host, u32 bit,
				 unsigned int timeout_us)
{
	u32 val;

	return readl_poll_timeout(NFC_V3_IPC, val, val & bit, 1, timeout_us);
}

/* AUTO_STATE on @cs until ready (get_dev_status()/read_dev_status()) */
static int mxcnd_stripe_status(struct mxc_nand_host *host, int cs, u8 *status)
{
	unsigned long timeout = jiffies + msecs_to_jiffies(100);
	int ret;

	mxcnd_stripe_set_cs(host, cs);
	writel(readl(NFC_V3_IPC) & ~NFC_V3_IPC_INT, NFC_V3_IPC);
	for (;;) {
		writel(NFC_V3_LAUNCH_AUTO_STATE, NFC_V3_LAUNCH);
		ret = wait_op_done(host, false);
		if (ret)
			break;
		*status = (readl(NFC_V3_CONFIG1) >> 16) & 0xff;
		if (*status & NAND_STATUS_READY)
			break;
		if (time_after(jiffies, timeout)) {
			ret = -ETIMEDOUT;
			break;
		}
		udelay(10);
	}
	mxcnd_stripe_set_cs(host, 0);

	return ret;
}

static int mxcnd_stripe_check_status(struct mxc_nand_host *host,
				     const char *what, int block_or_page)
{
	int cs, ret = 0;
	u8 st[STRIPE_NCS] = { };

	for (cs = 0; cs < STRIPE_NCS; cs++) {
		int r = mxcnd_stripe_status(host, cs, &st[cs]);

		if (r) {
			dev_err(host->dev, "page striping: %s %d: CS%d status timeout\n",
				what, block_or_page, cs);
			ret = r;
		} else if (!(st[cs] & NAND_STATUS_WP)) {
			dev_err(host->dev, "page striping: %s %d: CS%d write protected (status %02x)\n",
				what, block_or_page, cs, st[cs]);
			ret = -EROFS;
		} else if (st[cs] & NAND_STATUS_FAIL) {
			dev_err(host->dev, "page striping: %s %d: CS%d FAILED (status %02x)\n",
				what, block_or_page, cs, st[cs]);
			ret = -EIO;
		}
	}

	return ret;
}

/* erase logical block @block: block @block on CS0 and CS1 */
static int mxcnd_stripe_erase_block(struct mxc_nand_host *host, int block)
{
	struct nand_chip *chip = &host->nand;
	u32 page = (u32)block << (chip->phys_erase_shift - chip->page_shift);
	int cs, ret = 0;

	if (!mxcnd_stripe_blk_writable(host, block))
		return -EROFS;

	writel(NAND_CMD_ERASE1 | (NAND_CMD_ERASE2 << 8), NFC_V3_FLASH_CMD);
	for (cs = 0; cs < STRIPE_NCS && !ret; cs++) {
		/* mxc_do_addr_cycle(mtd, -1, row): row only, in ADDR0 */
		writel((page << 1) | cs, NFC_V3_FLASH_ADDR0);
		writel(0, NFC_V3_FLASH_ADDR8);
		writel(readl(NFC_V3_IPC) & ~NFC_V3_IPC_INT, NFC_V3_IPC);
		writel(NFC_V3_LAUNCH_AUTO_ERASE, NFC_V3_LAUNCH);
		ret = wait_op_done(host, true);
	}
	if (ret) {
		dev_err(host->dev, "page striping: erase %d: NFC timeout\n", block);
		return ret;
	}

	return mxcnd_stripe_check_status(host, "erase block", block);
}

/* number of 0 bits in @len bytes (an erased page reads all 0xff) */
static unsigned int mxcnd_stripe_zero_bits(const u8 *buf, size_t len)
{
	unsigned int n = 0;
	size_t i;

	for (i = 0; i < len; i++)
		n += hweight8((u8)~buf[i]);

	return n;
}

/* the programmed page must be erased: MLC, one program per page and erase */
#define STRIPE_ERASED_MAX_ZERO_BITS	8	/* per chip half, data + OOB */

static int mxcnd_stripe_write_page(struct nand_chip *chip, const uint8_t *buf,
				   int oob_required, int page)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int block = page >> (chip->phys_erase_shift - chip->page_shift);
	unsigned int bf = 0, failed, z;
	int cs, i, ret = 0;
	u32 tmp;

	if (!mxcnd_stripe_blk_writable(host, block)) {
		dev_err(host->dev, "page striping: refusing to program page %d (block %d)\n",
			page, block);
		return -EROFS;
	}

	if (oob_required &&
	    memchr_inv(chip->oob_poi, 0xff, mtd->oobsize)) {
		dev_err(host->dev, "page striping: OOB data is not supported\n");
		return -EINVAL;
	}

	/* not programmed since the last erase? */
	ret = mxcnd_stripe_read(chip, page, false, &bf);
	if (ret)
		return ret;
	for (cs = 0; cs < STRIPE_NCS; cs++) {
		z = mxcnd_stripe_zero_bits(host->data_buf + cs * STRIPE_PHYS_PAGE,
					   STRIPE_PHYS_PAGE) +
		    mxcnd_stripe_zero_bits(host->data_buf + mtd->writesize +
					   cs * STRIPE_PHYS_OOB, STRIPE_PHYS_OOB);
		if (z > STRIPE_ERASED_MAX_ZERO_BITS) {
			dev_err(host->dev, "page striping: page %d CS%d is not erased (%u zero bits), not programming it\n",
				page, cs, z);
			return -EIO;
		}
	}

	memcpy(host->stripe_wbuf, buf, mtd->writesize);

	/* both chips ready and not write protected before programming */
	ret = mxcnd_stripe_check_status(host, "pre-program", page);
	if (ret)
		return ret;

	host->devtype_data->enable_hwecc(chip, true);
	writel(NAND_CMD_SEQIN | (NAND_CMD_PAGEPROG << 8), NFC_V3_FLASH_CMD);
	for (cs = 0; cs < STRIPE_NCS && !ret; cs++) {
		u32 row = ((u32)page << 1) | cs;

		writel((row & 0xffff) << 16, NFC_V3_FLASH_ADDR0);
		tmp = readl(NFC_V3_FLASH_ADDR8) & 0xffff0000;
		writel(tmp | (row >> 16), NFC_V3_FLASH_ADDR8);

		memcpy32_toio(host->main_area0,
			      host->stripe_wbuf + cs * STRIPE_PHYS_PAGE,
			      STRIPE_PHYS_PAGE);
		/* the NFC buffer takes no byte writes */
		for (i = 0; i < STRIPE_SECTORS * STRIPE_SPARE_CHUNK; i += 4)
			__raw_writel(0xffffffff, host->spare0 +
				     (i / STRIPE_SPARE_CHUNK) * host->devtype_data->spare_len +
				     i % STRIPE_SPARE_CHUNK);

		tmp = readl(NFC_V3_CONFIG1);
		tmp &= ~NFC_V3_CONFIG1_RBA(7);
		writel(tmp, NFC_V3_CONFIG1);

		/*
		 * AUTO_PROG_DONE and INT stay set from the previous operation:
		 * clear both, otherwise the wait below returns at once and the
		 * next half overwrites address and buffer while this half is
		 * still being transferred (the page then stayed erased).
		 */
		writel(readl(NFC_V3_IPC) &
		       ~(NFC_V3_IPC_INT | NFC_V3_IPC_AUTO_PROG_DONE), NFC_V3_IPC);
		writel(NFC_V3_LAUNCH_AUTO_PROG, NFC_V3_LAUNCH);
		/*
		 * stock waits for auto_prog_done before the next half; also
		 * wait for INT (measured: ~200 us + ~170 us per half)
		 */
		ret = mxcnd_stripe_poll_ipc(host, NFC_V3_IPC_AUTO_PROG_DONE, 20000) ?:
		      mxcnd_stripe_poll_ipc(host, NFC_V3_IPC_INT, 20000);
	}
	if (!ret)
		ret = mxcnd_stripe_poll_ipc(host, NFC_V3_IPC_RB, 100000);

	host->devtype_data->enable_hwecc(chip, false);
	if (ret) {
		dev_err(host->dev, "page striping: program %d: NFC timeout\n", page);
		return ret;
	}

	ret = mxcnd_stripe_check_status(host, "program page", page);
	if (ret)
		return ret;

	/* read back with ECC and compare */
	failed = mtd->ecc_stats.failed;
	bf = 0;
	ret = mxcnd_stripe_read(chip, page, true, &bf);
	if (ret)
		return ret;
	if (mtd->ecc_stats.failed != failed ||
	    memcmp(host->data_buf, host->stripe_wbuf, mtd->writesize)) {
		dev_err(host->dev, "page striping: program %d: verify FAILED\n",
			page);
		return -EIO;
	}

	return 0;
}

static int mxcnd_stripe_write_page_raw(struct nand_chip *chip,
				       const uint8_t *buf, int oob_required,
				       int page)
{
	return -EROFS;
}

static int mxcnd_stripe_write_oob(struct nand_chip *chip, int page)
{
	return -EROFS;
}

static int mxcnd_stripe_mtd_erase(struct mtd_info *mtd,
				  struct erase_info *instr)
{
	struct nand_chip *chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int shift = chip->phys_erase_shift;
	int pages_per_block = 1 << (shift - chip->page_shift);
	int b, first, last, ret = 0;

	if ((instr->addr | instr->len) & (mtd->erasesize - 1) ||
	    !mxcnd_stripe_range_writable(host, instr->addr, instr->len)) {
		dev_err(host->dev, "page striping: refusing to erase 0x%llx+0x%llx\n",
			(unsigned long long)instr->addr,
			(unsigned long long)instr->len);
		instr->fail_addr = instr->addr;
		return -EROFS;
	}

	first = instr->addr >> shift;
	last = (instr->addr + instr->len - 1) >> shift;

	mxcnd_stripe_get_device(chip);
	nand_select_target(chip, 0);
	for (b = first; b <= last; b++) {
		int page = b * pages_per_block;

		if (chip->pagecache.page >= page &&
		    chip->pagecache.page < page + pages_per_block)
			chip->pagecache.page = -1;

		ret = mxcnd_stripe_erase_block(host, b);
		if (ret) {
			instr->fail_addr = (loff_t)b << shift;
			break;
		}
	}
	nand_deselect_target(chip);
	mxcnd_stripe_release_device(chip);

	return ret;
}

static int mxcnd_stripe_mtd_write_oob(struct mtd_info *mtd, loff_t to,
				      struct mtd_oob_ops *ops)
{
	struct nand_chip *chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(chip);

	if (!ops->datbuf || ops->oobbuf || ops->ooblen ||
	    ops->mode == MTD_OPS_RAW ||
	    !mxcnd_stripe_range_writable(host, to, ops->len)) {
		dev_err(host->dev, "page striping: refusing to write 0x%llx+0x%zx%s\n",
			(unsigned long long)to, ops->len,
			ops->oobbuf || ops->ooblen || ops->mode == MTD_OPS_RAW ?
			" (raw/OOB write)" : "");
		return -EROFS;
	}

	/* nand_write_oob() -> nand_do_write_ops() -> ecc.write_page */
	return host->stripe_core_write_oob(mtd, to, ops);
}

/* Never written to flash: the Sharp BBT stays as the stock kernel left it */
static int mxcnd_stripe_mtd_markbad(struct mtd_info *mtd, loff_t ofs)
{
	struct nand_chip *chip = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	int block = ofs >> chip->phys_erase_shift;

	if (!mxcnd_stripe_blk_writable(host, block))
		return -EROFS;

	mxcnd_stripe_get_device(chip);
	mxcnd_stripe_bbt_mark(chip, block, STRIPE_BBT_WORN);
	mtd->ecc_stats.badblocks++;
	mxcnd_stripe_release_device(chip);

	dev_crit(host->dev,
		 "page striping: block %d (0x%09llx) marked bad IN MEMORY ONLY - the BBT on flash is not updated, the block is good again after a reload\n",
		 block, (u64)ofs);

	return 0;
}

/*
 * exec_op filter: during identification only reset, ID, status and read
 * commands may reach the chips; once the stock (ADD_OP=1) setup is active
 * only the AUTO_READs above are issued and nothing goes through exec_op.
 */
static int mxcnd_stripe_check_op(struct mxc_nand_host *host,
				 const struct nand_operation *op)
{
	unsigned int i;

	if (host->stripe_active)
		return -EOPNOTSUPP;

	for (i = 0; i < op->ninstrs; i++) {
		const struct nand_op_instr *instr = &op->instrs[i];

		if (instr->type == NAND_OP_DATA_OUT_INSTR)
			return -EROFS;
		if (instr->type != NAND_OP_CMD_INSTR)
			continue;

		switch (instr->ctx.cmd.opcode) {
		case NAND_CMD_RESET:
		case NAND_CMD_READID:
		case NAND_CMD_STATUS:
		case NAND_CMD_PARAM:
		case NAND_CMD_READ0:
		case NAND_CMD_READSTART:
		case NAND_CMD_RNDOUT:
		case NAND_CMD_RNDOUTSTART:
			break;
		default:
			return -EROFS;
		}
	}

	return 0;
}

/* attach_chip, before preset: check the chip and the second chip on CS1 */
static int mxcnd_stripe_check_chip(struct nand_chip *chip)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	u8 id[5];
	int ret;

	if (chip->ecc.engine_type != NAND_ECC_ENGINE_TYPE_ON_HOST) {
		dev_err(host->dev, "page striping needs the NFC hardware ECC\n");
		return -EINVAL;
	}

	if (chip->bbt_options & NAND_BBT_USE_FLASH) {
		dev_err(host->dev,
			"page striping: nand-on-flash-bbt is not supported (it would write a BBT)\n");
		return -EINVAL;
	}

	if ((chip->options & NAND_BUSWIDTH_16) ||
	    nanddev_ntargets(&chip->base) != 1 ||
	    mtd->writesize != STRIPE_PHYS_PAGE ||
	    mtd->oobsize != STRIPE_PHYS_OOB ||
	    mtd->erasesize != SZ_512K ||
	    nanddev_target_size(&chip->base) != SZ_2G) {
		dev_err(host->dev,
			"page striping: unexpected chip geometry %u+%u, %u KiB block, %llu MiB\n",
			mtd->writesize, mtd->oobsize, mtd->erasesize >> 10,
			nanddev_target_size(&chip->base) >> 20);
		return -EINVAL;
	}

	/*
	 * The stock kernel finds the same chip on CS1 (reset + READ ID with
	 * CONFIG1.ACTIVE_CS = 1 in nand_scan()). Do the same here.
	 */
	nand_select_target(chip, 0);
	mxcnd_stripe_set_cs(host, 1);
	ret = nand_reset_op(chip);
	if (!ret)
		ret = nand_readid_op(chip, 0, id, sizeof(id));
	mxcnd_stripe_set_cs(host, 0);
	nand_deselect_target(chip);
	if (ret)
		return ret;

	if (memcmp(id, chip->id.data, sizeof(id))) {
		dev_err(host->dev, "page striping: CS1 ID %5ph differs from CS0 ID %5ph\n",
			id, chip->id.data);
		return -ENODEV;
	}

	dev_info(host->dev, "page striping: CS0 and CS1 ID %5ph\n", id);

	return 0;
}

/* attach_chip, after preset: stock NFC setup and the logical geometry */
static int mxcnd_stripe_setup(struct nand_chip *chip)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	struct nand_memory_organization *memorg;
	u32 config2, config3;
	u64 targetsize;

	/*
	 * NFC: per-chip geometry (still the physical one here) from preset(),
	 * redone with the clock on, then the stock deviations from it:
	 * asymmetric (two clocks per cycle) mode, CS from the row LSB,
	 * busy detection by status polling.
	 */
	nand_select_target(chip, 0);
	host->devtype_data->preset(mtd);
	config2 = readl(NFC_V3_CONFIG2) & ~NFC_V3_CONFIG2_ONE_CYCLE;
	writel(config2, NFC_V3_CONFIG2);
	writel(STRIPE_CONFIG3, NFC_V3_CONFIG3);
	mxcnd_stripe_set_cs(host, 0);
	config2 = readl(NFC_V3_CONFIG2);
	config3 = readl(NFC_V3_CONFIG3);
	nand_deselect_target(chip);

	host->stripe_active = true;

	dev_info(host->dev, "page striping: NFC CONFIG2 %08x CONFIG3 %08x, clock %lu Hz\n",
		 config2, config3, clk_get_rate(host->clk));
	if (config2 != STRIPE_CONFIG2 || config3 != STRIPE_CONFIG3) {
		dev_err(host->dev, "page striping: NFC setup differs from stock (%08x %08x)\n",
			STRIPE_CONFIG2, STRIPE_CONFIG3);
		return -EIO;
	}

	/* the logical chip */
	memorg = nanddev_get_memorg(&chip->base);
	memorg->pagesize *= STRIPE_NCS;
	memorg->oobsize *= STRIPE_NCS;

	mtd->writesize = memorg->pagesize;
	mtd->oobsize = memorg->oobsize;
	mtd->erasesize = memorg->pagesize * memorg->pages_per_eraseblock;
	mtd->size = nanddev_size(&chip->base);

	targetsize = nanddev_target_size(&chip->base);
	chip->page_shift = ffs(mtd->writesize) - 1;
	chip->pagemask = (targetsize >> chip->page_shift) - 1;
	chip->bbt_erase_shift = chip->phys_erase_shift = ffs(mtd->erasesize) - 1;
	chip->chip_shift = ilog2(targetsize);

	devm_kfree(host->dev, host->data_buf);
	host->data_buf = devm_kzalloc(host->dev, mtd->writesize + mtd->oobsize,
				      GFP_KERNEL);
	if (!host->data_buf)
		return -ENOMEM;
	host->used_oobsize = STRIPE_PHYS_OOB;
	host->stripe_wbuf = devm_kzalloc(host->dev, mtd->writesize, GFP_KERNEL);
	if (!host->stripe_wbuf)
		return -ENOMEM;

	chip->ecc.read_page = mxcnd_stripe_read_page;
	chip->ecc.read_page_raw = mxcnd_stripe_read_page_raw;
	chip->ecc.read_oob = mxcnd_stripe_read_oob;
	chip->ecc.read_oob_raw = mxcnd_stripe_read_oob;
	chip->ecc.write_page = mxcnd_stripe_write_page;
	chip->ecc.write_page_raw = mxcnd_stripe_write_page_raw;
	chip->ecc.write_oob = mxcnd_stripe_write_oob;
	chip->ecc.write_oob_raw = mxcnd_stripe_write_oob;

	/* no BBT scan in nand_scan(): Sharp's table is read after it */
	chip->options |= NAND_SKIP_BBTSCAN | NAND_NO_SUBPAGE_WRITE;
	chip->bbt_td = NULL;
	chip->bbt_md = NULL;

	dev_info(host->dev, "page striping: %u+%u byte page, %u KiB block, %llu MiB\n",
		 mtd->writesize, mtd->oobsize, mtd->erasesize >> 10,
		 targetsize >> 20);

	return 0;
}

static int mxcnd_sharp_bbt_find(struct nand_chip *chip, const char *pattern,
				u8 *buf, int *version)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	int block, ret;

	for (block = SHARP_BBT_LAST; block >= SHARP_BBT_FIRST; block--) {
		struct mtd_oob_ops ops = {
			.mode = MTD_OPS_PLACE_OOB,
			.len = mtd->writesize,
			.datbuf = buf,
			.ooblen = mtd->oobsize,
			.oobbuf = buf + mtd->writesize,
		};
		/* the table is in the 3rd page of the block */
		loff_t offs = ((loff_t)block << chip->phys_erase_shift) +
			      2 * mtd->writesize;

		ret = mtd_read_oob(mtd, offs, &ops);
		if (ret < 0 && !mtd_is_bitflip(ret))
			continue;
		if (memcmp(buf + mtd->writesize, pattern, 4))
			continue;

		*version = buf[mtd->writesize + 4];
		return block;
	}

	return -ENOENT;
}

/*
 * Read-only use of Sharp's on-flash BBT (returns 1), fallback: in-memory
 * OOB scan (returns 0)
 */
static int mxcnd_stripe_bbt(struct mxc_nand_host *host)
{
	struct nand_chip *chip = &host->nand;
	struct mtd_info *mtd = nand_to_mtd(chip);
	int nblocks = nanddev_neraseblocks(&chip->base);
	int main_blk, mirr_blk, main_ver = 0, mirr_ver = 0, blk, ver;
	int b, bad = 0, reserved = 0;
	u8 *buf;

	buf = kmalloc(mtd->writesize + mtd->oobsize, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	main_blk = mxcnd_sharp_bbt_find(chip, "Bbt0", buf, &main_ver);
	mirr_blk = mxcnd_sharp_bbt_find(chip, "1tbB", buf, &mirr_ver);
	dev_info(host->dev, "Sharp BBT: main %d (v%d), mirror %d (v%d)\n",
		 main_blk, main_ver, mirr_blk, mirr_ver);

	/* choose like the stock check_create(): newer version, main if equal */
	if (main_blk >= 0 &&
	    (mirr_blk < 0 || (s8)(main_ver - mirr_ver) >= 0)) {
		blk = main_blk;
		ver = main_ver;
	} else {
		blk = mirr_blk;
		ver = mirr_ver;
	}

	if (blk >= 0 &&
	    mxcnd_sharp_bbt_find(chip, blk == main_blk ? "Bbt0" : "1tbB",
				 buf, &ver) == blk) {
		chip->bbt = kzalloc(DIV_ROUND_UP(nblocks, 4), GFP_KERNEL);
		if (!chip->bbt) {
			kfree(buf);
			return -ENOMEM;
		}

		for (b = 0; b < SHARP_BBT_ENTRIES; b++) {
			u8 v = (buf[b >> 2] >> ((b & 3) * 2)) & 0x3;

			if (v == 0x3)
				continue;
			mxcnd_stripe_bbt_mark(chip, b, v ? STRIPE_BBT_WORN :
					      STRIPE_BBT_FACTORY_BAD);
			if (++bad <= 20)
				dev_info(host->dev, "Sharp BBT: block %d (0x%09llx) %s\n",
					 b, (u64)b << chip->phys_erase_shift,
					 v ? "worn out" : "factory bad");
		}

		if (bad > SHARP_BBT_MAX_BAD) {
			dev_warn(host->dev, "Sharp BBT: %d bad blocks, ignoring the table\n",
				 bad);
			kfree(chip->bbt);
			chip->bbt = NULL;
		}
	} else {
		dev_warn(host->dev, "Sharp BBT not found\n");
	}
	kfree(buf);

	if (!chip->bbt) {
		/* reads the bad block markers (OOB[0] of the last page) only */
		dev_warn(host->dev, "falling back to an in-memory BBT scan\n");
		return nand_create_bbt(chip);
	}

	/* the stock kernel reserves the BBT area (mark_bbt_region()) */
	for (b = SHARP_BBT_FIRST; b < nblocks; b++) {
		u8 e = (chip->bbt[b >> 2] >> ((b & 3) * 2)) & 0x3;

		if (!e) {
			mxcnd_stripe_bbt_mark(chip, b, STRIPE_BBT_RESERVED);
			reserved++;
		}
	}

	mtd->ecc_stats.badblocks = bad;
	mtd->ecc_stats.bbtblocks = reserved;
	dev_info(host->dev, "Sharp BBT: using %s at block %d v%d: %d bad, %d reserved blocks\n",
		 blk == main_blk ? "main" : "mirror", blk, ver, bad, reserved);

	return 1;
}

/* after nand_scan(): BBT, write window, own erase/write hooks, stock size */
static int mxcnd_stripe_post_scan(struct mxc_nand_host *host)
{
	struct nand_chip *chip = &host->nand;
	struct mtd_info *mtd = nand_to_mtd(chip);
	u32 wofs = host->stripe_wr_dt[0], wlen = host->stripe_wr_dt[1];
	bool sharp_bbt;
	int ret;

	ret = mxcnd_stripe_bbt(host);
	if (ret < 0)
		return ret;
	sharp_bbt = ret > 0;

	/*
	 * Write window: eraseblock aligned, below the BBT area, and only
	 * with Sharp's BBT known (bad blocks must never be programmed).
	 */
	if (wlen) {
		if ((wofs | wlen) & (mtd->erasesize - 1) ||
		    (u64)wofs + wlen > (u64)SHARP_BBT_FIRST << chip->phys_erase_shift) {
			dev_err(host->dev, "page striping: invalid writable window 0x%x+0x%x, read-only\n",
				wofs, wlen);
		} else if (!sharp_bbt) {
			dev_err(host->dev, "page striping: no Sharp BBT, read-only\n");
		} else {
			host->stripe_wr_first = wofs >> chip->phys_erase_shift;
			host->stripe_wr_end = (wofs + wlen) >> chip->phys_erase_shift;
			host->stripe_wr = true;
		}
	}

	/* program/erase go through the AUTO_* code only, never exec_op */
	host->stripe_core_write_oob = mtd->_write_oob;
	chip->controller->controller_wp = true;	/* no STATUS via exec_op */
	if (!host->stripe_wr)
		mtd->flags &= ~MTD_WRITEABLE;
	mtd->_erase = mxcnd_stripe_mtd_erase;
	mtd->_write_oob = mxcnd_stripe_mtd_write_oob;
	mtd->_block_markbad = mxcnd_stripe_mtd_markbad;
	mtd->_panic_write = NULL;
	mtd->_lock = NULL;
	mtd->_unlock = NULL;

	/*
	 * The stock kernel drops the last logical eraseblock (its mtd->size
	 * is 32 bit): 2 * (2 GiB - 512 KiB). Keep that size.
	 */
	mtd->size -= mtd->erasesize;

	if (host->stripe_wr)
		dev_info(host->dev, "page striping: %llu bytes, WRITABLE only blocks %d..%d (0x%x..0x%x), rest read-only\n",
			 (unsigned long long)mtd->size, host->stripe_wr_first,
			 host->stripe_wr_end - 1, wofs, wofs + wlen);
	else
		dev_info(host->dev, "page striping: read-only, %llu bytes\n",
			 (unsigned long long)mtd->size);

	return 0;
}

static int mxcnd_attach_chip(struct nand_chip *chip)
{
	struct mtd_info *mtd = nand_to_mtd(chip);
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	struct device *dev = mtd->dev.parent;
	int ret;

	if (host->stripe) {
		ret = mxcnd_stripe_check_chip(chip);
		if (ret)
			return ret;
	}

	chip->ecc.bytes = host->devtype_data->eccbytes;
	host->eccsize = host->devtype_data->eccsize;
	chip->ecc.size = 512;

	switch (chip->ecc.engine_type) {
	case NAND_ECC_ENGINE_TYPE_ON_HOST:
		mtd_set_ooblayout(mtd, host->devtype_data->ooblayout);
		chip->ecc.read_page = mxc_nand_read_page;
		chip->ecc.read_page_raw = mxc_nand_read_page_raw;
		chip->ecc.read_oob = mxc_nand_read_oob;
		chip->ecc.write_page = mxc_nand_write_page_ecc;
		chip->ecc.write_page_raw = mxc_nand_write_page_raw;
		chip->ecc.write_oob = mxc_nand_write_oob;
		break;

	case NAND_ECC_ENGINE_TYPE_SOFT:
		chip->ecc.write_page_raw = nand_monolithic_write_page_raw;
		chip->ecc.read_page_raw = nand_monolithic_read_page_raw;
		break;

	default:
		return -EINVAL;
	}

	if (chip->bbt_options & NAND_BBT_USE_FLASH) {
		chip->bbt_td = &bbt_main_descr;
		chip->bbt_md = &bbt_mirror_descr;
	}

	/* Allocate the right size buffer now */
	devm_kfree(dev, (void *)host->data_buf);
	host->data_buf = devm_kzalloc(dev, mtd->writesize + mtd->oobsize,
				      GFP_KERNEL);
	if (!host->data_buf)
		return -ENOMEM;

	/* Call preset again, with correct writesize chip time */
	host->devtype_data->preset(mtd);

	if (!chip->ecc.bytes) {
		if (host->eccsize == 8)
			chip->ecc.bytes = 18;
		else if (host->eccsize == 4)
			chip->ecc.bytes = 9;
	}

	/*
	 * Experimentation shows that i.MX NFC can only handle up to 218 oob
	 * bytes. Limit used_oobsize to 218 so as to not confuse copy_spare()
	 * into copying invalid data to/from the spare IO buffer, as this
	 * might cause ECC data corruption when doing sub-page write to a
	 * partially written page.
	 */
	host->used_oobsize = min(mtd->oobsize, 218U);

	if (chip->ecc.engine_type == NAND_ECC_ENGINE_TYPE_ON_HOST) {
		if (is_imx21_nfc(host) || is_imx27_nfc(host))
			chip->ecc.strength = 1;
		else
			chip->ecc.strength = (host->eccsize == 4) ? 4 : 8;
	}

	if (host->stripe)
		return mxcnd_stripe_setup(chip);

	return 0;
}

static int mxcnd_setup_interface(struct nand_chip *chip, int chipnr,
				 const struct nand_interface_config *conf)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);

	return host->devtype_data->setup_interface(chip, chipnr, conf);
}

static void memff16_toio(void *buf, int n)
{
	__iomem u16 *t = buf;
	int i;

	for (i = 0; i < (n >> 1); i++)
		__raw_writew(0xffff, t++);
}

static void copy_page_to_sram(struct mtd_info *mtd, const void *buf, int buf_len)
{
	struct nand_chip *this = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(this);
	unsigned int no_subpages = mtd->writesize / 512;
	int oob_per_subpage, i;

	oob_per_subpage = (mtd->oobsize / no_subpages) & ~1;

	/*
	 * During a page write the i.MX NAND controller will read 512b from
	 * main_area0 SRAM, then oob_per_subpage bytes from spare0 SRAM, then
	 * 512b from main_area1 SRAM and so on until the full page is written.
	 * For software ECC we want to have a 1:1 mapping between the raw page
	 * data on the NAND chip and the view of the NAND core. This is
	 * necessary to make the NAND_CMD_RNDOUT read the data it expects.
	 * To accomplish this we have to write the data in the order the controller
	 * reads it. This is reversed in copy_page_from_sram() below.
	 *
	 * buf_len can either be the full page including the OOB or user data only.
	 * When it's user data only make sure that we fill up the rest of the
	 * SRAM with 0xff.
	 */
	for (i = 0; i < no_subpages; i++) {
		int now = min(buf_len, 512);

		if (now)
			memcpy16_toio(host->main_area0 + i * 512, buf, now);

		if (now < 512)
			memff16_toio(host->main_area0 + i * 512 + now, 512 - now);

		buf += 512;
		buf_len -= now;

		now = min(buf_len, oob_per_subpage);
		if (now)
			memcpy16_toio(host->spare0 + i * host->devtype_data->spare_len,
				      buf, now);

		if (now < oob_per_subpage)
			memff16_toio(host->spare0 + i * host->devtype_data->spare_len + now,
				     oob_per_subpage - now);

		buf += oob_per_subpage;
		buf_len -= now;
	}
}

static void copy_page_from_sram(struct mtd_info *mtd)
{
	struct nand_chip *this = mtd_to_nand(mtd);
	struct mxc_nand_host *host = nand_get_controller_data(this);
	void *buf = host->data_buf;
	unsigned int no_subpages = mtd->writesize / 512;
	int oob_per_subpage, i;

	/* mtd->writesize is not set during ident scanning */
	if (!no_subpages)
		no_subpages = 1;

	oob_per_subpage = (mtd->oobsize / no_subpages) & ~1;

	for (i = 0; i < no_subpages; i++) {
		memcpy16_fromio(buf, host->main_area0 + i * 512, 512);
		buf += 512;

		memcpy16_fromio(buf, host->spare0 + i * host->devtype_data->spare_len,
				oob_per_subpage);
		buf += oob_per_subpage;
	}
}

static int mxcnd_do_exec_op(struct nand_chip *chip,
			    const struct nand_subop *op)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);
	struct mtd_info *mtd = nand_to_mtd(chip);
	int i, j, buf_len;
	void *buf_read = NULL;
	const void *buf_write = NULL;
	const struct nand_op_instr *instr;
	bool readid = false;
	bool statusreq = false;

	for (i = 0; i < op->ninstrs; i++) {
		instr = &op->instrs[i];

		switch (instr->type) {
		case NAND_OP_WAITRDY_INSTR:
			/* NFC handles R/B internally, nothing to do here */
			break;
		case NAND_OP_CMD_INSTR:
			host->devtype_data->send_cmd(host, instr->ctx.cmd.opcode, true);

			if (instr->ctx.cmd.opcode == NAND_CMD_READID)
				readid = true;
			if (instr->ctx.cmd.opcode == NAND_CMD_STATUS)
				statusreq = true;

			break;
		case NAND_OP_ADDR_INSTR:
			for (j = 0; j < instr->ctx.addr.naddrs; j++) {
				bool islast = j == instr->ctx.addr.naddrs - 1;
				host->devtype_data->send_addr(host, instr->ctx.addr.addrs[j], islast);
			}
			break;
		case NAND_OP_DATA_OUT_INSTR:
			buf_write = instr->ctx.data.buf.out;
			buf_len = instr->ctx.data.len;

			if (chip->ecc.engine_type == NAND_ECC_ENGINE_TYPE_ON_HOST)
				memcpy32_toio(host->main_area0, buf_write, buf_len);
			else
				copy_page_to_sram(mtd, buf_write, buf_len);

			host->devtype_data->send_page(mtd, NFC_INPUT);

			break;
		case NAND_OP_DATA_IN_INSTR:

			buf_read = instr->ctx.data.buf.in;
			buf_len = instr->ctx.data.len;

			if (readid) {
				host->devtype_data->send_read_id(host);
				readid = false;

				memcpy32_fromio(host->data_buf, host->main_area0, buf_len * 2);

				if (chip->options & NAND_BUSWIDTH_16) {
					u8 *bufr = buf_read;
					u16 *bufw = host->data_buf;
					for (j = 0; j < buf_len; j++)
						bufr[j] = bufw[j];
				} else {
					memcpy(buf_read, host->data_buf, buf_len);
				}
				break;
			}

			if (statusreq) {
				*(u8*)buf_read = host->devtype_data->get_dev_status(host);
				statusreq = false;
				break;
			}

			host->devtype_data->read_page(chip);

			if (chip->ecc.engine_type == NAND_ECC_ENGINE_TYPE_ON_HOST) {
				if (IS_ALIGNED(buf_len, 4)) {
					memcpy32_fromio(buf_read, host->main_area0, buf_len);
				} else {
					memcpy32_fromio(host->data_buf, host->main_area0, mtd->writesize);
					memcpy(buf_read, host->data_buf, buf_len);
				}
			} else {
				copy_page_from_sram(mtd);
				memcpy(buf_read, host->data_buf, buf_len);
			}

			break;
		}
	}

	return 0;
}

#define MAX_DATA_SIZE	(4096 + 512)

static const struct nand_op_parser mxcnd_op_parser = NAND_OP_PARSER(
	NAND_OP_PARSER_PATTERN(mxcnd_do_exec_op,
			       NAND_OP_PARSER_PAT_CMD_ELEM(false),
			       NAND_OP_PARSER_PAT_ADDR_ELEM(true, 7),
			       NAND_OP_PARSER_PAT_CMD_ELEM(true),
			       NAND_OP_PARSER_PAT_WAITRDY_ELEM(true),
			       NAND_OP_PARSER_PAT_DATA_IN_ELEM(true, MAX_DATA_SIZE)),
	NAND_OP_PARSER_PATTERN(mxcnd_do_exec_op,
			       NAND_OP_PARSER_PAT_CMD_ELEM(false),
			       NAND_OP_PARSER_PAT_ADDR_ELEM(false, 7),
			       NAND_OP_PARSER_PAT_DATA_OUT_ELEM(false, MAX_DATA_SIZE),
			       NAND_OP_PARSER_PAT_CMD_ELEM(false),
			       NAND_OP_PARSER_PAT_WAITRDY_ELEM(true)),
	NAND_OP_PARSER_PATTERN(mxcnd_do_exec_op,
			       NAND_OP_PARSER_PAT_CMD_ELEM(false),
			       NAND_OP_PARSER_PAT_ADDR_ELEM(false, 7),
			       NAND_OP_PARSER_PAT_DATA_OUT_ELEM(false, MAX_DATA_SIZE),
			       NAND_OP_PARSER_PAT_CMD_ELEM(true),
			       NAND_OP_PARSER_PAT_WAITRDY_ELEM(true)),
	);

static int mxcnd_exec_op(struct nand_chip *chip,
			 const struct nand_operation *op, bool check_only)
{
	struct mxc_nand_host *host = nand_get_controller_data(chip);

	if (host->stripe) {
		int ret = mxcnd_stripe_check_op(host, op);

		if (ret) {
			if (!check_only)
				dev_warn_ratelimited(host->dev,
						     "page striping: refused NAND operation (%d)\n",
						     ret);
			return ret;
		}
	}

	return nand_op_parser_exec_op(chip, &mxcnd_op_parser,
				      op, check_only);
}

static const struct nand_controller_ops mxcnd_controller_ops = {
	.attach_chip = mxcnd_attach_chip,
	.setup_interface = mxcnd_setup_interface,
	.exec_op = mxcnd_exec_op,
};

static int mxcnd_probe(struct platform_device *pdev)
{
	struct nand_chip *this;
	struct mtd_info *mtd;
	struct mxc_nand_host *host;
	int err = 0;

	/* Allocate memory for MTD device structure and private data */
	host = devm_kzalloc(&pdev->dev, sizeof(struct mxc_nand_host),
			GFP_KERNEL);
	if (!host)
		return -ENOMEM;

	/* allocate a temporary buffer for the nand_scan_ident() */
	host->data_buf = devm_kzalloc(&pdev->dev, PAGE_SIZE, GFP_KERNEL);
	if (!host->data_buf)
		return -ENOMEM;

	host->dev = &pdev->dev;
	/* structures must be linked */
	this = &host->nand;
	mtd = nand_to_mtd(this);
	mtd->dev.parent = &pdev->dev;
	mtd->name = DRIVER_NAME;

	/* 50 us command delay time */
	this->legacy.chip_delay = 5;

	nand_set_controller_data(this, host);
	nand_set_flash_node(this, pdev->dev.of_node);

	host->clk = devm_clk_get(&pdev->dev, NULL);
	if (IS_ERR(host->clk))
		return PTR_ERR(host->clk);

	host->devtype_data = device_get_match_data(&pdev->dev);

	host->stripe = of_property_read_bool(pdev->dev.of_node,
					     "fsl,sharp-page-striping");
	if (host->stripe && host->devtype_data != &imx51_nand_devtype_data) {
		dev_err(&pdev->dev, "page striping is only supported on i.MX51\n");
		return -EINVAL;
	}
	if (host->stripe)
		of_property_read_u32_array(pdev->dev.of_node,
					   "fsl,sharp-striping-writable",
					   host->stripe_wr_dt, 2);

	if (!host->devtype_data->setup_interface)
		this->options |= NAND_KEEP_TIMINGS;

	if (host->devtype_data->needs_ip) {
		host->regs_ip = devm_platform_ioremap_resource(pdev, 0);
		if (IS_ERR(host->regs_ip))
			return PTR_ERR(host->regs_ip);

		host->base = devm_platform_ioremap_resource(pdev, 1);
	} else {
		host->base = devm_platform_ioremap_resource(pdev, 0);
	}

	if (IS_ERR(host->base))
		return PTR_ERR(host->base);

	host->main_area0 = host->base;

	if (host->devtype_data->regs_offset)
		host->regs = host->base + host->devtype_data->regs_offset;
	host->spare0 = host->base + host->devtype_data->spare0_offset;
	if (host->devtype_data->axi_offset)
		host->regs_axi = host->base + host->devtype_data->axi_offset;

	this->legacy.select_chip = host->devtype_data->select_chip;

	init_completion(&host->op_completion);

	host->irq = platform_get_irq(pdev, 0);
	if (host->irq < 0)
		return host->irq;

	/*
	 * Use host->devtype_data->irq_control() here instead of irq_control()
	 * because we must not disable_irq_nosync without having requested the
	 * irq.
	 */
	host->devtype_data->irq_control(host, 0);

	err = devm_request_irq(&pdev->dev, host->irq, mxc_nfc_irq,
			0, DRIVER_NAME, host);
	if (err)
		return err;

	err = clk_prepare_enable(host->clk);
	if (err)
		return err;
	host->clk_act = 1;

	/*
	 * Now that we "own" the interrupt make sure the interrupt mask bit is
	 * cleared on i.MX21. Otherwise we can't read the interrupt status bit
	 * on this machine.
	 */
	if (host->devtype_data->irqpending_quirk) {
		disable_irq_nosync(host->irq);
		host->devtype_data->irq_control(host, 1);
	}

	if (host->stripe)
		mxcnd_stripe_pre_scan(host);

	/* Scan the NAND device */
	this->legacy.dummy_controller.ops = &mxcnd_controller_ops;
	err = nand_scan(this, is_imx25_nfc(host) ? 4 : 1);
	if (err)
		goto escan;

	if (host->stripe) {
		err = mxcnd_stripe_post_scan(host);
		if (err)
			goto cleanup_nand;
	}

	/* Register the partitions */
	err = mtd_device_parse_register(mtd, host->stripe ? stripe_part_probes :
					part_probes, NULL, NULL, 0);
	if (err)
		goto cleanup_nand;

	platform_set_drvdata(pdev, host);

	return 0;

cleanup_nand:
	nand_cleanup(this);
escan:
	if (host->clk_act)
		clk_disable_unprepare(host->clk);

	return err;
}

static void mxcnd_remove(struct platform_device *pdev)
{
	struct mxc_nand_host *host = platform_get_drvdata(pdev);
	struct nand_chip *chip = &host->nand;
	int ret;

	ret = mtd_device_unregister(nand_to_mtd(chip));
	WARN_ON(ret);
	nand_cleanup(chip);
	if (host->clk_act)
		clk_disable_unprepare(host->clk);
}

static struct platform_driver mxcnd_driver = {
	.driver = {
		   .name = DRIVER_NAME,
		   .of_match_table = mxcnd_dt_ids,
	},
	.probe = mxcnd_probe,
	.remove = mxcnd_remove,
};
module_platform_driver(mxcnd_driver);

MODULE_AUTHOR("Freescale Semiconductor, Inc.");
MODULE_DESCRIPTION("MXC NAND MTD driver");
MODULE_LICENSE("GPL");
