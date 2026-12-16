/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * c41shim: lets network driver objects built for the Broadcom 4.1.52
 * vendor kernel (BCM6755/BCM47622 SDK) run on a current kernel.
 *
 * Everything the old objects import from the kernel is renamed to c41_*
 * (see blob/prepare.py) and implemented here.  "o" prefixes below mean
 * "old layout": memory laid out the way the 4.1 objects expect, accessed
 * only through the generated offsets in c41_offsets.h.
 */
#ifndef C41_H
#define C41_H

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/types.h>
#include "c41_offsets.h"

#define C41_EXPORT(sym) EXPORT_SYMBOL(c41_##sym)

/* field access into an old-layout object */
#define O(base, type, off)	(*(type *)((u8 *)(base) + (off)))
#define OF(st, f)		C41_##st##__##f
#define OSZ(st)			C41_SIZEOF_##st

/* 4.1 gfp bits */
#define C41_GFP_WAIT	0x10u
#define C41_GFP_NOWARN	0x200u
#define C41_GFP_ZERO	0x8000u

static inline gfp_t c41_gfp(unsigned int old)
{
	gfp_t g = (old & C41_GFP_WAIT) ? GFP_KERNEL : GFP_ATOMIC;

	/* the old code's view of "may sleep" cannot be trusted in every
	 * context it is entered from now; be conservative */
	if (in_interrupt() || irqs_disabled())
		g = GFP_ATOMIC;
	if (old & C41_GFP_ZERO)
		g |= __GFP_ZERO;
	if (old & C41_GFP_NOWARN)
		g |= __GFP_NOWARN;
	return g;
}

/* ---- shadow objects: a current-kernel object standing behind an old one */
struct c41_shadow {
	struct hlist_node node;
	void *old;			/* key: address of the old object */
	int kind;
};
enum { C41_SH_TIMER, C41_SH_WORK, C41_SH_DWORK, C41_SH_TASKLET };

void *c41_shadow_get(void *old, int kind, size_t size, bool *created);
void *c41_shadow_find(void *old, int kind);
void c41_shadow_exit(void);

/* ---- old sk_buff */
struct sk_buff;
struct net_device;
void *c41_oskb_alloc(unsigned int size, unsigned int headroom, gfp_t gfp);
void c41_oskb_free(void *oskb);
void *c41_oskb_from_skb(struct sk_buff *skb, void *odev, unsigned int headroom);
struct sk_buff *c41_oskb_to_skb(void *oskb, struct net_device *dev, bool with_mac);

/* ---- old net_device <-> real */
struct net_device *c41_real_dev(void *odev);

/* ---- cfg80211 bridge (c41_cfg80211.c) */
int c41_cfg_netdev_attach(struct net_device *dev, u8 *odev);
void c41_cfg_netdev_detach(struct net_device *dev);
void c41_cfg_netdev_sync(struct net_device *dev);
void c41_cfg_scan_cancel(struct net_device *dev);
bool c41_cfg_in_op(struct net_device *dev);
u8 *c41_odev_of(struct net_device *dev);
int c41_ndev_driver_stop(struct net_device *dev);
int c41_ndev_driver_open(struct net_device *dev);

/* ---- pci */
struct device *c41_real_device(void *odevice);

extern int c41_debug;
int c41_user_ioctl_enter(void);
void c41_user_ioctl_exit(int slot);
int c41_net_init(void);
void c41_net_exit(void);
int c41_nvram_init(void);
void c41_nvram_exit(void);

#define c41_once(fmt, ...) pr_warn_once("c41shim: " fmt, ##__VA_ARGS__)

#endif
