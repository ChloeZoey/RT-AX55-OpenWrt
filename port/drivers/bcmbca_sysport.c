// SPDX-License-Identifier: GPL-2.0
/*
 * Broadcom BCA SYSTEMPORT v2.0 Ethernet MAC (BCM47622 / BCM6755 family).
 *
 * This is NOT the block driven by drivers/net/ethernet/broadcom/bcmsysport.c:
 * UniMAC/RBUF/TBUF sit at the same offsets, but RDMA, TDMA and the interrupt
 * blocks are a different generation (on-chip descriptor RAM, per-ring
 * producer/consumer indices, write-port TX submission).
 *
 * Written from Broadcom's GPL sources:
 *   - U-Boot drivers/net/bcmbca/bcmbca_sysport_v2.[ch]   (init/TX/RX sequence)
 *   - U-Boot drivers/net/bcmbca/bcm_ethsw_phy.c          (internal GPHY power-up)
 *   - shared/opensource/include/bcm963xx/47622_map_part.h (register layout)
 * Copies are kept under reference/ in the porting project.
 *
 * STATUS: compile-tested only. Never run on hardware. Register values that
 * could be checked were compared with a dump of the stock firmware's live
 * configuration (stock/device-info/regdump-*.txt).
 *
 * Bring-up simplifications, to revisit once it passes traffic:
 *   - Interrupts are optional. The routing was inferred from a register
 *     dump of the stock firmware and works on the RT-AX55 (both ports); a
 *     slow hrtimer still polls as a safety net, and without "interrupts"
 *     in DT it polls fast.
 *   - RX copies out of fixed per-slot buffers (as U-Boot does) instead of
 *     swapping buffers into the on-chip descriptor RAM.
 *   - One TX ring, at most SP_TX_INFLIGHT frames outstanding.
 */

#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/etherdevice.h>
#include <linux/hrtimer.h>
#include <linux/if_vlan.h>
#include <linux/interrupt.h>
#include <linux/version.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/of.h>
#include <linux/of_mdio.h>
#include <linux/of_net.h>
#include <linux/phy.h>
#include <linux/platform_device.h>
#include <linux/prefetch.h>
#include <linux/regmap.h>
#include <net/checksum.h>

/*
 * rxcsum: the receive copy also sums the frame's payload and hands the
 * stack the result (CHECKSUM_COMPLETE), so GRO and TCP do not read the
 * frame a second time.  Can be changed while running:
 * /sys/module/bcmbca_sysport/parameters/rxcsum
 */
static bool sp_rxcsum = true;
module_param_named(rxcsum, sp_rxcsum, bool, 0644);

/* Block offsets inside one SYSTEMPORT instance (47622_map_part.h) */
#define SP_TOPCTRL		0x0000
#define SP_RBUF			0x0400
#define SP_UMAC			0x0800
#define SP_RDMA			0x2000
#define SP_TDMA			0x4000

/* TOPCTRL */
#define TOPCTRL_REV_CNTL	0x00
#define TOPCTRL_RX_FLUSH_CNTL	0x04
#define TOPCTRL_TX_FLUSH_CNTL	0x08

/* RBUF */
#define RBUF_CONTROL		0x00
#define  RBUF_RSB_MODE		GENMASK(1, 0)
#define  RBUF_4B_ALIGN		BIT(2)
#define  RBUF_BTAG_STRIP	BIT(3)
#define  RBUF_BAD_PKT_DISCARD	BIT(4)
#define RBUF_PKT_RDY_THRESH	0x04

/* UniMAC (standard layout) */
#define UMAC_CMD		0x08
#define  CMD_TX_EN		BIT(0)
#define  CMD_RX_EN		BIT(1)
#define  CMD_SPEED		GENMASK(3, 2)
#define  CMD_PROMISC		BIT(4)
#define  CMD_PAD_EN		BIT(5)
#define  CMD_CRC_FWD		BIT(6)
#define  CMD_HD_EN		BIT(10)
#define  CMD_SW_RESET		BIT(13)
/*
 * CMD as the stock firmware leaves it on both ports (regdump 2026-12-08), minus
 * TX_EN/RX_EN: 1000 Mb/s, promiscuous, CRC forwarded, plus bits 7, 9, 10, 15,
 * 23, 24 whose meaning on this UniMAC variant is not confirmed. Using the
 * known-working value rather than guessing; note CRC_FWD means RX lengths
 * include the 4-byte FCS.
 */
#define  CMD_STOCK		0x018600d8
#define UMAC_MAC0		0x0c
#define UMAC_MAC1		0x10
#define UMAC_FRM_LEN		0x14

/* RDMA: 8-byte descriptors live in on-chip RAM at offset 0 */
#define RDMA_DESC(i)		((i) * 8)
#define RDMA_CONTROL		0x1080
#define  RDMA_EN		BIT(0)
#define RDMA_STATUS		0x1084
#define  RDMA_STATUS_BUSY	GENMASK(1, 0)	/* disabled | desc RAM busy */
#define RDMA_LOCRAM_DESCRING_SIZE(q)	(0x10b0 + (q) * 4)
#define  RDMA_RING_EN		BIT(17)
#define RDMA_PKTBUF_SIZE(q)	(0x10d0 + (q) * 4)
#define RDMA_PINDEX(q)		(0x10f0 + (q) * 4)
#define RDMA_CINDEX(q)		(0x1110 + (q) * 4)
#define RDMA_DDR_DESC_RING_START(i)	(0x1170 + (i) * 4)
#define RDMA_DDR_DESC_RING_SIZE(q)	(0x11b0 + (q) * 4)

/* descriptor word 1: addr_hi[7:0] status[17:8] length[31:18] */
#define DESC_LEN		GENMASK(31, 18)

/* TDMA (47622 layout; 6756/6764 insert 0x80 before DESC_READ_CMD) */
#define TDMA_WRITE_PORT_LO(r)	((r) * 8)
#define TDMA_WRITE_PORT_HI(r)	((r) * 8 + 4)
#define TDMA_DESC_RING_CONTROL(r)	(0x0200 + (r) * 4)
#define  TDMA_RING_EN		BIT(1)
#define TDMA_DESC_RING_MAX_THRESHOLD(r)	(0x0380 + (r) * 4)
#define TDMA_DESC_RING_INTR_CONTROL(r)	(0x0400 + (r) * 4)
#define TDMA_DESC_RING_PC_INDEX(r)	(0x0480 + (r) * 4)
#define TDMA_DESC_RING_MAPPING(r)	(0x0500 + (r) * 4)
#define  TDMA_MAPPING_IGNORE_STATUS	BIT(6)
#define TDMA_DDR_DESC_RING_START(i)	(0x0600 + (i) * 4)
#define TDMA_DDR_DESC_RING_SIZE(r)	(0x0700 + (r) * 4)
#define TDMA_DDR_DESC_RING_PUSH_TIMER(r) (0x0800 + (r) * 4)
#define TDMA_CONTROL		0x0884
#define  TDMA_EN		BIT(0)
#define  TDMA_TSB_EN		BIT(1)
#define  TDMA_RING_CFG		BIT(19)
#define  TDMA_ACB_EN		BIT(27)
#define TDMA_STATUS		0x0888
#define  TDMA_STATUS_BUSY	GENMASK(1, 0)	/* disabled | LL RAM init busy */
#define TDMA_TIER1_ARBITER_CTRL(i)	(0x0890 + (i) * 4)
#define TDMA_TIER1_ARBITER_QUEUE_EN(i)	(0x08b0 + (i) * 4)
#define TDMA_TIER2_ARBITER_CTRL		0x08d0

/*
 * Interrupts (inferred, see stock/device-info/regdump-*.txt):
 *   Each SYSTEMPORT has six outputs to the GIC. INTC_MAPPING holds a 2-bit
 *   source select per output (0 = TDMA buffer done, 1 = RDMA buffer done,
 *   2 = CSB/TX misc, 3 = PSB/RX misc). Stock runs MAPPING_0 = 0x1: output 0
 *   is RX done ("RXQ" IRQ in the stock log), output 1 is TX done ("recycle").
 *   Output n has a level-2 block at INTRL2(n); bit q = queue/ring q. Stock
 *   leaves only bit 0 unmasked in blocks 0 and 1, and its TX block mask was
 *   seen toggling between two dumps (mask in the handler, unmask after poll).
 */
#define SP_INTC_MAPPING_1	0x8300
#define SP_INTC_MAPPING_0	0x8304
#define SP_INTRL2(n)		(0x8200 + (n) * 0x20)
#define  INTRL2_STATUS		0x00
#define  INTRL2_CLEAR		0x08
#define  INTRL2_MASK_STATUS	0x0c
#define  INTRL2_MASK_SET	0x10
#define  INTRL2_MASK_CLEAR	0x14
#define SP_IRQ_RX		0	/* output index */
#define SP_IRQ_TX		1
#define RDMA_BUFDONE_INTR_CFG(q)	(0x1130 + (q) * 4)
#define  RDMA_BUFDONE_STOCK_TIMEOUT	0x00a00000	/* stock: 0x00a00020 */
/*
 * TX-done interrupt: timeout in [31:16], frame threshold in the low bits.
 * Stock uses 0x033a0080 (128 frames) with its deep DDR ring; with at most
 * SP_TX_INFLIGHT frames outstanding that never triggers and every batch
 * waits for the timeout (measured: 173 Mbit/s). Two frames gives 710.
 */
#define  TDMA_INTR_CONTROL_IRQ	0x00400002

/* TX descriptor HI word: length, SOP|EOP, append CRC */
#define TXDESC_HI(len)		(((u32)(len) << 18) | (3u << 16) | BIT(11))

/* Shared MISC block (offsets from 0x80411000), reached through a syscon */
#define MISC_CROSSBAR3X2_CONTROL	0x04
#define MISC_RGMII_CNTRL		0x20
#define  RGMII_EN			BIT(0)
#define  RGMII_ID_MODE_DIS		BIT(1)
#define  RGMII_MII_MODE			GENMASK(4, 2)
#define  RGMII_CNTRL_STOCK		0x00001e0d /* EN, ID mode on, MII mode 3 (ext GPHY) */
#define MISC_RGMII_RX_CLOCK_DELAY_CNTRL	0x28
#define  RGMII_RX_CLOCK_DELAY_STOCK	0x000000f8
#define MISC_SEGPHY_TEST_CNTRL		0xbc
#define MISC_SEGPHY_CNTRL		0xc0
#define  SPHY_IDDQ_BIAS			BIT(0)
#define  SPHY_EXT_PWR_DOWN		BIT(1)
#define  SPHY_IDDQ_GLOBAL_PWR		BIT(3)
#define  SPHY_RESET			BIT(5)
#define  SPHY_PHYAD			GENMASK(12, 8)

#define SP_RX_LOG2		7		/* U-Boot value for 47622 */
#define SP_RX_RING		BIT(SP_RX_LOG2)
#define SP_BUF_LOG2		11
#define SP_BUF_SIZE		BIT(SP_BUF_LOG2)
#define SP_MAX_FRAME		1536
#define SP_TX_INFLIGHT		8		/* below MAX_THRESHOLD (9) */
#define SP_POLL_IDLE_NS		(1000 * NSEC_PER_USEC)
#define SP_POLL_IRQ_NS		(20 * NSEC_PER_MSEC)	/* safety net in IRQ mode */
#define SP_POLL_BUSY_NS		(100 * NSEC_PER_USEC)

struct sp_tx_slot {
	struct sk_buff	*skb;
	dma_addr_t	dma;
	unsigned int	len;
};

struct sp_priv {
	struct device		*dev;
	struct net_device	*ndev;
	void __iomem		*base;
	struct regmap		*misc;

	struct napi_struct	napi;
	struct hrtimer		timer;
	bool			busy;
	int			irq_rx, irq_tx;	/* <= 0: polling only */

	void			*rx_buf[SP_RX_RING];
	dma_addr_t		rx_dma[SP_RX_RING];
	u16			rx_cidx;

	spinlock_t		tx_lock;
	struct sp_tx_slot	tx[SP_TX_INFLIGHT];
	u16			tx_pidx;	/* frames submitted */
	u16			tx_cidx;	/* frames reclaimed */

	int			speed, duplex, link;
};

static inline u32 sp_rd(struct sp_priv *p, u32 off)
{
	return readl(p->base + off);
}

static inline void sp_wr(struct sp_priv *p, u32 off, u32 val)
{
	writel(val, p->base + off);
}

static void sp_set_mac(struct sp_priv *p, const u8 *a)
{
	sp_wr(p, SP_UMAC + UMAC_MAC0, (a[0] << 24) | (a[1] << 16) | (a[2] << 8) | a[3]);
	sp_wr(p, SP_UMAC + UMAC_MAC1, (a[4] << 8) | a[5]);
}

/* __sp_init() in bcmbca_sysport_v2.c, same order */
static void sp_hw_init(struct sp_priv *p)
{
	u32 v;
	int i;

	v = sp_rd(p, SP_RBUF + RBUF_CONTROL);
	v &= ~(RBUF_RSB_MODE | RBUF_4B_ALIGN | RBUF_BTAG_STRIP);
	v |= RBUF_BAD_PKT_DISCARD;
	sp_wr(p, SP_RBUF + RBUF_CONTROL, v);
	sp_wr(p, SP_RBUF + RBUF_PKT_RDY_THRESH, 0x80);

	sp_wr(p, SP_RDMA + RDMA_LOCRAM_DESCRING_SIZE(0), RDMA_RING_EN | SP_RX_RING);
	sp_wr(p, SP_RDMA + RDMA_PKTBUF_SIZE(0), SP_BUF_LOG2);
	sp_wr(p, SP_RDMA + RDMA_CINDEX(0), 0);
	sp_wr(p, SP_RDMA + RDMA_PINDEX(0), 0);
	sp_wr(p, SP_RDMA + RDMA_DDR_DESC_RING_START(0), 0);
	sp_wr(p, SP_RDMA + RDMA_DDR_DESC_RING_START(1), 0);
	for (i = 0; i < SP_RX_RING; i++) {
		sp_wr(p, SP_RDMA + RDMA_DESC(i), lower_32_bits(p->rx_dma[i]));
		sp_wr(p, SP_RDMA + RDMA_DESC(i) + 4,
		      FIELD_PREP(DESC_LEN, SP_BUF_SIZE));
	}
	sp_wr(p, SP_RDMA + RDMA_DDR_DESC_RING_SIZE(0), SP_RX_LOG2);
	p->rx_cidx = 0;

	sp_wr(p, SP_TDMA + TDMA_DESC_RING_CONTROL(0), TDMA_RING_EN);
	sp_wr(p, SP_TDMA + TDMA_DESC_RING_PC_INDEX(0), 0);
	sp_wr(p, SP_TDMA + TDMA_DDR_DESC_RING_START(0), 0);
	sp_wr(p, SP_TDMA + TDMA_DDR_DESC_RING_START(1), 0);
	sp_wr(p, SP_TDMA + TDMA_DESC_RING_MAPPING(0), TDMA_MAPPING_IGNORE_STATUS);
	sp_wr(p, SP_TDMA + TDMA_DDR_DESC_RING_PUSH_TIMER(0), 1);
	sp_wr(p, SP_TDMA + TDMA_DDR_DESC_RING_SIZE(0), 0);
	sp_wr(p, SP_TDMA + TDMA_DESC_RING_INTR_CONTROL(0),
	      p->irq_tx > 0 ? TDMA_INTR_CONTROL_IRQ : 0x3);
	sp_wr(p, SP_TDMA + TDMA_DESC_RING_MAX_THRESHOLD(0), 0x00100009);
	sp_wr(p, SP_TDMA + TDMA_TIER2_ARBITER_CTRL, 1);
	for (i = 0; i < 4; i++) {
		sp_wr(p, SP_TDMA + TDMA_TIER1_ARBITER_CTRL(i), 1);
		sp_wr(p, SP_TDMA + TDMA_TIER1_ARBITER_QUEUE_EN(i), 0xffu << (i * 8));
	}
	v = sp_rd(p, SP_TDMA + TDMA_CONTROL);
	v &= ~(TDMA_TSB_EN | TDMA_RING_CFG | TDMA_ACB_EN);
	sp_wr(p, SP_TDMA + TDMA_CONTROL, v);
	sp_wr(p, SP_TDMA + TDMA_TIER1_ARBITER_QUEUE_EN(0), 0x1);
	p->tx_pidx = 0;
	p->tx_cidx = 0;

	/* everything masked; sp_irq_enable() opens bit 0 of the two we use */
	for (i = 0; i < 6; i++) {
		sp_wr(p, SP_INTRL2(i) + INTRL2_MASK_SET, 0xffffffff);
		sp_wr(p, SP_INTRL2(i) + INTRL2_CLEAR, 0xffffffff);
	}
	if (p->irq_rx > 0) {
		sp_wr(p, SP_INTC_MAPPING_1, 0);
		sp_wr(p, SP_INTC_MAPPING_0, 1);	/* out0 = RDMA done, out1 = TDMA done */
		/* interrupt on the first buffer, stock timeout */
		sp_wr(p, SP_RDMA + RDMA_BUFDONE_INTR_CFG(0), RDMA_BUFDONE_STOCK_TIMEOUT | 1);
	}
}

static void sp_irq_enable(struct sp_priv *p)
{
	if (p->irq_rx > 0) {
		sp_wr(p, SP_INTRL2(SP_IRQ_RX) + INTRL2_CLEAR, BIT(0));
		sp_wr(p, SP_INTRL2(SP_IRQ_RX) + INTRL2_MASK_CLEAR, BIT(0));
	}
	if (p->irq_tx > 0) {
		sp_wr(p, SP_INTRL2(SP_IRQ_TX) + INTRL2_CLEAR, BIT(0));
		sp_wr(p, SP_INTRL2(SP_IRQ_TX) + INTRL2_MASK_CLEAR, BIT(0));
	}
}

static irqreturn_t sp_isr(int irq, void *data)
{
	struct sp_priv *p = data;
	int out = irq == p->irq_rx ? SP_IRQ_RX : SP_IRQ_TX;

	if (!(sp_rd(p, SP_INTRL2(out) + INTRL2_STATUS) &
	      ~sp_rd(p, SP_INTRL2(out) + INTRL2_MASK_STATUS)))
		return IRQ_NONE;

	sp_wr(p, SP_INTRL2(out) + INTRL2_MASK_SET, BIT(0));
	napi_schedule(&p->napi);
	return IRQ_HANDLED;
}

static int sp_dma_enable(struct sp_priv *p)
{
	u32 v;
	int ret;

	sp_wr(p, SP_RDMA + RDMA_CONTROL, sp_rd(p, SP_RDMA + RDMA_CONTROL) | RDMA_EN);
	ret = readl_poll_timeout(p->base + SP_RDMA + RDMA_STATUS, v,
				 !(v & RDMA_STATUS_BUSY), 10, 10000);
	if (ret) {
		netdev_err(p->ndev, "RDMA did not start (status %08x)\n", v);
		return ret;
	}

	sp_wr(p, SP_TDMA + TDMA_CONTROL, sp_rd(p, SP_TDMA + TDMA_CONTROL) | TDMA_EN);
	/* Only "disabled" (bit 0) is checked: the stock firmware runs with
	 * bit 1 permanently set in this register.
	 */
	ret = readl_poll_timeout(p->base + SP_TDMA + TDMA_STATUS, v,
				 !(v & BIT(0)), 10, 10000);
	if (ret)
		netdev_err(p->ndev, "TDMA did not start (status %08x)\n", v);
	return ret;
}

/* sysport_reset() in bcmbca_sysport_v2.c, without the PMC reset */
static void sp_hw_stop(struct sp_priv *p)
{
	u32 v;

	v = sp_rd(p, SP_UMAC + UMAC_CMD);
	sp_wr(p, SP_UMAC + UMAC_CMD, v & ~CMD_RX_EN);
	usleep_range(1000, 2000);

	sp_wr(p, SP_RDMA + RDMA_CONTROL, sp_rd(p, SP_RDMA + RDMA_CONTROL) & ~RDMA_EN);
	sp_wr(p, SP_TOPCTRL + TOPCTRL_RX_FLUSH_CNTL, 1);
	sp_wr(p, SP_TDMA + TDMA_CONTROL, sp_rd(p, SP_TDMA + TDMA_CONTROL) & ~TDMA_EN);

	readl_poll_timeout(p->base + SP_TDMA + TDMA_DESC_RING_PC_INDEX(0), v,
			   (v & 0xffff) == (v >> 16), 1000, 100000);
	sp_wr(p, SP_TDMA + TDMA_DESC_RING_PC_INDEX(0), 0);

	v = sp_rd(p, SP_UMAC + UMAC_CMD);
	sp_wr(p, SP_UMAC + UMAC_CMD, v & ~CMD_TX_EN);
	sp_wr(p, SP_TOPCTRL + TOPCTRL_TX_FLUSH_CNTL, 1);
	usleep_range(100, 200);
	sp_wr(p, SP_TOPCTRL + TOPCTRL_RX_FLUSH_CNTL, 0);
	sp_wr(p, SP_TOPCTRL + TOPCTRL_TX_FLUSH_CNTL, 0);
}

/* Free the frames the hardware has sent.  Called with tx_lock held. */
static void sp_tx_reclaim_locked(struct sp_priv *p, bool all)
{
	struct net_device *ndev = p->ndev;
	unsigned int pkts = 0, bytes = 0;
	u16 hw_cidx;

	hw_cidx = sp_rd(p, SP_TDMA + TDMA_DESC_RING_PC_INDEX(0)) >> 16;
	if (all)
		hw_cidx = p->tx_pidx;
	while (p->tx_cidx != hw_cidx) {
		struct sp_tx_slot *s = &p->tx[p->tx_cidx % SP_TX_INFLIGHT];

		if (s->skb) {
			dma_unmap_single(p->dev, s->dma, s->len, DMA_TO_DEVICE);
			pkts++;
			bytes += s->skb->len;
			dev_consume_skb_any(s->skb);
			s->skb = NULL;
		}
		p->tx_cidx++;
	}
	if (pkts) {
		dev_sw_netstats_tx_add(ndev, pkts, bytes);
		netdev_completed_queue(ndev, pkts, bytes);
	}
}

static void sp_tx_reclaim(struct sp_priv *p, bool all)
{
	struct net_device *ndev = p->ndev;

	spin_lock(&p->tx_lock);
	sp_tx_reclaim_locked(p, all);
	spin_unlock(&p->tx_lock);

	if (netif_queue_stopped(ndev) &&
	    (u16)(p->tx_pidx - p->tx_cidx) < SP_TX_INFLIGHT)
		netif_wake_queue(ndev);
}

static netdev_tx_t sp_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct sp_priv *p = netdev_priv(ndev);
	struct sp_tx_slot *s;
	dma_addr_t dma;

	if (skb_put_padto(skb, ETH_ZLEN))
		return NETDEV_TX_OK;
	if (skb->len > SP_MAX_FRAME || skb_linearize(skb)) {
		dev_kfree_skb_any(skb);
		ndev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}

	dma = dma_map_single(p->dev, skb->data, skb->len, DMA_TO_DEVICE);
	if (dma_mapping_error(p->dev, dma)) {
		dev_kfree_skb_any(skb);
		ndev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}

	spin_lock_bh(&p->tx_lock);
	/* window full: the hardware may have finished frames whose interrupt
	 * has not been handled yet; look before giving up */
	if ((u16)(p->tx_pidx - p->tx_cidx) >= SP_TX_INFLIGHT)
		sp_tx_reclaim_locked(p, false);
	if ((u16)(p->tx_pidx - p->tx_cidx) >= SP_TX_INFLIGHT) {
		spin_unlock_bh(&p->tx_lock);
		dma_unmap_single(p->dev, dma, skb->len, DMA_TO_DEVICE);
		netif_stop_queue(ndev);
		return NETDEV_TX_BUSY;
	}
	s = &p->tx[p->tx_pidx % SP_TX_INFLIGHT];
	s->skb = skb;
	s->dma = dma;
	s->len = skb->len;
	p->tx_pidx++;
	netdev_sent_queue(ndev, skb->len);

	/* LO then HI: the HI write is what queues the descriptor */
	sp_wr(p, SP_TDMA + TDMA_WRITE_PORT_LO(0), lower_32_bits(dma));
	sp_wr(p, SP_TDMA + TDMA_WRITE_PORT_HI(0), TXDESC_HI(skb->len));

	/* same look before stopping the queue: each stop costs an interrupt
	 * and a pass through the queueing layer to start it again */
	if ((u16)(p->tx_pidx - p->tx_cidx) >= SP_TX_INFLIGHT)
		sp_tx_reclaim_locked(p, false);
	if ((u16)(p->tx_pidx - p->tx_cidx) >= SP_TX_INFLIGHT)
		netif_stop_queue(ndev);
	spin_unlock_bh(&p->tx_lock);

	p->busy = true;
	return NETDEV_TX_OK;
}

/* give the slots up to rx_cidx back to the hardware */
#define SP_RX_RETURN_EVERY	16

static int sp_rx(struct sp_priv *p, int budget)
{
	struct net_device *ndev = p->ndev;
	u16 pidx = p->rx_cidx, returned = p->rx_cidx;
	int done = 0;

	while (done < budget) {
		unsigned int slot = p->rx_cidx % SP_RX_RING;
		struct sk_buff *skb;
		u32 len;

		/* the producer index is read once per batch, not per frame */
		if (pidx == p->rx_cidx) {
			pidx = sp_rd(p, SP_RDMA + RDMA_PINDEX(0)) & 0xffff;
			if (pidx == p->rx_cidx)
				break;
		}
		prefetch(p->rx_buf[slot]);

		len = FIELD_GET(DESC_LEN, sp_rd(p, SP_RDMA + RDMA_DESC(slot) + 4));
		if (len < ETH_ZLEN + ETH_FCS_LEN || len > SP_MAX_FRAME) {
			ndev->stats.rx_length_errors++;
			goto next;
		}
		len -= ETH_FCS_LEN;	/* CMD_CRC_FWD is set, see CMD_STOCK */

		skb = napi_alloc_skb(&p->napi, len);
		if (!skb) {
			ndev->stats.rx_dropped++;
			goto next;
		}
		dma_sync_single_for_cpu(p->dev, p->rx_dma[slot], len, DMA_FROM_DEVICE);
		if (sp_rxcsum && len > ETH_HLEN) {
			u8 *from = p->rx_buf[slot], *to = skb_put(skb, len);

			memcpy(to, from, ETH_HLEN);
			skb->csum = csum_partial_copy_nocheck(from + ETH_HLEN, to + ETH_HLEN,
							      len - ETH_HLEN);
			skb->ip_summed = CHECKSUM_COMPLETE;
		} else {
			skb_put_data(skb, p->rx_buf[slot], len);
		}
		dma_sync_single_for_device(p->dev, p->rx_dma[slot], len, DMA_FROM_DEVICE);
		skb->protocol = eth_type_trans(skb, ndev);
		dev_sw_netstats_rx_add(ndev, len);
		napi_gro_receive(&p->napi, skb);
next:
		/* hand the slot back; the buffer address stays in the descriptor.
		 * The frame is out of the buffer by now, so returning slots in
		 * groups is safe, and the ring (SP_RX_RING) is much larger than
		 * a group. */
		p->rx_cidx++;
		done++;
		if ((u16)(p->rx_cidx - returned) >= SP_RX_RETURN_EVERY) {
			sp_wr(p, SP_RDMA + RDMA_CINDEX(0), p->rx_cidx);
			returned = p->rx_cidx;
		}
	}
	if (returned != p->rx_cidx)
		sp_wr(p, SP_RDMA + RDMA_CINDEX(0), p->rx_cidx);
	return done;
}

static int sp_poll(struct napi_struct *napi, int budget)
{
	struct sp_priv *p = container_of(napi, struct sp_priv, napi);
	int done;

	sp_tx_reclaim(p, false);
	done = sp_rx(p, budget);
	if (done)
		p->busy = true;

	if (done < budget && napi_complete_done(napi, done)) {
		bool pending = p->tx_pidx != p->tx_cidx;

		u64 ns = (p->busy || pending) ? SP_POLL_BUSY_NS : SP_POLL_IDLE_NS;

		if (p->irq_rx > 0) {
			ns = SP_POLL_IRQ_NS;
			sp_irq_enable(p);
			/* close the race with a frame that landed meanwhile */
			if ((sp_rd(p, SP_RDMA + RDMA_PINDEX(0)) & 0xffff) != p->rx_cidx)
				napi_schedule(napi);
		}
		hrtimer_start(&p->timer, ns_to_ktime(ns), HRTIMER_MODE_REL);
		p->busy = false;
	}
	return done;
}

static enum hrtimer_restart sp_timer(struct hrtimer *t)
{
	struct sp_priv *p = container_of(t, struct sp_priv, timer);

	napi_schedule(&p->napi);
	return HRTIMER_NORESTART;
}

static void sp_adjust_link(struct net_device *ndev)
{
	struct sp_priv *p = netdev_priv(ndev);
	struct phy_device *phy = ndev->phydev;
	u32 v;

	if (phy->link == p->link && phy->speed == p->speed && phy->duplex == p->duplex)
		return;
	p->link = phy->link;
	p->speed = phy->speed;
	p->duplex = phy->duplex;

	if (phy->link) {
		v = sp_rd(p, SP_UMAC + UMAC_CMD);
		v &= ~(CMD_SPEED | CMD_HD_EN);
		v |= FIELD_PREP(CMD_SPEED, phy->speed == SPEED_1000 ? 2 :
					   phy->speed == SPEED_100 ? 1 : 0);
		if (phy->duplex == DUPLEX_HALF)
			v |= CMD_HD_EN;
		sp_wr(p, SP_UMAC + UMAC_CMD, v);
	}
	phy_print_status(phy);
}

/* sphy_init_power_workaround() + sgphy_powerup() in bcm_ethsw_phy.c */
static void sp_gphy_powerup(struct sp_priv *p, u32 phy_addr)
{
	const unsigned int t = 25000;	/* phy_wkard_timeout in Broadcom's DT */

	regmap_set_bits(p->misc, MISC_SEGPHY_CNTRL, SPHY_RESET);
	usleep_range(t, t + 1000);
	regmap_write(p->misc, MISC_SEGPHY_TEST_CNTRL, 1);
	regmap_clear_bits(p->misc, MISC_SEGPHY_CNTRL, SPHY_IDDQ_BIAS | SPHY_IDDQ_GLOBAL_PWR);
	usleep_range(t, t + 1000);
	regmap_set_bits(p->misc, MISC_SEGPHY_CNTRL, SPHY_IDDQ_BIAS | SPHY_IDDQ_GLOBAL_PWR);
	usleep_range(t, t + 1000);
	regmap_clear_bits(p->misc, MISC_SEGPHY_CNTRL, SPHY_RESET);
	usleep_range(t, t + 1000);
	regmap_write(p->misc, MISC_SEGPHY_TEST_CNTRL, 0);

	regmap_update_bits(p->misc, MISC_SEGPHY_CNTRL,
			   SPHY_IDDQ_BIAS | SPHY_EXT_PWR_DOWN | SPHY_PHYAD | SPHY_RESET,
			   SPHY_RESET | FIELD_PREP(SPHY_PHYAD, phy_addr));
	udelay(1);
	regmap_clear_bits(p->misc, MISC_SEGPHY_CNTRL, SPHY_IDDQ_GLOBAL_PWR);
	usleep_range(1000, 2000);
	regmap_clear_bits(p->misc, MISC_SEGPHY_CNTRL, SPHY_RESET);
	usleep_range(1000, 2000);
}

/*
 * Port muxing, checked against a register dump of the running stock firmware:
 * CROSSBAR3X2_CONTROL = 0x2 (only sysport1 on RGMII), RGMII_CNTRL = 0x1e0d,
 * RGMII_RX_CLOCK_DELAY_CNTRL = 0xf8, SEGPHY_CNTRL = 0x10800 (PHY address 8).
 * The RGMII values are replayed verbatim. GPIO.PadCtrl (0xff800540 = 0x36d
 * under stock) is not touched here.
 */
static void sp_port_setup(struct sp_priv *p, phy_interface_t mode, u32 port, u32 phy_addr)
{
	if (!p->misc)
		return;

	if (phy_interface_mode_is_rgmii(mode)) {
		regmap_set_bits(p->misc, MISC_CROSSBAR3X2_CONTROL, BIT(port));
		regmap_write(p->misc, MISC_RGMII_CNTRL, RGMII_CNTRL_STOCK);
		regmap_write(p->misc, MISC_RGMII_RX_CLOCK_DELAY_CNTRL,
			     RGMII_RX_CLOCK_DELAY_STOCK);
	} else {
		regmap_clear_bits(p->misc, MISC_CROSSBAR3X2_CONTROL, BIT(port));
		sp_gphy_powerup(p, phy_addr);
	}
}

static int sp_open(struct net_device *ndev)
{
	struct sp_priv *p = netdev_priv(ndev);
	int ret;

	sp_wr(p, SP_UMAC + UMAC_CMD, CMD_STOCK);
	sp_wr(p, SP_UMAC + UMAC_FRM_LEN, SP_MAX_FRAME);
	sp_set_mac(p, ndev->dev_addr);

	sp_hw_init(p);
	ret = sp_dma_enable(p);
	if (ret)
		return ret;

	sp_wr(p, SP_UMAC + UMAC_CMD, CMD_STOCK | CMD_TX_EN | CMD_RX_EN);
	usleep_range(100, 200);

	p->link = -1;
	napi_enable(&p->napi);
	if (p->irq_rx > 0)
		enable_irq(p->irq_rx);
	if (p->irq_tx > 0)
		enable_irq(p->irq_tx);
	sp_irq_enable(p);
	hrtimer_start(&p->timer, ns_to_ktime(SP_POLL_IDLE_NS), HRTIMER_MODE_REL);
	phy_start(ndev->phydev);
	netif_start_queue(ndev);
	return 0;
}

static int sp_stop(struct net_device *ndev)
{
	struct sp_priv *p = netdev_priv(ndev);

	netif_stop_queue(ndev);
	phy_stop(ndev->phydev);
	if (p->irq_rx > 0)
		disable_irq(p->irq_rx);
	if (p->irq_tx > 0)
		disable_irq(p->irq_tx);
	hrtimer_cancel(&p->timer);
	napi_disable(&p->napi);
	hrtimer_cancel(&p->timer);
	sp_hw_stop(p);
	sp_tx_reclaim(p, true);
	netdev_reset_queue(ndev);
	return 0;
}

static void sp_set_rx_mode(struct net_device *ndev)
{
	/* Stock runs the MAC promiscuous at all times (CMD_STOCK) and never
	 * programs a filter; do the same until the filter is understood.
	 */
}

static int sp_set_mac_address(struct net_device *ndev, void *addr)
{
	int ret = eth_mac_addr(ndev, addr);

	if (!ret)
		sp_set_mac(netdev_priv(ndev), ndev->dev_addr);
	return ret;
}

static const struct net_device_ops sp_netdev_ops = {
	.ndo_open		= sp_open,
	.ndo_stop		= sp_stop,
	.ndo_start_xmit		= sp_xmit,
	.ndo_set_rx_mode	= sp_set_rx_mode,
	.ndo_set_mac_address	= sp_set_mac_address,
	.ndo_validate_addr	= eth_validate_addr,
	.ndo_eth_ioctl		= phy_do_ioctl_running,
	.ndo_get_stats64	= dev_get_tstats64,
};

static const struct ethtool_ops sp_ethtool_ops = {
	.get_link		= ethtool_op_get_link,
	.get_link_ksettings	= phy_ethtool_get_link_ksettings,
	.set_link_ksettings	= phy_ethtool_set_link_ksettings,
	.nway_reset		= phy_ethtool_nway_reset,
};

static void sp_free_rx(struct sp_priv *p)
{
	int i;

	for (i = 0; i < SP_RX_RING; i++) {
		if (!p->rx_buf[i])
			continue;
		dma_unmap_single(p->dev, p->rx_dma[i], SP_BUF_SIZE, DMA_FROM_DEVICE);
		kfree(p->rx_buf[i]);
		p->rx_buf[i] = NULL;
	}
}

static int sp_alloc_rx(struct sp_priv *p)
{
	int i;

	for (i = 0; i < SP_RX_RING; i++) {
		p->rx_buf[i] = kmalloc(SP_BUF_SIZE, GFP_KERNEL);
		if (!p->rx_buf[i])
			goto err;
		p->rx_dma[i] = dma_map_single(p->dev, p->rx_buf[i], SP_BUF_SIZE,
					      DMA_FROM_DEVICE);
		if (dma_mapping_error(p->dev, p->rx_dma[i])) {
			kfree(p->rx_buf[i]);
			p->rx_buf[i] = NULL;
			goto err;
		}
	}
	return 0;
err:
	sp_free_rx(p);
	return -ENOMEM;
}

static int sp_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node, *phy_np;
	const char *label;
	struct net_device *ndev;
	struct phy_device *phy;
	phy_interface_t mode;
	struct sp_priv *p;
	u32 port = 0, phy_addr = 0;
	int ret;

	ndev = devm_alloc_etherdev(&pdev->dev, sizeof(*p));
	if (!ndev)
		return -ENOMEM;
	SET_NETDEV_DEV(ndev, &pdev->dev);
	/* a "label" in the device tree names the interface (the WAN jack: "wan") */
	if (!of_property_read_string(np, "label", &label))
		strscpy(ndev->name, label, IFNAMSIZ);
	p = netdev_priv(ndev);
	p->dev = &pdev->dev;
	p->ndev = ndev;
	spin_lock_init(&p->tx_lock);
	platform_set_drvdata(pdev, ndev);

	p->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(p->base))
		return PTR_ERR(p->base);

	p->misc = syscon_regmap_lookup_by_phandle_optional(np, "brcm,misc");
	if (IS_ERR(p->misc))
		return PTR_ERR(p->misc);
	of_property_read_u32(np, "brcm,port", &port);

	ret = of_get_phy_mode(np, &mode);
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "missing phy-mode\n");

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	ret = of_get_ethdev_address(np, ndev);
	if (ret == -EPROBE_DEFER)
		return ret;
	if (ret)
		eth_hw_addr_random(ndev);

	ndev->tstats = devm_netdev_alloc_pcpu_stats(&pdev->dev, struct pcpu_sw_netstats);
	if (!ndev->tstats)
		return -ENOMEM;

	ndev->netdev_ops = &sp_netdev_ops;
	ndev->ethtool_ops = &sp_ethtool_ops;
	ndev->min_mtu = ETH_MIN_MTU;
	/* DSA raises the conduit's MTU by its tag length itself (1508 for the
	 * 8-byte Realtek tag); do not reserve that room a second time */
	ndev->max_mtu = SP_MAX_FRAME - VLAN_ETH_HLEN - ETH_FCS_LEN;
	/*
	 * The receive interrupt fires for nearly every frame otherwise (51000
	 * a second measured at 865 Mbit/s).  After a poll that found work,
	 * poll again from a timer up to twice before turning the interrupt
	 * back on.  /sys/class/net/<port>/gro_flush_timeout (nanoseconds) and
	 * napi_defer_hard_irqs change it; 0 in both is the old behaviour.
	 */
	ndev->gro_flush_timeout = 50000;
	ndev->napi_defer_hard_irqs = 2;
	netif_napi_add(ndev, &p->napi, sp_poll);
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 15, 0)
	hrtimer_setup(&p->timer, sp_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
#else
	hrtimer_init(&p->timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	p->timer.function = sp_timer;
#endif

	p->irq_rx = platform_get_irq_byname_optional(pdev, "rx");
	p->irq_tx = platform_get_irq_byname_optional(pdev, "tx");
	if (p->irq_rx == -EPROBE_DEFER || p->irq_tx == -EPROBE_DEFER)
		return -EPROBE_DEFER;
	if (p->irq_rx > 0) {
		ret = devm_request_irq(&pdev->dev, p->irq_rx, sp_isr, IRQF_NO_AUTOEN,
				       "sysport-rx", p);
		if (!ret && p->irq_tx > 0)
			ret = devm_request_irq(&pdev->dev, p->irq_tx, sp_isr,
					       IRQF_NO_AUTOEN, "sysport-tx", p);
		if (ret)
			return ret;
	} else {
		p->irq_tx = 0;
	}

	ret = sp_alloc_rx(p);
	if (ret)
		return ret;

	if (of_phy_is_fixed_link(np)) {
		ret = of_phy_register_fixed_link(np);
		if (ret)
			goto err_rx;
		phy_np = of_node_get(np);
	} else {
		phy_np = of_parse_phandle(np, "phy-handle", 0);
		if (phy_np)
			of_property_read_u32(phy_np, "reg", &phy_addr);
	}

	/* Power the internal PHY (or enable the RGMII pads) before the PHY is
	 * probed over MDIO by of_phy_connect().
	 */
	sp_port_setup(p, mode, port, phy_addr);

	phy = of_phy_connect(ndev, phy_np, sp_adjust_link, 0, mode);
	of_node_put(phy_np);
	if (!phy) {
		ret = dev_err_probe(&pdev->dev, -EPROBE_DEFER, "PHY not ready\n");
		goto err_link;
	}
	phy_set_max_speed(phy, SPEED_1000);
	phy_attached_info(phy);

	ret = register_netdev(ndev);
	if (ret)
		goto err_phy;

	dev_info(&pdev->dev, "SYSTEMPORT rev %08x, port %u, %s\n",
		 sp_rd(p, SP_TOPCTRL + TOPCTRL_REV_CNTL), port, phy_modes(mode));
	return 0;

err_phy:
	phy_disconnect(phy);
err_link:
	if (of_phy_is_fixed_link(np))
		of_phy_deregister_fixed_link(np);
err_rx:
	sp_free_rx(p);
	return ret;
}

static void sp_remove(struct platform_device *pdev)
{
	struct net_device *ndev = platform_get_drvdata(pdev);
	struct sp_priv *p = netdev_priv(ndev);

	unregister_netdev(ndev);
	phy_disconnect(ndev->phydev);
	if (of_phy_is_fixed_link(pdev->dev.of_node))
		of_phy_deregister_fixed_link(pdev->dev.of_node);
	sp_free_rx(p);
}

static const struct of_device_id sp_of_match[] = {
	{ .compatible = "brcm,bcm47622-systemport" },
	{ .compatible = "brcm,bcmbca-systemport-v2.0" },
	{ }
};
MODULE_DEVICE_TABLE(of, sp_of_match);

static struct platform_driver sp_driver = {
	.probe	= sp_probe,
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 11, 0)
	.remove = sp_remove,
#else
	.remove_new = sp_remove,
#endif
	.driver	= {
		.name = "bcmbca-sysport",
		.of_match_table = sp_of_match,
	},
};
module_platform_driver(sp_driver);

MODULE_DESCRIPTION("Broadcom BCA SYSTEMPORT v2.0 Ethernet MAC");
MODULE_LICENSE("GPL");
