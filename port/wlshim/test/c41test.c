// SPDX-License-Identifier: GPL-2.0-only
/*
 * c41test: a tiny Ethernet "echo" driver written for the 4.1.52 vendor
 * kernel API.  It is compiled against the vendor's 4.1 headers with the
 * stock kernel config (k41/setup.sh), so its object code has the same
 * binary interface as the stock WLAN driver: inline sk_buff/net_device
 * access at 4.1 offsets, inline kmalloc caches, 4.1 timers, tasklets and
 * work items, inline current_thread_info().  It is then run through
 * blob/prepare.py and loaded on a current kernel through c41shim, which
 * tests the shim without any radio hardware.
 *
 * Behaviour: every transmitted frame is cloned, copied, queued, and
 * received back from a tasklet with source and destination swapped.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/skbuff.h>
#include <linux/timer.h>
#include <linux/interrupt.h>
#include <linux/workqueue.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/delay.h>

struct ot_priv {
	struct net_device *dev;
	spinlock_t lock;
	struct sk_buff *head, *tail;
	struct timer_list timer;
	struct tasklet_struct tl;
	struct work_struct work;
	struct delayed_work dwork;
	unsigned long ticks, works, dworks, echoed, bad;
	int tasklet_in_irq, work_in_irq, cpu_seen;
	u32 magic;
};

#define OT_MAGIC 0x4f543431

static struct net_device *ot_dev;

static void ot_tasklet(unsigned long data)
{
	struct ot_priv *p = (struct ot_priv *)data;
	struct sk_buff *skb, *next;
	unsigned long flags;

	p->tasklet_in_irq = !!in_interrupt();
	p->cpu_seen = smp_processor_id();
	spin_lock_irqsave(&p->lock, flags);
	skb = p->head;
	p->head = p->tail = NULL;
	spin_unlock_irqrestore(&p->lock, flags);

	for (; skb; skb = next) {
		struct ethhdr *eth = (struct ethhdr *)skb->data;
		u8 tmp[ETH_ALEN];

		next = skb->next;
		skb->next = NULL;
		memcpy(tmp, eth->h_dest, ETH_ALEN);
		memcpy(eth->h_dest, eth->h_source, ETH_ALEN);
		memcpy(eth->h_source, tmp, ETH_ALEN);
		skb->protocol = eth_type_trans(skb, p->dev);
		p->dev->stats.rx_packets++;
		p->dev->stats.rx_bytes += skb->len;
		p->echoed++;
		netif_rx(skb);
	}
}

static netdev_tx_t ot_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct ot_priv *p = netdev_priv(dev);
	struct sk_buff *clone, *copy;
	unsigned long flags;

	if (p->magic != OT_MAGIC || skb->dev != dev)
		p->bad++;
	dev->stats.tx_packets++;
	dev->stats.tx_bytes += skb->len;

	clone = skb_clone(skb, GFP_ATOMIC);
	copy = skb_copy(skb, GFP_ATOMIC);
	if (clone) {
		if (!skb_cloned(skb) || clone->data != skb->data)
			p->bad++;
		dev_kfree_skb_any(clone);
	}
	dev_kfree_skb_any(skb);
	if (!copy)
		return NETDEV_TX_OK;

	/* exercise head/tail room helpers */
	skb_push(copy, 4);
	skb_pull(copy, 4);
	skb_put(copy, 2);
	skb_trim(copy, copy->len - 2);

	spin_lock_irqsave(&p->lock, flags);
	copy->next = NULL;
	if (p->tail)
		p->tail->next = copy;
	else
		p->head = copy;
	p->tail = copy;
	spin_unlock_irqrestore(&p->lock, flags);
	tasklet_schedule(&p->tl);
	return NETDEV_TX_OK;
}

static void ot_timer(unsigned long data)
{
	struct ot_priv *p = (struct ot_priv *)data;

	p->ticks++;
	schedule_work(&p->work);
	mod_timer(&p->timer, jiffies + HZ / 10);
}

static void ot_work(struct work_struct *w)
{
	struct ot_priv *p = container_of(w, struct ot_priv, work);
	void *a = kmalloc(100, GFP_KERNEL);		/* inline cache lookup */
	void *b = kzalloc(3000, GFP_KERNEL);
	void *c = kmalloc(p->ticks + 17, GFP_KERNEL);	/* __kmalloc */

	p->work_in_irq = !!in_interrupt();
	if (!a || !b || !c || ((u8 *)b)[2999])
		p->bad++;
	kfree(a);
	kfree(b);
	kfree(c);
	p->works++;
}

static void ot_dwork(struct work_struct *w)
{
	struct ot_priv *p = container_of(to_delayed_work(w), struct ot_priv, dwork);

	p->dworks++;
	printk(KERN_INFO "c41test: %s ticks=%lu works=%lu dworks=%lu tx=%lu echoed=%lu bad=%lu "
	       "tasklet_in_irq=%d work_in_irq=%d cpu=%d HZ=%d\n", p->dev->name, p->ticks,
	       p->works, p->dworks, p->dev->stats.tx_packets, p->echoed, p->bad,
	       p->tasklet_in_irq, p->work_in_irq, p->cpu_seen, HZ);
	schedule_delayed_work(&p->dwork, HZ);
}

static int ot_open(struct net_device *dev)
{
	struct ot_priv *p = netdev_priv(dev);

	mod_timer(&p->timer, jiffies + HZ / 10);
	schedule_delayed_work(&p->dwork, HZ / 2);
	netif_start_queue(dev);
	return 0;
}

static int ot_stop(struct net_device *dev)
{
	struct ot_priv *p = netdev_priv(dev);

	netif_stop_queue(dev);
	del_timer_sync(&p->timer);
	cancel_delayed_work_sync(&p->dwork);
	return 0;
}

static int ot_ioctl(struct net_device *dev, struct ifreq *ifr, int cmd)
{
	struct ot_priv *p = netdev_priv(dev);
	u32 v;

	/* SIOCDEVPRIVATE: read a u32 from user memory, add the echo count,
	 * write it back; exercises the inline access_ok()/get_fs() path */
	if (cmd != SIOCDEVPRIVATE)
		return -EOPNOTSUPP;
	if (copy_from_user(&v, ifr->ifr_data, sizeof(v)))
		return -EFAULT;
	v += p->echoed;
	if (copy_to_user(ifr->ifr_data, &v, sizeof(v)))
		return -EFAULT;
	return 0;
}

static const struct net_device_ops ot_ops = {
	.ndo_open	= ot_open,
	.ndo_stop	= ot_stop,
	.ndo_start_xmit	= ot_xmit,
	.ndo_do_ioctl	= ot_ioctl,
};

static int __init ot_init(void)
{
	struct net_device *dev = alloc_etherdev(sizeof(struct ot_priv));
	struct ot_priv *p;
	int r;

	if (!dev)
		return -ENOMEM;
	p = netdev_priv(dev);
	p->dev = dev;
	p->magic = OT_MAGIC;
	spin_lock_init(&p->lock);
	setup_timer(&p->timer, ot_timer, (unsigned long)p);
	p->tl.func = ot_tasklet;
	p->tl.data = (unsigned long)p;
	INIT_WORK(&p->work, ot_work);
	INIT_DELAYED_WORK(&p->dwork, ot_dwork);
	strcpy(dev->name, "ot%d");
	dev->netdev_ops = &ot_ops;
	get_random_bytes(dev->dev_addr, ETH_ALEN);
	dev->dev_addr[0] = 0x02;

	r = register_netdev(dev);
	if (r) {
		free_netdev(dev);
		return r;
	}
	ot_dev = dev;
	printk(KERN_INFO "c41test: registered %s, in_interrupt=%d\n", dev->name, !!in_interrupt());
	return 0;
}

static void __exit ot_exit(void)
{
	unregister_netdev(ot_dev);
	free_netdev(ot_dev);
}

module_init(ot_init);
module_exit(ot_exit);
MODULE_LICENSE("GPL");
