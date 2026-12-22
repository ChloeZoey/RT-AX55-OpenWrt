// SPDX-License-Identifier: GPL-2.0-only
/*
 * c41shim: network devices and packet buffers.
 *
 * The old objects own 4.1-layout sk_buffs and net_devices and touch their
 * members inline.  Old packets never enter the current network stack and
 * current packets never enter the old code: frames are copied at the
 * boundary (receive: c41_netif_rx, transmit: c41_ndo_start_xmit).  The
 * copy costs throughput; it can be replaced by buffer sharing once the
 * rest is proven on hardware.
 *
 * The free/recycle rules for old packets follow the vendor's GPL
 * net/core/skbuff.c (recycle_hook, SKB_RECYCLE, SKB_DATA_RECYCLE).
 */
#include <linux/etherdevice.h>
#include <linux/if_arp.h>
#include <linux/netdevice.h>
#include <linux/percpu.h>
#include <linux/rtnetlink.h>
#include <linux/skbuff.h>
#include <net/cfg80211.h>
#include <net/checksum.h>
#include "c41.h"

/*
 * Speed switches.  Frames are copied at the boundary in both directions;
 * these make the copy do more of the work the network stack would
 * otherwise do in a second pass over the data.
 *
 * rxgro:  received frames go through a NAPI context of the interface
 *         (run in its own thread) instead of netif_rx(), so that GRO can
 *         merge the segments of a TCP stream before the stack sees them.
 * rxcsum: the receive copy also sums the payload and hands the stack the
 *         result (CHECKSUM_COMPLETE), so neither GRO nor TCP has to read
 *         the frame again.
 * txsg:   the interface takes scattered frames with an unfinished
 *         checksum; the transmit copy gathers them and fills the checksum
 *         in.  Read when an interface is created.
 */
static bool c41_rxgro = true;
module_param_named(rxgro, c41_rxgro, bool, 0644);
static bool c41_rxcsum = true;
module_param_named(rxcsum, c41_rxcsum, bool, 0644);
static bool c41_txsg = true;
module_param_named(txsg, c41_txsg, bool, 0444);
/* transmit hand-off to the driver from the interface's own thread, so the
 * core that routes a packet does not also carry it into the driver */
static bool c41_txthread = true;
module_param_named(txthread, c41_txthread, bool, 0644);
#define C41_TXQ_HI	256	/* frames waiting: stop taking more */
#define C41_TXQ_LO	64	/* ... and take more again */
#define C41_RXQ_MAX	1024	/* frames waiting for the receive thread */

/* ------------------------------------------------------------ old skb */

#define SKB(s, type, f)		O(s, type, OF(sk_buff, f))
#define SKB_BIT(s, f)		((SKB(s, u8, f##_BYTE) >> OF(sk_buff, f##_SHIFT)) & 1)
#define SKB_SETBIT(s, f, v)						\
	(SKB(s, u8, f##_BYTE) = (SKB(s, u8, f##_BYTE) &			\
		~(1u << OF(sk_buff, f##_SHIFT))) | ((!!(v)) << OF(sk_buff, f##_SHIFT)))
#define SHINFO(s, type, f)	O(SKB(s, u8 *, end), type, OF(skb_shared_info, f))

#define C41_SKB_DATA_RECYCLE	(1u << 0)
#define C41_SKB_RECYCLE		(1u << 1)
#define C41_SKB_RECYCLE_NOFREE	(1u << 2)
#define C41_DATAREF_SHIFT	16
#define C41_NET_SKB_PAD		64

typedef void (*c41_recycle_fn)(void *oskb, unsigned long ctx, u32 action);

void *c41_oskb_alloc(unsigned int size, unsigned int headroom, gfp_t gfp)
{
	unsigned int bufsz = SKB_DATA_ALIGN(size + headroom);
	u8 *s, *buf;

	s = kzalloc(OSZ(sk_buff), gfp);
	if (!s)
		return NULL;
	buf = kmalloc(bufsz + OSZ(skb_shared_info), gfp);
	if (!buf) {
		kfree(s);
		return NULL;
	}
	memset(buf + bufsz, 0, OSZ(skb_shared_info));
	SKB(s, u8 *, head) = buf;
	SKB(s, u8 *, data) = buf + headroom;
	SKB(s, u8 *, tail) = buf + headroom;
	SKB(s, u8 *, end) = buf + bufsz;
	SKB(s, u32, truesize) = bufsz + OSZ(sk_buff);
	SKB(s, u16, mac_header) = 0xffff;
	SKB(s, u16, transport_header) = 0xffff;
	atomic_set(&SKB(s, atomic_t, users), 1);
	atomic_set(&SHINFO(s, atomic_t, dataref), 1);
	return s;
}

static void c41_oskb_release(u8 *s)
{
	c41_recycle_fn hook = SKB(s, c41_recycle_fn, recycle_hook);
	unsigned long ctx = SKB(s, unsigned long, recycle_context);
	void (*destructor)(void *) = SKB(s, void *, destructor);
	u8 *head = SKB(s, u8 *, head);

	if (hook && (SKB(s, u32, recycle_flags) & C41_SKB_RECYCLE_NOFREE)) {
		hook(s, ctx, C41_SKB_RECYCLE_NOFREE);
		return;
	}
	if (destructor)
		destructor(s);
	if (head) {
		int sub = SKB_BIT(s, nohdr) ? (1 << C41_DATAREF_SHIFT) + 1 : 1;

		if (!SKB_BIT(s, cloned) ||
		    !atomic_sub_return(sub, &SHINFO(s, atomic_t, dataref))) {
			u8 *frag = SHINFO(s, u8 *, frag_list);

			while (frag) {
				u8 *next = SKB(frag, u8 *, next);

				c41_oskb_free(frag);
				frag = next;
			}
			if (hook && (SKB(s, u32, recycle_flags) & C41_SKB_DATA_RECYCLE)) {
				hook(s, ctx, C41_SKB_DATA_RECYCLE);
				SKB(s, u32, recycle_flags) &= ~C41_SKB_DATA_RECYCLE;
			} else {
				kfree(head);
			}
		}
	}
	if (hook && (SKB(s, u32, recycle_flags) & C41_SKB_RECYCLE))
		hook(s, ctx, C41_SKB_RECYCLE);
	else
		kfree(s);
}

void c41_oskb_free(void *oskb)
{
	u8 *s = oskb;

	if (!s)
		return;
	if (atomic_read(&SKB(s, atomic_t, users)) != 1 &&
	    !atomic_dec_and_test(&SKB(s, atomic_t, users)))
		return;
	c41_oskb_release(s);
}

void *c41___alloc_skb(unsigned int size, unsigned int gfp, int flags, int node)
{
	return c41_oskb_alloc(size, 0, c41_gfp(gfp));
}
C41_EXPORT(__alloc_skb);

void *c41___netdev_alloc_skb(void *odev, unsigned int len, unsigned int gfp)
{
	u8 *s = c41_oskb_alloc(len, C41_NET_SKB_PAD, c41_gfp(gfp));

	if (s)
		SKB(s, void *, dev) = odev;
	return s;
}
C41_EXPORT(__netdev_alloc_skb);

void c41_consume_skb(void *oskb)
{
	c41_oskb_free(oskb);
}
C41_EXPORT(consume_skb);

void c41___dev_kfree_skb_any(void *oskb, int reason)
{
	c41_oskb_free(oskb);
}
C41_EXPORT(__dev_kfree_skb_any);

/* pNBuff: low two bits tag the buffer type, 0 = sk_buff */
void c41_nbuff_free(void *pnbuff)
{
	if ((unsigned long)pnbuff & 3) {
		WARN_ONCE(1, "c41shim: nbuff_free on a non-skb buffer\n");
		return;
	}
	c41_oskb_free(pnbuff);
}
C41_EXPORT(nbuff_free);

void *c41_fkb_xlate(void *fkb)
{
	WARN_ONCE(1, "c41shim: fkb_xlate called; flow-cache buffers are not supported\n");
	return NULL;
}
C41_EXPORT(fkb_xlate);

void c41_skb_bpm_tainted(void *oskb)
{
}
C41_EXPORT(skb_bpm_tainted);

u8 *c41_skb_put(u8 *s, unsigned int len)
{
	u8 *tmp = SKB(s, u8 *, tail);

	SKB(s, u8 *, tail) += len;
	SKB(s, u32, len) += len;
	if (WARN_ON_ONCE(SKB(s, u8 *, tail) > SKB(s, u8 *, end)))
		pr_err("c41shim: skb_put overruns buffer by %td\n",
		       SKB(s, u8 *, tail) - SKB(s, u8 *, end));
	return tmp;
}
C41_EXPORT(skb_put);

u8 *c41_skb_push(u8 *s, unsigned int len)
{
	SKB(s, u8 *, data) -= len;
	SKB(s, u32, len) += len;
	WARN_ON_ONCE(SKB(s, u8 *, data) < SKB(s, u8 *, head));
	return SKB(s, u8 *, data);
}
C41_EXPORT(skb_push);

u8 *c41_skb_pull(u8 *s, unsigned int len)
{
	if (len > SKB(s, u32, len))
		return NULL;
	SKB(s, u32, len) -= len;
	return SKB(s, u8 *, data) += len;
}
C41_EXPORT(skb_pull);

void c41_skb_trim(u8 *s, unsigned int len)
{
	if (SKB(s, u32, len) > len) {
		SKB(s, u32, len) = len;
		SKB(s, u8 *, tail) = SKB(s, u8 *, data) + len;
	}
}
C41_EXPORT(skb_trim);

int c41____pskb_trim(u8 *s, unsigned int len)
{
	WARN_ON_ONCE(SKB(s, u32, data_len));
	c41_skb_trim(s, len);
	return 0;
}
C41_EXPORT(___pskb_trim);

void *c41_skb_clone(u8 *s, unsigned int gfp)
{
	u8 *n = kmemdup(s, OSZ(sk_buff), c41_gfp(gfp));

	if (!n)
		return NULL;
	SKB(n, void *, next) = NULL;
	SKB(n, void *, prev) = NULL;
	SKB(n, void *, sk) = NULL;
	SKB(n, void *, destructor) = NULL;
	SKB(n, u32, recycle_flags) &= ~C41_SKB_RECYCLE;
	atomic_set(&SKB(n, atomic_t, users), 1);
	SKB_SETBIT(n, cloned, 1);
	SKB_SETBIT(s, cloned, 1);
	atomic_inc(&SHINFO(s, atomic_t, dataref));
	return n;
}
C41_EXPORT(skb_clone);

static void *c41_oskb_copy(u8 *s, unsigned int headroom, gfp_t gfp)
{
	unsigned int len = SKB(s, u32, len);
	long shift;
	u8 *n, *nhead, *ndata, *nend;

	if (WARN_ON_ONCE(SKB(s, u32, data_len)))
		return NULL;
	n = c41_oskb_alloc(len + (SKB(s, u8 *, end) - SKB(s, u8 *, tail)), headroom, gfp);
	if (!n)
		return NULL;
	nhead = SKB(n, u8 *, head);
	ndata = SKB(n, u8 *, data);
	nend = SKB(n, u8 *, end);
	shift = (long)headroom - (SKB(s, u8 *, data) - SKB(s, u8 *, head));
	memcpy(n, s, OSZ(sk_buff));
	SKB(n, u8 *, head) = nhead;
	SKB(n, u8 *, data) = ndata;
	SKB(n, u8 *, tail) = ndata + len;
	SKB(n, u8 *, end) = nend;
	SKB(n, void *, next) = NULL;
	SKB(n, void *, prev) = NULL;
	SKB(n, void *, sk) = NULL;
	SKB(n, void *, destructor) = NULL;
	SKB(n, void *, recycle_hook) = NULL;
	SKB(n, u32, recycle_flags) = 0;
	SKB(n, void *, blog_p) = NULL;
	SKB_SETBIT(n, cloned, 0);
	SKB_SETBIT(n, nohdr, 0);
	atomic_set(&SKB(n, atomic_t, users), 1);
	if (SKB(n, u16, mac_header) != 0xffff)
		SKB(n, u16, mac_header) += shift;
	SKB(n, u16, network_header) += shift;
	if (SKB(n, u16, transport_header) != 0xffff)
		SKB(n, u16, transport_header) += shift;
	memcpy(ndata, SKB(s, u8 *, data), len);
	return n;
}

void *c41_skb_copy(u8 *s, unsigned int gfp)
{
	return c41_oskb_copy(s, SKB(s, u8 *, data) - SKB(s, u8 *, head), c41_gfp(gfp));
}
C41_EXPORT(skb_copy);

void *c41___pskb_copy_fclone(u8 *s, int headroom, unsigned int gfp, bool fclone)
{
	return c41_oskb_copy(s, headroom, c41_gfp(gfp));
}
C41_EXPORT(__pskb_copy_fclone);

/* -------------------------------------------------------- old netdev */

#define NDEV(d, type, f)	O(d, type, OF(net_device, f))
#define C41_ODEV_REAL(d)	NDEV(d, struct net_device *, atalk_ptr)   /* unused by wl */
/* reg_state is an 8-bit enum bitfield directly before "dismantle" */
#define C41_net_device__reg_state_BYTE (C41_net_device__dismantle - 1)

struct c41_ndev {			/* netdev_priv() of the real device */
	/* 64-bit: dev->stats is 32 bits wide here and wraps every 4 GB */
	atomic64_t rx_packets, rx_bytes, tx_packets, tx_bytes;
	u8 *odev;
	u8 *otxq;
	int __percpu *refcnt;
	unsigned int txqs;
	u8 addr[MAX_ADDR_LEN];
	bool in_destructor;
	bool registered;
	/* receive through NAPI (rxgro) */
	struct napi_struct napi;
	struct sk_buff_head rxq;
	bool napi_added, napi_on;
	/* transmit through a second NAPI instance (txthread) */
	struct napi_struct napi_tx;
	struct sk_buff_head txq;
	unsigned long txq_full;		/* bit 0: we stopped the kernel's queues */
};

static const struct net_device_ops c41_netdev_ops;

struct net_device *c41_real_dev(void *odev)
{
	return odev ? C41_ODEV_REAL(odev) : NULL;
}

static bool c41_is_ours(struct net_device *dev)
{
	return dev->netdev_ops == &c41_netdev_ops;
}

static void *c41_old_op(u8 *odev, unsigned int off)
{
	u8 *ops = NDEV(odev, u8 *, netdev_ops);

	return ops ? O(ops, void *, off) : NULL;
}
#define OLD_OP(odev, name) c41_old_op(odev, OF(net_device_ops, name))

__be16 c41_eth_type_trans(u8 *s, u8 *odev)
{
	const struct ethhdr *eth;
	u8 type = PACKET_HOST;

	SKB(s, void *, dev) = odev;
	SKB(s, u16, mac_header) = SKB(s, u8 *, data) - SKB(s, u8 *, head);
	eth = (const struct ethhdr *)SKB(s, u8 *, data);
	if (SKB(s, u32, len) >= ETH_HLEN) {
		SKB(s, u8 *, data) += ETH_HLEN;
		SKB(s, u32, len) -= ETH_HLEN;
	}
	if (is_multicast_ether_addr(eth->h_dest))
		type = is_broadcast_ether_addr(eth->h_dest) ? PACKET_BROADCAST : PACKET_MULTICAST;
	else if (!ether_addr_equal(eth->h_dest, NDEV(odev, u8 *, dev_addr)))
		type = PACKET_OTHERHOST;
	SKB(s, u8, pkt_type_BYTE) = (SKB(s, u8, pkt_type_BYTE) & ~7) | type;

	if (ntohs(eth->h_proto) >= ETH_P_802_3_MIN)
		return eth->h_proto;
	if (SKB(s, u32, len) >= 2 && *(u16 *)SKB(s, u8 *, data) == 0xffff)
		return htons(ETH_P_802_3);
	return htons(ETH_P_802_2);
}
C41_EXPORT(eth_type_trans);

/* Copy an old packet into a new one for @dev.  Old packet is not freed.
 * @csum: an Ethernet frame for the stack; sum what follows the header
 * while copying. */
static struct sk_buff *c41_oskb_to_skb_csum(void *oskb, struct net_device *dev, bool with_mac,
					    bool csum)
{
	u8 *s = oskb;
	u8 *start = SKB(s, u8 *, data);
	unsigned int len = SKB(s, u32, len);
	struct sk_buff *skb;

	if (WARN_ON_ONCE(SKB(s, u32, data_len)))
		return NULL;
	if (with_mac && SKB(s, u16, mac_header) != 0xffff) {
		u8 *mac = SKB(s, u8 *, head) + SKB(s, u16, mac_header);

		if (mac <= start && start - mac <= 64) {
			len += start - mac;
			start = mac;
		}
	}
	skb = netdev_alloc_skb_ip_align(dev, len);
	if (!skb)
		return NULL;
	if (csum && len > ETH_HLEN) {
		u8 *to = skb_put(skb, len);

		memcpy(to, start, ETH_HLEN);
		skb->csum = csum_partial_copy_nocheck(start + ETH_HLEN, to + ETH_HLEN,
						      len - ETH_HLEN);
		skb->ip_summed = CHECKSUM_COMPLETE;
	} else {
		skb_put_data(skb, start, len);
	}
	skb->priority = SKB(s, u32, priority);
	return skb;
}

struct sk_buff *c41_oskb_to_skb(void *oskb, struct net_device *dev, bool with_mac)
{
	return c41_oskb_to_skb_csum(oskb, dev, with_mac, false);
}

void *c41_oskb_from_skb(struct sk_buff *skb, void *odev, unsigned int headroom)
{
	u8 *s = c41_oskb_alloc(skb->len, headroom, GFP_ATOMIC);

	if (!s)
		return NULL;
	if (skb->ip_summed == CHECKSUM_PARTIAL) {
		/* gathers the pieces and fills in the checksum (txsg) */
		skb_copy_and_csum_dev(skb, SKB(s, u8 *, data));
	} else if (skb_copy_bits(skb, 0, SKB(s, u8 *, data), skb->len)) {
		c41_oskb_free(s);
		return NULL;
	}
	SKB(s, u8 *, tail) += skb->len;
	SKB(s, u32, len) = skb->len;
	SKB(s, void *, dev) = odev;
	SKB(s, __be16, protocol) = skb->protocol;
	SKB(s, u32, priority) = skb->priority;
	SKB(s, u32, mark) = skb->mark;
	SKB(s, u16, queue_mapping) = skb->queue_mapping;
	SKB(s, u16, mac_header) = headroom;
	SKB(s, u16, network_header) = headroom + ETH_HLEN;
	return s;
}

static int c41_napi_poll(struct napi_struct *napi, int budget)
{
	struct c41_ndev *p = container_of(napi, struct c41_ndev, napi);
	struct sk_buff *skb;
	int done = 0;

	while (done < budget && (skb = skb_dequeue(&p->rxq))) {
		napi_gro_receive(napi, skb);
		done++;
	}
	/* a frame queued after the last dequeue has scheduled us again
	 * (NAPI notes a schedule that arrives while the poll runs) */
	if (done < budget)
		napi_complete_done(napi, done);
	return done;
}

/* schedule from any context; from a thread a softirq raised here must not
 * be left pending */
static void c41_napi_kick(struct napi_struct *napi)
{
	if (in_task() && !irqs_disabled()) {
		local_bh_disable();
		napi_schedule(napi);
		local_bh_enable();
	} else {
		napi_schedule(napi);
	}
}

static bool c41_old_txq_stopped(struct c41_ndev *p, unsigned int q)
{
	/* the old code stops its queue by setting DRV_XOFF (bit 0) inline */
	return q < p->txqs &&
	       test_bit(0, &O(p->otxq + q * OSZ(netdev_queue), unsigned long,
			      OF(netdev_queue, state)));
}

/* hand one frame to the driver; false: not taken, @skb is still ours */
static bool c41_tx_one(struct net_device *dev, struct c41_ndev *p, struct sk_buff *skb)
{
	int (*fn)(void *, void *) = OLD_OP(p->odev, ndo_start_xmit);
	unsigned int len = skb->len;
	u8 *s;

	s = fn ? c41_oskb_from_skb(skb, p->odev, 256) : NULL;
	if (!s) {
		DEV_STATS_INC(dev, tx_dropped);
		dev_kfree_skb_any(skb);
		return true;
	}
	if (fn(s, p->odev) != NETDEV_TX_OK) {
		/* the old driver has stopped its queue and will wake it
		 * through c41_netif_tx_wake_queue() */
		c41_oskb_free(s);
		return false;
	}
	dev_consume_skb_any(skb);
	atomic64_inc(&p->tx_packets);
	atomic64_add(len, &p->tx_bytes);
	return true;
}

static int c41_napi_tx_poll(struct napi_struct *napi, int budget)
{
	struct c41_ndev *p = container_of(napi, struct c41_ndev, napi_tx);
	struct net_device *dev = napi->dev;
	struct sk_buff *skb;
	int done = 0;

	while (done < budget && (skb = skb_dequeue(&p->txq))) {
		if (c41_old_txq_stopped(p, skb_get_queue_mapping(skb)) ||
		    !c41_tx_one(dev, p, skb)) {
			/* wait for the driver's wake-up, which schedules us */
			skb_queue_head(&p->txq, skb);
			napi_complete_done(napi, done);
			/* the wake-up may have come before the frame was
			 * back in the queue */
			if (!c41_old_txq_stopped(p, skb_get_queue_mapping(skb)))
				napi_schedule(napi);
			return done;
		}
		done++;
	}
	if (skb_queue_len_lockless(&p->txq) <= C41_TXQ_LO &&
	    test_and_clear_bit(0, &p->txq_full))
		netif_tx_wake_all_queues(dev);
	if (done < budget)
		napi_complete_done(napi, done);
	return done;
}

static void c41_napi_start(struct c41_ndev *p)
{
	if (!p->napi_added || p->napi_on)
		return;
	napi_enable(&p->napi);
	napi_enable(&p->napi_tx);
	WRITE_ONCE(p->napi_on, true);
}

static void c41_napi_stop(struct c41_ndev *p)
{
	if (!p->napi_on)
		return;
	WRITE_ONCE(p->napi_on, false);
	napi_disable(&p->napi);
	napi_disable(&p->napi_tx);
	skb_queue_purge(&p->rxq);
	skb_queue_purge(&p->txq);
	clear_bit(0, &p->txq_full);
}

static int c41_rx(u8 *s)
{
	struct net_device *dev = c41_real_dev(SKB(s, void *, dev));
	struct sk_buff *skb = NULL;
	struct c41_ndev *p;

	if (dev)
		skb = c41_oskb_to_skb_csum(s, dev, true, c41_rxcsum);
	c41_oskb_free(s);
	if (!skb) {
		if (dev)
			DEV_STATS_INC(dev, rx_dropped);
		return NET_RX_DROP;
	}
	skb->protocol = eth_type_trans(skb, dev);
	p = netdev_priv(dev);
	atomic64_inc(&p->rx_packets);
	atomic64_add(skb->len + ETH_HLEN, &p->rx_bytes);
	if (!c41_rxgro || !READ_ONCE(p->napi_on))
		return netif_rx(skb);
	if (skb_queue_len_lockless(&p->rxq) >= C41_RXQ_MAX) {
		DEV_STATS_INC(dev, rx_dropped);
		kfree_skb(skb);
		return NET_RX_DROP;
	}
	skb_queue_tail(&p->rxq, skb);
	c41_napi_kick(&p->napi);
	return NET_RX_SUCCESS;
}

int c41_netif_rx(u8 *s)
{
	return c41_rx(s);
}
C41_EXPORT(netif_rx);

int c41_netif_rx_ni(u8 *s)
{
	return c41_rx(s);
}
C41_EXPORT(netif_rx_ni);

int c41_dev_queue_xmit_sk(void *sk, u8 *s)
{
	struct net_device *dev = c41_real_dev(SKB(s, void *, dev));
	struct sk_buff *skb = dev ? c41_oskb_to_skb(s, dev, false) : NULL;

	c41_oskb_free(s);
	if (!skb)
		return NET_XMIT_DROP;
	skb_reset_mac_header(skb);
	skb->protocol = eth_hdr(skb)->h_proto;
	return dev_queue_xmit(skb);
}
C41_EXPORT(dev_queue_xmit_sk);

/* ---- real net_device_ops, forwarding to the old ones */

static void c41_sync_flags(struct net_device *dev, u8 *odev)
{
	NDEV(odev, u32, flags) = dev->flags | IFF_ALLMULTI;
	NDEV(odev, u32, mtu) = dev->mtu;
}

static int c41_ndo_open(struct net_device *dev)
{
	struct c41_ndev *p = netdev_priv(dev);
	int (*fn)(void *) = OLD_OP(p->odev, ndo_open);
	int r = 0;

	set_bit(0, &NDEV(p->odev, unsigned long, state));	/* __LINK_STATE_START */
	c41_sync_flags(dev, p->odev);
	NDEV(p->odev, u32, flags) |= IFF_UP;
	if (fn)
		r = fn(p->odev);
	if (r) {
		clear_bit(0, &NDEV(p->odev, unsigned long, state));
		NDEV(p->odev, u32, flags) &= ~IFF_UP;
	} else {
		c41_napi_start(p);
		c41_cfg_netdev_sync(dev);
	}
	return r;
}

static int c41_ndo_stop(struct net_device *dev)
{
	struct c41_ndev *p = netdev_priv(dev);
	int (*fn)(void *) = OLD_OP(p->odev, ndo_stop);
	int r = 0;

	c41_cfg_scan_cancel(dev);
	clear_bit(0, &NDEV(p->odev, unsigned long, state));
	if (fn)
		r = fn(p->odev);
	NDEV(p->odev, u32, flags) &= ~IFF_UP;
	c41_napi_stop(p);
	return r;
}

/* for the cfg80211 bridge: close and reopen the driver's side of an
 * interface without the kernel's view of it changing */
int c41_ndev_driver_stop(struct net_device *dev)
{
	return c41_ndo_stop(dev);
}

int c41_ndev_driver_open(struct net_device *dev)
{
	return c41_ndo_open(dev);
}

static netdev_tx_t c41_ndo_start_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct c41_ndev *p = netdev_priv(dev);
	unsigned int q = skb_get_queue_mapping(skb);

	/*
	 * A frame that came in on this interface and is sent back out of it
	 * (bridge hairpin mode, which OpenWrt turns on for access points):
	 * the driver forwards between its own stations itself, and it takes
	 * a frame to transmit that carries one of its stations' source
	 * address as proof that the station moved away and drops the station.
	 * The driver reports every new station with such a frame.
	 */
	if (skb->skb_iif == dev->ifindex) {
		DEV_STATS_INC(dev, tx_dropped);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	/* frames already waiting go first, whatever the switch says now */
	if (READ_ONCE(p->napi_on) && (c41_txthread || !skb_queue_empty_lockless(&p->txq))) {
		skb_queue_tail(&p->txq, skb);
		if (skb_queue_len_lockless(&p->txq) >= C41_TXQ_HI) {
			set_bit(0, &p->txq_full);
			netif_tx_stop_all_queues(dev);
			/* the thread may have emptied the queue meanwhile */
			if (skb_queue_len_lockless(&p->txq) <= C41_TXQ_LO &&
			    test_and_clear_bit(0, &p->txq_full))
				netif_tx_wake_all_queues(dev);
		}
		c41_napi_kick(&p->napi_tx);
		return NETDEV_TX_OK;
	}
	if (!c41_tx_one(dev, p, skb))
		return NETDEV_TX_BUSY;
	if (c41_old_txq_stopped(p, q))
		netif_tx_stop_queue(netdev_get_tx_queue(dev, q));
	return NETDEV_TX_OK;
}

void c41_netif_tx_wake_queue(u8 *otxq)
{
	u8 *odev = O(otxq, u8 *, OF(netdev_queue, dev));
	struct net_device *dev = c41_real_dev(odev);
	struct c41_ndev *p;
	unsigned int q;

	clear_bit(0, &O(otxq, unsigned long, OF(netdev_queue, state)));
	if (!dev)
		return;
	p = netdev_priv(dev);
	q = (otxq - p->otxq) / OSZ(netdev_queue);
	if (q < p->txqs && !test_bit(0, &p->txq_full))
		netif_tx_wake_queue(netdev_get_tx_queue(dev, q));
	if (READ_ONCE(p->napi_on) && !skb_queue_empty_lockless(&p->txq))
		c41_napi_kick(&p->napi_tx);
}
C41_EXPORT(netif_tx_wake_queue);

static void c41_ndo_get_stats64(struct net_device *dev, struct rtnl_link_stats64 *st)
{
	struct c41_ndev *p = netdev_priv(dev);
	void *(*fn)(void *) = OLD_OP(p->odev, ndo_get_stats);
	const unsigned long *o = fn ? fn(p->odev) :
		(const unsigned long *)(p->odev + OF(net_device, stats));

	BUILD_BUG_ON(OSZ(net_device_stats) < 9 * sizeof(long));
	/* first members of 4.1 net_device_stats, all unsigned long */
	/* the driver leaves its packet counters at zero on this platform
	 * (its accelerator kept them): count here as well */
	st->rx_packets = max_t(u64, o[0], (u64)atomic64_read(&p->rx_packets));
	st->tx_packets = max_t(u64, o[1], (u64)atomic64_read(&p->tx_packets));
	st->rx_bytes = max_t(u64, o[2], (u64)atomic64_read(&p->rx_bytes));
	st->tx_bytes = max_t(u64, o[3], (u64)atomic64_read(&p->tx_bytes));
	st->rx_errors = o[4];
	st->tx_errors = o[5];
	st->rx_dropped = o[6] + DEV_STATS_READ(dev, rx_dropped);
	st->tx_dropped = o[7] + DEV_STATS_READ(dev, tx_dropped);
	st->multicast = o[8];
}

static void c41_ndo_set_rx_mode(struct net_device *dev)
{
	struct c41_ndev *p = netdev_priv(dev);
	void (*fn)(void *) = OLD_OP(p->odev, ndo_set_rx_mode);
	u32 up = NDEV(p->odev, u32, flags) & IFF_UP;

	/* the multicast list is not mirrored: run the radio all-multicast */
	NDEV(p->odev, u32, flags) = (dev->flags & ~IFF_UP) | up | IFF_ALLMULTI;
	if (fn)
		fn(p->odev);
}

static int c41_ndo_set_mac_address(struct net_device *dev, void *addr)
{
	struct c41_ndev *p = netdev_priv(dev);
	int (*fn)(void *, void *) = OLD_OP(p->odev, ndo_set_mac_address);
	struct sockaddr *sa = addr;
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	r = fn(p->odev, addr);
	if (!r) {
		memcpy(p->addr, sa->sa_data, ETH_ALEN);
		eth_hw_addr_set(dev, sa->sa_data);
	}
	return r;
}

static int c41_do_ioctl(struct net_device *dev, struct ifreq *ifr, int cmd)
{
	struct c41_ndev *p = netdev_priv(dev);
	int (*fn)(void *, struct ifreq *, int) = OLD_OP(p->odev, ndo_do_ioctl);

	if (!fn)
		return -EOPNOTSUPP;
	return fn(p->odev, ifr, cmd);
}

/* from user space; see c41___copy_from_user() for why it is bracketed */
static int c41_ndo_siocdevprivate(struct net_device *dev, struct ifreq *ifr,
				  void __user *data, int cmd)
{
	int slot, r;

	if (!capable(CAP_NET_ADMIN))
		return -EPERM;
	slot = c41_user_ioctl_enter();
	if (slot < 0)
		return slot;
	r = c41_do_ioctl(dev, ifr, cmd);
	c41_user_ioctl_exit(slot);
	return r;
}

static const struct net_device_ops c41_netdev_ops = {
	.ndo_open		= c41_ndo_open,
	.ndo_stop		= c41_ndo_stop,
	.ndo_start_xmit		= c41_ndo_start_xmit,
	.ndo_get_stats64	= c41_ndo_get_stats64,
	.ndo_set_rx_mode	= c41_ndo_set_rx_mode,
	.ndo_set_mac_address	= c41_ndo_set_mac_address,
	.ndo_do_ioctl		= c41_do_ioctl,
	.ndo_siocdevprivate	= c41_ndo_siocdevprivate,
	.ndo_validate_addr	= eth_validate_addr,
};

/* ---- allocation and registration */

void c41_ether_setup(u8 *odev)
{
	NDEV(odev, u16, type) = ARPHRD_ETHER;
	NDEV(odev, u16, hard_header_len) = ETH_HLEN;
	NDEV(odev, u32, mtu) = ETH_DATA_LEN;
	NDEV(odev, u8, addr_len) = ETH_ALEN;
	NDEV(odev, unsigned long, tx_queue_len) = 1000;
	NDEV(odev, u32, flags) = IFF_BROADCAST | IFF_MULTICAST;
	memset(odev + OF(net_device, broadcast), 0xff, ETH_ALEN);
}
C41_EXPORT(ether_setup);

void *c41_alloc_netdev_mqs(int sizeof_priv, const char *name, unsigned char name_assign_type,
			   void (*setup)(void *), unsigned int txqs, unsigned int rxqs)
{
	struct net_device *dev;
	struct c41_ndev *p;
	unsigned int q;

	dev = alloc_netdev_mqs(sizeof(*p), name, name_assign_type, ether_setup, txqs, rxqs);
	if (!dev)
		return NULL;
	p = netdev_priv(dev);
	p->txqs = txqs;
	skb_queue_head_init(&p->rxq);
	skb_queue_head_init(&p->txq);
	if (c41_txsg) {
		dev->hw_features |= NETIF_F_SG | NETIF_F_HW_CSUM;
		dev->features |= NETIF_F_SG | NETIF_F_HW_CSUM;
	}
	p->odev = kzalloc(ALIGN(OSZ(net_device), 32) + sizeof_priv, GFP_KERNEL);
	p->otxq = kcalloc(txqs, OSZ(netdev_queue), GFP_KERNEL);
	p->refcnt = alloc_percpu(int);
	if (!p->odev || !p->otxq || !p->refcnt) {
		kfree(p->odev);
		kfree(p->otxq);
		free_percpu(p->refcnt);
		free_netdev(dev);
		return NULL;
	}
	C41_ODEV_REAL(p->odev) = dev;
	/* address lists: empty; the driver walks mc in ndo_set_rx_mode */
	INIT_LIST_HEAD((struct list_head *)(p->odev + OF(net_device, uc)));
	INIT_LIST_HEAD((struct list_head *)(p->odev + OF(net_device, mc)));
	INIT_LIST_HEAD((struct list_head *)(p->odev + OF(net_device, dev_addrs)));
	strscpy(p->odev + OF(net_device, name), name, IFNAMSIZ);
	NDEV(p->odev, u8 *, dev_addr) = p->addr;
	NDEV(p->odev, u8 *, _tx) = p->otxq;
	NDEV(p->odev, u32, num_tx_queues) = txqs;
	NDEV(p->odev, u32, real_num_tx_queues) = txqs;
	NDEV(p->odev, void *, pcpu_refcnt) = p->refcnt;
	for (q = 0; q < txqs; q++)
		O(p->otxq + q * OSZ(netdev_queue), u8 *, OF(netdev_queue, dev)) = p->odev;
	dev->netdev_ops = &c41_netdev_ops;
	if (setup)
		setup(p->odev);
	return p->odev;
}
C41_EXPORT(alloc_netdev_mqs);

void *c41_alloc_etherdev_mqs(int sizeof_priv, unsigned int txqs, unsigned int rxqs)
{
	return c41_alloc_netdev_mqs(sizeof_priv, "eth%d", NET_NAME_UNKNOWN,
				    (void (*)(void *))c41_ether_setup, txqs, rxqs);
}
C41_EXPORT(alloc_etherdev_mqs);

static void c41_free_odev(struct c41_ndev *p)
{
	skb_queue_purge(&p->rxq);
	skb_queue_purge(&p->txq);
	kfree(p->odev);
	kfree(p->otxq);
	free_percpu(p->refcnt);
	p->odev = NULL;
}

void c41_free_netdev(u8 *odev)
{
	struct net_device *dev = c41_real_dev(odev);
	struct c41_ndev *p;

	if (!dev)
		return;
	p = netdev_priv(dev);
	if (p->in_destructor) {
		/* called from the old dev->destructor during unregistration:
		 * the core frees the real device after we return */
		dev->needs_free_netdev = true;
		return;
	}
	c41_free_odev(p);
	free_netdev(dev);
}
C41_EXPORT(free_netdev);

/* 4.1 dev->destructor, run by the core once unregistration has finished */
static void c41_priv_destructor(struct net_device *dev)
{
	struct c41_ndev *p = netdev_priv(dev);
	void (*destructor)(void *) = NDEV(p->odev, void *, destructor);

	if (destructor) {
		p->in_destructor = true;
		destructor(p->odev);
		p->in_destructor = false;
		if (dev->needs_free_netdev)
			c41_free_odev(p);
	}
	c41_cfg_netdev_detach(dev);
}

u8 *c41_odev_of(struct net_device *dev)
{
	return ((struct c41_ndev *)netdev_priv(dev))->odev;
}

static int c41_register(u8 *odev, bool locked)
{
	struct net_device *dev = c41_real_dev(odev);
	struct c41_ndev *p = netdev_priv(dev);
	struct device *parent;
	int r;

	strscpy(dev->name, odev + OF(net_device, name), IFNAMSIZ);
	dev->mtu = NDEV(odev, u32, mtu) ?: ETH_DATA_LEN;
	eth_hw_addr_set(dev, NDEV(odev, u8 *, dev_addr));
	dev->priv_destructor = c41_priv_destructor;
	parent = NDEV(odev, void *, dev__parent) ?
		c41_real_device(NDEV(odev, void *, dev__parent)) : NULL;
	if (parent)
		SET_NETDEV_DEV(dev, parent);
	r = c41_cfg_netdev_attach(dev, odev);
	if (r)
		return r;
	if (!p->napi_added) {
		/* its own thread: the driver delivers from process context,
		 * and a thread can run on another processor core */
		netif_napi_add(dev, &p->napi, c41_napi_poll);
		netif_napi_add(dev, &p->napi_tx, c41_napi_tx_poll);
		netif_threaded_enable(dev);
		p->napi_added = true;
	}

	/* __LINK_STATE_PRESENT: the driver drops received frames for a
	 * device without it (netif_device_present() in wl_sendup) */
	set_bit(1, &NDEV(odev, unsigned long, state));
	if (locked && c41_cfg_in_op(dev))	/* called back from a cfg80211 operation */
		r = cfg80211_register_netdevice(dev);
	else
		r = locked ? register_netdevice(dev) : register_netdev(dev);
	if (r) {
		c41_cfg_netdev_detach(dev);
		return r;
	}
	p->registered = true;
	strscpy(odev + OF(net_device, name), dev->name, IFNAMSIZ);
	NDEV(odev, int, ifindex) = dev->ifindex;
	NDEV(odev, u8, reg_state_BYTE) = NETREG_REGISTERED;
	c41_sync_flags(dev, odev);
	return 0;
}

int c41_register_netdev(u8 *odev)
{
	return c41_register(odev, false);
}
C41_EXPORT(register_netdev);

int c41_register_netdevice(u8 *odev)
{
	return c41_register(odev, true);
}
C41_EXPORT(register_netdevice);

void c41_unregister_netdev(u8 *odev)
{
	struct net_device *dev = c41_real_dev(odev);

	NDEV(odev, u8, reg_state_BYTE) = NETREG_UNREGISTERED;
	unregister_netdev(dev);
}
C41_EXPORT(unregister_netdev);

void c41_unregister_netdevice_queue(u8 *odev, void *head)
{
	struct net_device *dev = c41_real_dev(odev);

	WARN_ON_ONCE(head);	/* an old-layout list head cannot be honoured */
	NDEV(odev, u8, reg_state_BYTE) = NETREG_UNREGISTERED;
	if (c41_cfg_in_op(dev))
		cfg80211_unregister_netdevice(dev);
	else
		unregister_netdevice_queue(dev, NULL);
}
C41_EXPORT(unregister_netdevice_queue);

/*
 * Lookups only ever return devices created through this shim: a foreign
 * device has no old-layout twin for the old code to read.
 */
static void *c41_lookup(struct net_device *dev)
{
	void *odev = NULL;

	if (!dev)
		return NULL;
	if (c41_is_ours(dev)) {
		struct c41_ndev *p = netdev_priv(dev);

		odev = p->odev;
		/* the old code drops this reference with an inline
		 * this_cpu_dec(*dev->pcpu_refcnt) */
		this_cpu_inc(*p->refcnt);
	}
	dev_put(dev);
	return odev;
}

void *c41_dev_get_by_name(void *net, const char *name)
{
	return c41_lookup(dev_get_by_name(&init_net, name));
}
C41_EXPORT(dev_get_by_name);

void *c41_dev_get_by_index(void *net, int ifindex)
{
	return c41_lookup(dev_get_by_index(&init_net, ifindex));
}
C41_EXPORT(dev_get_by_index);

void c41_dev_deactivate(u8 *odev)
{
	struct net_device *dev = c41_real_dev(odev);

	if (dev)
		netif_tx_stop_all_queues(dev);
}
C41_EXPORT(dev_deactivate);

/* ---- netdevice notifiers: forwarded for our own devices only */

struct c41_notifier {
	struct list_head list;
	void *old;		/* 4.1 notifier_block: notifier_call first */
};
static LIST_HEAD(c41_notifiers);
static DEFINE_MUTEX(c41_notifier_lock);

static int c41_netdev_event(struct notifier_block *nb, unsigned long event, void *ptr)
{
	struct net_device *dev = netdev_notifier_info_to_dev(ptr);
	struct c41_notifier *n;
	struct c41_ndev *p;
	void *info[4] = { NULL };

	if (!c41_is_ours(dev))
		return NOTIFY_DONE;
	p = netdev_priv(dev);
	if (!p->odev || !p->registered)
		return NOTIFY_DONE;
	if (event != NETDEV_UP && event != NETDEV_DOWN && event != NETDEV_CHANGE &&
	    event != NETDEV_GOING_DOWN && event != NETDEV_UNREGISTER &&
	    event != NETDEV_REGISTER && event != NETDEV_CHANGEADDR)
		return NOTIFY_DONE;
	info[OF(netdev_notifier_info, dev) / sizeof(void *)] = p->odev;
	mutex_lock(&c41_notifier_lock);
	list_for_each_entry(n, &c41_notifiers, list) {
		int (*call)(void *, unsigned long, void *) =
			O(n->old, void *, OF(notifier_block, notifier_call));

		call(n->old, event, info);
	}
	mutex_unlock(&c41_notifier_lock);
	return NOTIFY_DONE;
}

static struct notifier_block c41_netdev_nb = { .notifier_call = c41_netdev_event };

int c41_register_netdevice_notifier(void *old)
{
	struct c41_notifier *n = kzalloc(sizeof(*n), GFP_KERNEL);

	if (!n)
		return -ENOMEM;
	n->old = old;
	mutex_lock(&c41_notifier_lock);
	list_add_tail(&n->list, &c41_notifiers);
	mutex_unlock(&c41_notifier_lock);
	return 0;
}
C41_EXPORT(register_netdevice_notifier);

int c41_unregister_netdevice_notifier(void *old)
{
	struct c41_notifier *n, *tmp;

	mutex_lock(&c41_notifier_lock);
	list_for_each_entry_safe(n, tmp, &c41_notifiers, list)
		if (n->old == old) {
			list_del(&n->list);
			kfree(n);
		}
	mutex_unlock(&c41_notifier_lock);
	return 0;
}
C41_EXPORT(unregister_netdevice_notifier);

/* ---- netlink: not bridged yet; sockets are inert */

static int c41_fake_sock;

void *c41___netlink_kernel_create(void *net, int unit, void *module, void *cfg)
{
	c41_once("netlink protocol %d requested by the driver is not bridged\n", unit);
	return &c41_fake_sock;
}
C41_EXPORT(__netlink_kernel_create);

void c41_netlink_kernel_release(void *sk)
{
}
C41_EXPORT(netlink_kernel_release);

int c41_netlink_broadcast(void *sk, u8 *s, u32 portid, u32 group, unsigned int gfp)
{
	c41_oskb_free(s);
	return -ESRCH;
}
C41_EXPORT(netlink_broadcast);

int c41_netlink_unicast(void *sk, u8 *s, u32 portid, int nonblock)
{
	c41_oskb_free(s);
	return -ECONNREFUSED;
}
C41_EXPORT(netlink_unicast);

int c41_net_init(void)
{
	extern int c41_pci_init(void);
	int r = c41_pci_init();

	if (r)
		return r;
	return register_netdevice_notifier(&c41_netdev_nb);
}

void c41_net_exit(void)
{
	unregister_netdevice_notifier(&c41_netdev_nb);
}
