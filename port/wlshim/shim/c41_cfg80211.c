// SPDX-License-Identifier: GPL-2.0-only
/*
 * c41shim: cfg80211 bridge.
 *
 * The stock driver registers a wiphy and a cfg80211_ops table laid out for
 * the vendor 4.1 kernel.  Here each old wiphy is backed by a real one:
 *
 *   kernel cfg80211  --real ops (this file)-->  old ops in the driver
 *   driver events (cfg80211_new_sta(), ...)  -->  real cfg80211 calls
 *
 * Structures are translated member by member through c41_offsets.h; no
 * old-layout object is ever handed to the kernel and no current-layout
 * object to the driver.
 *
 * Scope: access point operation (start/stop/beacon, keys, stations,
 * management frames, external authentication) and scanning.  Station
 * mode connect/roam is not bridged.
 */
#include <linux/unaligned.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/rtnetlink.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <linux/ctype.h>
#include <net/cfg80211.h>
#include "c41.h"
#include "c41_offsets.h"

#define C41_STUB(name, ret)			\
	long c41_##name(void) { return ret; }	\
	C41_EXPORT(name)

#define OW(w, type, f)		O(w, type, OF(wiphy, f))
#define OLD_BANDS		3	/* 2.4, 5, 60 GHz */
#define OLD_IFTYPES		12	/* entries in the old mgmt_stypes table */

struct c41_wiphy {			/* wiphy_priv() of the real wiphy */
	struct list_head list;
	struct wiphy *real;
	u8 *old;			/* old-layout wiphy followed by driver private */
	const u8 *oops;			/* old cfg80211_ops */
	const u8 *old_regd;
	bool registered;
	struct task_struct *owner;	/* task inside an operation (holds the wiphy lock) */
	struct cfg80211_scan_request *scan_real;
	u8 *scan_old, *scan_stale;
	struct ieee80211_txrx_stypes stypes[NUM_NL80211_IFTYPES];
	struct ieee80211_iface_combination *combs;
	int n_combs;
	int txp_type, txp_mbm;
	bool txp_set;
	char country[2];
	char country_want[2];	/* asked for; applied when no access point is up */
	bool deferred;
	struct work_struct regd_work;
	struct ieee80211_regdomain *regd_pending;
	struct wiphy_delayed_work apscan_work;
	struct cfg80211_scan_request *apscan_req;
	int apscan_tries;
};

#define C41_MAX_STAS	128
#define C41_SAE_OK	8

struct c41_wdev {
	struct wireless_dev wdev;	/* must be first */
	u8 *old;			/* old-layout wireless_dev owned by the driver */
	struct cfg80211_chan_def chandef;
	bool have_chandef;
	u32 stypes;
	struct work_struct chsw;
	u8 stas[C41_MAX_STAS][ETH_ALEN];	/* the driver has no dump_station */
	int n_stas;
	/* WPA3 access point: see c41_op_external_auth() */
	u8 sae_ok[C41_SAE_OK][ETH_ALEN];
	unsigned long sae_ok_at[C41_SAE_OK];
	u8 assoc_mac[ETH_ALEN];
	bool assoc_reassoc;
	struct work_struct assoc_work;
	/* driver-side radar detection: see c41_dfs_work() */
	struct delayed_work dfs_work;
	struct cfg80211_chan_def dfs_chandef;
	int dfs_phase, dfs_idle, dfs_last;
};

enum { C41_DFS_OFF, C41_DFS_ANNOUNCE, C41_DFS_CAC, C41_DFS_ISM };

/* diagnostic switches for the driver work-arounds below */
static bool c41_fixht = true;
module_param_named(fixht, c41_fixht, bool, 0644);
static bool c41_setcs = true;
module_param_named(setcs, c41_setcs, bool, 0644);
static bool c41_owrtnames = true;
module_param_named(owrtnames, c41_owrtnames, bool, 0444);
static bool c41_setcountry = true;
module_param_named(setcountry, c41_setcountry, bool, 0644);
static bool c41_stainfo = true;
module_param_named(stainfo, c41_stainfo, bool, 0644);
static bool c41_downtype = true;
module_param_named(downtype, c41_downtype, bool, 0644);
static bool c41_claimdfs;
module_param_named(claimdfs, c41_claimdfs, bool, 0444);
static bool c41_dfsoffload;
module_param_named(dfsoffload, c41_dfsoffload, bool, 0444);
MODULE_PARM_DESC(dfsoffload, "radar channels: let the driver do the availability check and radar detection itself and report its progress (untested, off by default)");
static bool c41_quietopen = true;
module_param_named(quietopen, c41_quietopen, bool, 0644);
static int (*c41_ioctl_set)(void *, unsigned int, const void *, unsigned int);
static bool c41_starole = true;
module_param_named(starole, c41_starole, bool, 0644);
MODULE_PARM_DESC(starole, "clear the driver's access point role when an interface becomes a client");
static int (*c41_ioctl_get)(void *, unsigned int, void *, unsigned int);
static bool c41_rsnxe = true;
module_param_named(rsnxe, c41_rsnxe, bool, 0644);
static int (*c41_iovar_setbuf)(void *, const char *, const void *, int, void *, int, void *);
static int (*c41_iovar_getbuf)(void *, const char *, const void *, int, void *, int, void *);
static bool c41_aprole = true;
module_param_named(aprole, c41_aprole, bool, 0644);
static bool c41_splitassoc = true;
module_param_named(splitassoc, c41_splitassoc, bool, 0644);
static bool c41_earlyband = true;
module_param_named(earlyband, c41_earlyband, bool, 0644);

static LIST_HEAD(c41_wiphys);
static DEFINE_SPINLOCK(c41_wiphys_lock);

#define wiphy_priv_old(o)	((void *)((u8 *)(o) + ALIGN(OSZ(wiphy), 32)))

static struct c41_wiphy *cw_of_old(const void *old)
{
	struct c41_wiphy *cw, *r = NULL;
	unsigned long fl;

	spin_lock_irqsave(&c41_wiphys_lock, fl);
	list_for_each_entry(cw, &c41_wiphys, list)
		if (cw->old == old) {
			r = cw;
			break;
		}
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	return r;
}

static inline struct c41_wiphy *cw_of(struct wiphy *w)
{
	return wiphy_priv(w);
}

u8 *c41_odev_of(struct net_device *dev);		/* c41_net.c */

static inline u8 *owdev_of_dev(struct net_device *dev)
{
	return dev && dev->ieee80211_ptr ?
		container_of(dev->ieee80211_ptr, struct c41_wdev, wdev)->old : NULL;
}

static inline u8 *owdev_of(struct wireless_dev *wdev)
{
	return wdev ? container_of(wdev, struct c41_wdev, wdev)->old : NULL;
}

static struct wireless_dev *rwdev_of_old(u8 *owdev)
{
	struct net_device *dev;

	if (!owdev || !O(owdev, void *, OF(wireless_dev, netdev)))
		return NULL;
	dev = c41_real_dev(O(owdev, void *, OF(wireless_dev, netdev)));
	return dev ? dev->ieee80211_ptr : NULL;
}

static struct wireless_dev *rwdev_of_odev(u8 *odev)
{
	struct net_device *dev = odev ? c41_real_dev(odev) : NULL;

	return dev ? dev->ieee80211_ptr : NULL;
}

/* is the current task inside one of our operations (wiphy lock held)? */
bool c41_cfg_in_op(struct net_device *dev)
{
	struct wireless_dev *wdev = dev->ieee80211_ptr;

	return wdev && wdev->wiphy && cw_of(wdev->wiphy)->owner == current;
}

#define OOP(cw, name)	O((cw)->oops, void *, OF(cfg80211_ops, name))

/* enter/leave an old operation */
#define OP_ENTER(cw)	struct task_struct *__prev = (cw)->owner; (cw)->owner = current
#define OP_LEAVE(cw)	(cw)->owner = __prev

/* ------------------------------------------------------------ channels */

void *c41___ieee80211_get_channel(void *wiphy, int freq);	/* c41_bcm.c */

static u8 *ochan_of(struct c41_wiphy *cw, struct ieee80211_channel *c)
{
	return c ? c41___ieee80211_get_channel(cw->old, c->center_freq) : NULL;
}

static struct ieee80211_channel *rchan_of(struct c41_wiphy *cw, const u8 *ochan)
{
	return ochan ? ieee80211_get_channel(cw->real,
			O(ochan, u16, OF(ieee80211_channel, center_freq))) : NULL;
}

static void chandef_to_old(struct c41_wiphy *cw, u8 *o, const struct cfg80211_chan_def *d)
{
	memset(o, 0, OSZ(cfg80211_chan_def));
	O(o, void *, OF(cfg80211_chan_def, chan)) = ochan_of(cw, d->chan);
	O(o, u32, OF(cfg80211_chan_def, width)) = d->width;
	O(o, u32, OF(cfg80211_chan_def, center_freq1)) = d->center_freq1;
	O(o, u32, OF(cfg80211_chan_def, center_freq2)) = d->center_freq2;
}

static bool chandef_from_old(struct c41_wiphy *cw, struct cfg80211_chan_def *d, const u8 *o)
{
	memset(d, 0, sizeof(*d));
	d->chan = rchan_of(cw, O(o, void *, OF(cfg80211_chan_def, chan)));
	d->width = O(o, u32, OF(cfg80211_chan_def, width));
	d->center_freq1 = O(o, u32, OF(cfg80211_chan_def, center_freq1));
	d->center_freq2 = O(o, u32, OF(cfg80211_chan_def, center_freq2));
	return d->chan && cfg80211_chandef_valid(d);
}

#define OLD_CHAN_FLAGS	0x1fffu	/* identical bit meanings up to NO_10MHZ */

/*
 * The driver fills in only a token HT capability (20 MHz, one stream): its
 * own hostapd never looked at it.  Standard hostapd refuses 40/80 MHz
 * without it, so describe what the radio can really do, taken from the
 * VHT capability the driver does fill in properly (or, without one, from
 * the number of receive antennas).
 */
static void c41_fix_ht_cap(struct wiphy *w, struct ieee80211_supported_band *sb)
{
	u16 map = le16_to_cpu(sb->vht_cap.vht_mcs.rx_mcs_map);
	int i, nss = 0;

	if (!sb->ht_cap.ht_supported || !c41_fixht)
		return;
	if (sb->vht_cap.vht_supported) {
		for (i = 0; i < 4; i++)
			if (((map >> (2 * i)) & 3) != IEEE80211_VHT_MCS_NOT_SUPPORTED)
				nss = i + 1;
		if (sb->vht_cap.cap & IEEE80211_VHT_CAP_RXLDPC)
			sb->ht_cap.cap |= IEEE80211_HT_CAP_LDPC_CODING;
	} else {
		nss = min(hweight32(w->available_antennas_rx), 4);
	}
	for (i = 0; i < nss; i++)
		sb->ht_cap.mcs.rx_mask[i] = 0xff;
	sb->ht_cap.cap |= IEEE80211_HT_CAP_SUP_WIDTH_20_40 | IEEE80211_HT_CAP_SGI_20 |
			  IEEE80211_HT_CAP_SGI_40;
	sb->ht_cap.mcs.tx_params |= IEEE80211_HT_MCS_TX_DEFINED;
}

/* the driver edits its own channel table when its country changes */
static void c41_sync_chan_flags(struct c41_wiphy *cw)
{
	int b, i;

	for (b = 0; b < OLD_BANDS && b < NUM_NL80211_BANDS; b++) {
		struct ieee80211_supported_band *sb = cw->real->bands[b];
		u8 *osb = O(cw->old, u8 *, OF(wiphy, bands) + b * sizeof(void *));
		u8 *och;

		if (!sb)
			continue;
		if (!osb) {	/* the driver dropped this band for this radio */
			for (i = 0; i < sb->n_channels; i++)
				sb->channels[i].flags |= IEEE80211_CHAN_DISABLED;
			continue;
		}
		/* the HT/VHT capabilities are only filled in once the radio is up */
		memcpy(&sb->ht_cap, osb + OF(ieee80211_supported_band, ht_cap), sizeof(sb->ht_cap));
		memcpy(&sb->vht_cap, osb + OF(ieee80211_supported_band, vht_cap), sizeof(sb->vht_cap));
		c41_fix_ht_cap(cw->real, sb);
		och = O(osb, u8 *, OF(ieee80211_supported_band, channels));
		for (i = 0; i < sb->n_channels; i++) {
			int on = O(osb, int, OF(ieee80211_supported_band, n_channels)), k;
			u8 *oc = NULL;

			/* the driver shortens its table to the channels its
			 * country allows: one it no longer lists is off */
			for (k = 0; k < on; k++)
				if (O(och + k * OSZ(ieee80211_channel), u16,
				      OF(ieee80211_channel, center_freq)) == sb->channels[i].center_freq) {
					oc = och + k * OSZ(ieee80211_channel);
					break;
				}
			if (!oc) {
				sb->channels[i].flags |= IEEE80211_CHAN_DISABLED;
				continue;
			}
			sb->channels[i].flags =
				O(oc, u32, OF(ieee80211_channel, flags)) & OLD_CHAN_FLAGS;
			/* The driver also marks radar channels "no initiating
			 * radiation"; with its own radar handling in use that
			 * would only stop hostapd from choosing them. */
			if (c41_dfsoffload && (sb->channels[i].flags & IEEE80211_CHAN_RADAR))
				sb->channels[i].flags &= ~IEEE80211_CHAN_NO_IR;
			/* The driver marks every 5 GHz channel "no HT40" yet
			 * allows 80 MHz on it.  Where 80 MHz is allowed, allow
			 * the 40 MHz half of the standard channel pairing too. */
			if (b == NL80211_BAND_5GHZ &&
			    !(sb->channels[i].flags & (IEEE80211_CHAN_DISABLED | IEEE80211_CHAN_NO_80MHZ))) {
				int ch = (sb->channels[i].center_freq - 5000) / 5;
				int k = ch >= 149 ? (ch - 149) / 4 : (ch - 36) / 4;

				if (ch >= 36 && ch <= 161) {
					sb->channels[i].flags &= ~IEEE80211_CHAN_NO_HT40;
					sb->channels[i].flags |= (k & 1) ? IEEE80211_CHAN_NO_HT40PLUS
									 : IEEE80211_CHAN_NO_HT40MINUS;
				}
			}
			/*
			 * No radar detection through this bridge, so an access
			 * point must not start on a radar channel.  hostapd
			 * cannot be told that per driver (it assumes radar
			 * support whenever the kernel lists interface
			 * combinations, and then picks such channels itself and
			 * fails), so the channels are switched off altogether.
			 * The cost: client mode cannot join a network on them
			 * either (claimdfs=1 restores the driver's own flags).
			 */
			if (!c41_claimdfs && !c41_dfsoffload &&
			    (sb->channels[i].flags & IEEE80211_CHAN_RADAR)) {
				sb->channels[i].flags |= IEEE80211_CHAN_DISABLED;
				/* the regulatory code rebuilds flags from this */
				sb->channels[i].orig_flags |= IEEE80211_CHAN_DISABLED;
			}
			/* the old Japanese 5 GHz channels (34, 38, 42, 46) are
			 * off the 20 MHz raster everything else uses */
			if (b == NL80211_BAND_5GHZ && sb->channels[i].center_freq < 5250 &&
			    sb->channels[i].center_freq % 20 == 10)
				sb->channels[i].flags |= IEEE80211_CHAN_DISABLED;
		}
	}
}

/* --------------------------------------------------------- operations */

static struct wireless_dev *c41_op_add_virtual_intf(struct wiphy *w, const char *name,
						    unsigned char nat, enum nl80211_iftype type,
						    struct vif_params *params)
{
	struct c41_wiphy *cw = cw_of(w);
	void *(*fn)(void *, const char *, unsigned char, int, u32 *, void *) =
		OOP(cw, add_virtual_intf);
	u8 ovp[C41_SIZEOF_vif_params] = {};
	struct wireless_dev *r;
	u32 flags = 0;
	u8 *owdev;

	if (!fn)
		return ERR_PTR(-EOPNOTSUPP);
	if (params) {
		O(ovp, int, OF(vif_params, use_4addr)) = params->use_4addr;
		memcpy(ovp + OF(vif_params, macaddr), params->macaddr, ETH_ALEN);
	}
	{
		OP_ENTER(cw);
		owdev = fn(cw->old, name, nat, type, &flags, ovp);
		OP_LEAVE(cw);
	}
	if (IS_ERR_OR_NULL(owdev))
		return owdev ? (void *)owdev : ERR_PTR(-ENODEV);
	r = rwdev_of_old(owdev);
	return r ? r : ERR_PTR(-ENODEV);
}

static int c41_op_del_virtual_intf(struct wiphy *w, struct wireless_dev *wdev)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *) = OOP(cw, del_virtual_intf);
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	if (wdev->netdev)
		c41_cfg_scan_cancel(wdev->netdev);
	{
		OP_ENTER(cw);
		r = fn(cw->old, owdev_of(wdev));
		OP_LEAVE(cw);
	}
	return r;
}

/*
 * A radio that ran an access point can keep the driver's access point
 * role when it is switched to client mode: the type change succeeds, scans
 * work, and every connection attempt then fails with "not a station"
 * ("wpaie set error (-7)").  Clear the role, which needs the driver down.
 * Call with the operation entered; @reopen says whether to bring the
 * driver back up.
 */
static void c41_fix_sta_role(struct net_device *dev, bool reopen, const char *when)
{
	__le32 v = 0;
	int r;

	if (!c41_starole || !c41_ioctl_get || !c41_ioctl_set)
		return;
	if (c41_ioctl_get(c41_odev_of(dev), 117 /* WLC_GET_AP */, &v, sizeof(v)) || !v)
		return;
	v = 0;
	c41_ioctl_set(c41_odev_of(dev), 3 /* WLC_DOWN */, NULL, 0);
	r = c41_ioctl_set(c41_odev_of(dev), 118 /* WLC_SET_AP */, &v, sizeof(v));
	if (reopen)
		c41_ioctl_set(c41_odev_of(dev), 2 /* WLC_UP */, NULL, 0);
	pr_info("c41shim: %s: access point role cleared %s (%d)\n", dev->name, when, r);
}

static int c41_op_change_virtual_intf(struct wiphy *w, struct net_device *dev,
				      enum nl80211_iftype type, struct vif_params *params)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, int, u32 *, void *) = OOP(cw, change_virtual_intf);
	u8 ovp[C41_SIZEOF_vif_params] = {};
	u32 flags = 0;
	bool bounce;
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	/*
	 * Leaving access point mode with the interface up leaves the driver
	 * unable to start an access point afterwards (its security set-up
	 * fails, and keeps failing).  hostapd does exactly that to scan
	 * before it starts.  With the interface down the driver copes, so
	 * close the driver's side around the change; the kernel's view of
	 * the interface stays as it is.
	 */
	bounce = c41_downtype && netif_running(dev) && type != dev->ieee80211_ptr->iftype &&
		 dev->ieee80211_ptr->iftype == NL80211_IFTYPE_AP;
	if (params) {
		O(ovp, int, OF(vif_params, use_4addr)) = params->use_4addr;
		memcpy(ovp + OF(vif_params, macaddr), params->macaddr, ETH_ALEN);
	}
	{
		OP_ENTER(cw);
		if (bounce)
			c41_ndev_driver_stop(dev);
		r = fn(cw->old, c41_odev_of(dev), type, &flags, ovp);
		/*
		 * Coming back from client mode the driver reports access point
		 * mode but its network slot keeps the client role, and every
		 * later access point start fails in the security set-up.
		 * Switching the mode off and on again inside the driver makes
		 * it rebuild the slot.
		 */
		if (!r && c41_aprole && c41_ioctl_set && type == NL80211_IFTYPE_AP &&
		    dev->ieee80211_ptr->iftype == NL80211_IFTYPE_STATION) {
			__le32 v = 0;
			int r3;

			c41_ioctl_set(c41_odev_of(dev), 3 /* WLC_DOWN */, NULL, 0);
			r3 = c41_ioctl_set(c41_odev_of(dev), 118 /* WLC_SET_AP */, &v, sizeof(v));
			v = cpu_to_le32(1);
			if (!r3)
				r3 = c41_ioctl_set(c41_odev_of(dev), 118, &v, sizeof(v));
			if (r3)
				pr_warn("c41shim: %s: resetting the access point role failed (%d)\n",
					dev->name, r3);
			if (netif_running(dev) && !bounce)
				c41_ioctl_set(c41_odev_of(dev), 2 /* WLC_UP */, NULL, 0);
		}
		if (!r && type == NL80211_IFTYPE_STATION)
			c41_fix_sta_role(dev, netif_running(dev) && !bounce, "at the type change");
		if (bounce) {
			int r2 = c41_ndev_driver_open(dev);

			if (r2)
				pr_warn("c41shim: %s: reopening after a type change failed (%d)\n",
					dev->name, r2);
		}
		OP_LEAVE(cw);
	}
	if (!r) {
		struct c41_wdev *cd = container_of(dev->ieee80211_ptr, struct c41_wdev, wdev);

		dev->ieee80211_ptr->iftype = type;
		if (cd->old)	/* done by the cfg80211 core the driver was built for */
			O(cd->old, u32, OF(wireless_dev, iftype)) = type;
	}
	return r;
}

/*
 * The driver falls back to station mode on its own (when the interface
 * goes down); the current kernel does not ask for a type the interface
 * already has, so bring the driver back in line before using it.
 */
static int c41_sync_iftype(struct wiphy *w, struct net_device *dev)
{
	struct c41_wdev *cd = container_of(dev->ieee80211_ptr, struct c41_wdev, wdev);

	if (!cd->old || O(cd->old, u32, OF(wireless_dev, iftype)) == dev->ieee80211_ptr->iftype)
		return 0;
	return c41_op_change_virtual_intf(w, dev, dev->ieee80211_ptr->iftype, NULL);
}

static void key_to_old(u8 *o, const struct key_params *p)
{
	memset(o, 0, OSZ(key_params));
	O(o, const u8 *, OF(key_params, key)) = p->key;
	O(o, const u8 *, OF(key_params, seq)) = p->seq;
	O(o, int, OF(key_params, key_len)) = p->key_len;
	O(o, int, OF(key_params, seq_len)) = p->seq_len;
	O(o, u32, OF(key_params, cipher)) = p->cipher;
}

/* cfg80211 key callbacks: older versions pass "bool pairwise", newer ones
 * the key type.  The old driver only knows pairwise or not. */
#ifdef C41_KEY_OPS_TAKE_TYPE
typedef enum nl80211_key_type c41_keysel_t;
#define C41_PAIRWISE(k) ((k) == NL80211_KEYTYPE_PAIRWISE)
#else
typedef bool c41_keysel_t;
#define C41_PAIRWISE(k) (k)
#endif

static int c41_op_add_key(struct wiphy *w, struct wireless_dev *wdev, int link_id, u8 idx,
			  c41_keysel_t ksel, const u8 *mac, struct key_params *params)
{
	bool pairwise = C41_PAIRWISE(ksel);
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, u8, bool, const u8 *, void *) = OOP(cw, add_key);
	u8 ok[C41_SIZEOF_key_params];
	int r;

	if (!fn || !wdev->netdev)
		return -EOPNOTSUPP;
	key_to_old(ok, params);
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(wdev->netdev), idx, pairwise, mac, ok);
		OP_LEAVE(cw);
	}
	return r;
}

struct c41_getkey {
	void *cookie;
	void (*cb)(void *cookie, struct key_params *);
};

static void c41_getkey_cb(void *cookie, u8 *ok)
{
	struct c41_getkey *g = cookie;
	struct key_params p = {
		.key = O(ok, const u8 *, OF(key_params, key)),
		.seq = O(ok, const u8 *, OF(key_params, seq)),
		.key_len = O(ok, int, OF(key_params, key_len)),
		.seq_len = O(ok, int, OF(key_params, seq_len)),
		.cipher = O(ok, u32, OF(key_params, cipher)),
	};

	g->cb(g->cookie, &p);
}

static int c41_op_get_key(struct wiphy *w, struct wireless_dev *wdev, int link_id, u8 idx,
			  c41_keysel_t ksel, const u8 *mac, void *cookie,
			  void (*cb)(void *cookie, struct key_params *))
{
	bool pairwise = C41_PAIRWISE(ksel);
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, u8, bool, const u8 *, void *, void *) = OOP(cw, get_key);
	struct c41_getkey g = { cookie, cb };
	int r;

	if (!fn || !wdev->netdev)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(wdev->netdev), idx, pairwise, mac, &g, c41_getkey_cb);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_del_key(struct wiphy *w, struct wireless_dev *wdev, int link_id, u8 idx,
			  c41_keysel_t ksel, const u8 *mac)
{
	bool pairwise = C41_PAIRWISE(ksel);
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, u8, bool, const u8 *) = OOP(cw, del_key);
	int r;

	if (!fn || !wdev->netdev)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(wdev->netdev), idx, pairwise, mac);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_set_default_key(struct wiphy *w, struct net_device *dev, int link_id,
				  u8 idx, bool unicast, bool multicast)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, u8, bool, bool) = OOP(cw, set_default_key);
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), idx, unicast, multicast);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_set_default_mgmt_key(struct wiphy *w, struct wireless_dev *wdev,
				       int link_id, u8 idx)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, u8) = OOP(cw, set_default_mgmt_key);
	int r;

	if (!fn || !wdev->netdev)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(wdev->netdev), idx);
		OP_LEAVE(cw);
	}
	return r;
}

static void beacon_to_old(u8 *o, const struct cfg80211_beacon_data *b)
{
#define BF(f) O(o, const u8 *, OF(cfg80211_beacon_data, f)) = b->f; \
	      O(o, size_t, OF(cfg80211_beacon_data, f##_len)) = b->f##_len
	memset(o, 0, OSZ(cfg80211_beacon_data));
	BF(head);
	BF(tail);
	BF(beacon_ies);
	BF(proberesp_ies);
	BF(assocresp_ies);
	BF(probe_resp);
#undef BF
}

static int (*c41_iovar_setint)(void *ndev, const char *name, int val);

void c41_cfg_set_iovar_setint(int (*fn)(void *ndev, const char *name, int val))
{
	c41_iovar_setint = fn;
}
EXPORT_SYMBOL(c41_cfg_set_iovar_setint);

static int (*c41_band_update)(void *cfg, int notify);
static int (*c41_iovar_setbuf)(void *, const char *, const void *, int, void *, int, void *);
static int (*c41_ioctl_set)(void *, unsigned int, const void *, unsigned int);

void c41_cfg_set_wl_ioctl(int (*setbuf)(void *, const char *, const void *, int, void *, int, void *),
			  int (*ioctl_set)(void *, unsigned int, const void *, unsigned int))
{
	c41_iovar_setbuf = setbuf;
	c41_ioctl_set = ioctl_set;
}
EXPORT_SYMBOL(c41_cfg_set_wl_ioctl);

/*
 * Country.  The driver has no regulatory notifier: on the vendor firmware
 * its country comes from NVRAM and vendor tools.  Its regulatory database
 * on this router knows only a handful of countries, so map what cfg80211
 * asks for onto those; anything else keeps the driver's built-in default.
 */
static const char *c41_country_map(const char *a2)
{
	static const char * const direct[] = { "AU", "CA", "CN", "DE", "JP", "KR", "SG", "TW", "US" };
	static const char etsi[] =	/* EU, EFTA and UK: same rules as DE */
		"ATBEBGHRCYCZDKEEFIFRGRHUIEITLVLTLUMTNLPLPTROSKSIESSEISLINOCHGB";
	int i;

	for (i = 0; i < ARRAY_SIZE(direct); i++)
		if (!memcmp(a2, direct[i], 2))
			return direct[i];
	for (i = 0; etsi[i]; i += 2)
		if (!memcmp(a2, etsi + i, 2))
			return "DE";
	return NULL;
}

static void c41_set_country(struct c41_wiphy *cw, const char *a2)
{
	struct { char abbrev[4]; s32 rev; char ccode[4]; } c = { .rev = -1 };
	const char *cc = c41_country_map(a2);
	struct wireless_dev *wdev;
	struct net_device *dev = NULL;
	u8 *buf;
	int r;

	if (!c41_setcountry || !c41_iovar_setbuf || !c41_ioctl_set)
		return;
	list_for_each_entry(wdev, &cw->real->wdev_list, list) {
		if (wdev->links[0].ap.beacon_interval)
			return;		/* never under a running access point */
		if (wdev->netdev && !dev)
			dev = wdev->netdev;
	}
	if (!dev)
		return;
	if (!cc) {
		pr_info("c41shim: %s: country %.2s is not in the driver's database; keeping its default\n",
			wiphy_name(cw->real), a2);
		return;
	}
	if (!memcmp(cw->country, cc, 2))
		return;
	buf = kzalloc(256, GFP_KERNEL);
	if (!buf)
		return;
	memcpy(c.abbrev, cc, 2);
	memcpy(c.ccode, cc, 2);
	r = c41_iovar_setbuf(c41_odev_of(dev), "country", &c, sizeof(c), buf, 256, NULL);
	if (r) {	/* only accepted with the radio down */
		c41_ioctl_set(c41_odev_of(dev), 3 /* WLC_DOWN */, NULL, 0);
		r = c41_iovar_setbuf(c41_odev_of(dev), "country", &c, sizeof(c), buf, 256, NULL);
		if (netif_running(dev))
			c41_ioctl_set(c41_odev_of(dev), 2 /* WLC_UP */, NULL, 0);
	}
	kfree(buf);
	if (r) {
		pr_warn("c41shim: %s: setting country %s failed (%d)\n", wiphy_name(cw->real), cc, r);
		return;
	}
	memcpy(cw->country, cc, 2);
	pr_info("c41shim: %s: country %.2s -> driver country %s\n", wiphy_name(cw->real), a2, cc);
	if (c41_band_update)
		c41_band_update(wiphy_priv_old(cw->old), 0);
	c41_sync_chan_flags(cw);
}

static void c41_reg_notifier(struct wiphy *w, struct regulatory_request *req)
{
	if (req->initiator != NL80211_REGDOM_SET_BY_USER &&
	    req->initiator != NL80211_REGDOM_SET_BY_COUNTRY_IE)
		return;
	if (!isalpha(req->alpha2[0]) || !isalpha(req->alpha2[1]))
		return;
	memcpy(cw_of(w)->country_want, req->alpha2, 2);
	c41_set_country(cw_of(w), req->alpha2);
}

/*
 * The country cannot change under a running access point, and cfg80211
 * announces a change only once, so a request that arrived while one was up
 * is repeated here, before the next access point start or connection.
 */
static void c41_retry_country(struct c41_wiphy *cw)
{
	const char *cc = cw->country_want[0] ? c41_country_map(cw->country_want) : NULL;

	if (cc && memcmp(cc, cw->country, 2))
		c41_set_country(cw, cw->country_want);
}

/*
 * In access point mode the driver only notes the requested channel and
 * leaves the radio where it was: on the vendor firmware its own tools set
 * the channel.  Set the driver's "chanspec" (band, width, control sideband
 * and centre channel in one word) from the channel definition instead.
 */
static void c41_set_chanspec(struct net_device *dev, const struct cfg80211_chan_def *d)
{
	int ctl, center, n20, sb, r;
	u16 cs;

	if (!c41_iovar_setint || !d->chan || !c41_setcs)
		return;
	switch (d->width) {
	case NL80211_CHAN_WIDTH_20_NOHT:
	case NL80211_CHAN_WIDTH_20:	cs = 0x1000; n20 = 1; break;
	case NL80211_CHAN_WIDTH_40:	cs = 0x1800; n20 = 2; break;
	case NL80211_CHAN_WIDTH_80:	cs = 0x2000; n20 = 4; break;
	default:
		pr_warn("c41shim: %s: channel width %d not supported\n", dev->name, d->width);
		return;
	}
	ctl = ieee80211_frequency_to_channel(d->chan->center_freq);
	center = n20 == 1 ? ctl : ieee80211_frequency_to_channel(d->center_freq1);
	sb = (ctl - (center - 2 * (n20 - 1))) / 4;
	if (ctl <= 0 || center <= 0 || center > 255 || sb < 0 || sb >= n20)
		return;
	cs |= center | (sb << 8);
	if (d->chan->band == NL80211_BAND_5GHZ)
		cs |= 0xc000;
	r = c41_iovar_setint(c41_odev_of(dev), "chanspec", cs);
	if (r)
		pr_warn("c41shim: %s: setting chanspec 0x%04x failed (%d)\n", dev->name, cs, r);
}

static int c41_apply_tx_power(struct c41_wiphy *cw);

/*
 * The driver keeps two copies of the RSNXE: the one last handed to it and
 * the one it writes into beacons.  The second is only resized when the
 * element grows; a shorter element is copied in under the old length byte.
 * Connecting as a WPA3 client stores a three byte element (the driver hands
 * over the whole element there, header included), an access point's is one
 * byte, so an access point started on a radio that was a client before
 * beacons a malformed RSNXE.  Stations compare it with the one in the key
 * handshake and refuse to connect.
 *
 * The beacon copy is dropped when a beacon is built while no element is
 * set, and setting the element does not rebuild the beacon by itself, so:
 * clear, rebuild, set, rebuild.  Setting the hidden-SSID flag (to the value
 * it already has) is the rebuild trigger.
 */
static void c41_sync_rsnxe(struct net_device *dev, const struct cfg80211_beacon_data *b,
			   bool flush, bool hidden)
{
	static const u8 none[1];
	const struct element *e = NULL;
	__le32 closed = cpu_to_le32(hidden);
	void *odev = c41_odev_of(dev);
	u8 *buf;
	int r = 0;

	if (!c41_rsnxe || !c41_iovar_setbuf)
		return;
	if (b->tail && b->tail_len)
		e = cfg80211_find_elem(WLAN_EID_RSNX, b->tail, b->tail_len);
	buf = kzalloc(512, GFP_KERNEL);
	if (!buf)
		return;
	if (flush) {
		r = c41_iovar_setbuf(odev, "rsnxe", none, 0, buf, 512, NULL);
		if (!r)
			r = c41_iovar_setbuf(odev, "closednet", &closed, sizeof(closed), buf, 512, NULL);
	}
	if (!r && e && e->datalen)
		r = c41_iovar_setbuf(odev, "rsnxe", e->data, e->datalen, buf, 512, NULL);
	if (!r && flush)
		r = c41_iovar_setbuf(odev, "closednet", &closed, sizeof(closed), buf, 512, NULL);
	if (r)
		pr_warn_ratelimited("c41shim: %s: setting the RSNXE failed (%d)\n", dev->name, r);
	kfree(buf);
}

/*
 * Driver-side radar detection ("DFS offload", module parameter dfsoffload).
 *
 * The driver checks a radar channel for 60 s (or 10 min) by itself before it
 * beacons and afterwards watches for radar and moves away on its own; it
 * reports none of this through cfg80211.  Its "dfs_status" variable shows
 * where it is: 0 idle, 1 availability check before service, 2 in service,
 * 3 announcing a channel switch, 4 availability check after a switch,
 * 5/6 out of channels.  Poll that once a second and tell cfg80211 (and so
 * hostapd) when the check has started, finished, or radar was seen.
 */
#define C41_DFS_POLL	HZ

static bool c41_dfs_needs_cac(struct wiphy *w, const struct cfg80211_chan_def *d)
{
	if (cfg80211_chandef_dfs_required(w, d, NL80211_IFTYPE_AP) <= 0)
		return false;
	return cfg80211_chandef_dfs_usable(w, d);	/* not yet "available" */
}

static void c41_dfs_work(struct work_struct *work)
{
	struct c41_wdev *cd = container_of(to_delayed_work(work), struct c41_wdev, dfs_work);
	struct wiphy *w = cd->wdev.wiphy;
	struct net_device *dev;
	u8 buf[64] = {};
	u32 st, ms, cleared;
	bool again = true;
	int r;

	wiphy_lock(w);
	dev = cd->wdev.netdev;
	if (!dev || cd->dfs_phase == C41_DFS_OFF || !c41_iovar_getbuf)
		goto out_stop;
	if (cd->dfs_phase == C41_DFS_ANNOUNCE) {
		/* cfg80211 checks the finish time against these */
		cd->wdev.links[0].cac_start_time = jiffies;
		cd->wdev.links[0].cac_time_ms = 0;
		cfg80211_cac_event(dev, &cd->dfs_chandef, NL80211_RADAR_CAC_STARTED, GFP_KERNEL, 0);
		cd->dfs_phase = C41_DFS_CAC;
		cd->dfs_idle = 0;
		cd->dfs_last = -1;
	}
	r = c41_iovar_getbuf(c41_odev_of(dev), "dfs_status", NULL, 0, buf, sizeof(buf), NULL);
	if (r) {
		pr_warn("c41shim: %s: reading dfs_status failed (%d); radar state unknown\n",
			dev->name, r);
		goto out_abort;
	}
	st = get_unaligned_le32(buf);
	ms = get_unaligned_le32(buf + 4);
	cleared = get_unaligned_le16(buf + 8);
	if ((int)st != cd->dfs_last) {
		pr_info("c41shim: %s: dfs_status %u after %u ms, cleared chanspec 0x%04x\n",
			dev->name, st, ms, cleared);
		cd->dfs_last = st;
	}
	if (cd->dfs_phase == C41_DFS_CAC) {
		switch (st) {
		case 2:		/* in service: the check passed */
			cfg80211_cac_event(dev, &cd->dfs_chandef, NL80211_RADAR_CAC_FINISHED,
					   GFP_KERNEL, 0);
			cd->dfs_phase = C41_DFS_ISM;
			break;
		case 1: case 4:
			cd->dfs_idle = 0;
			break;
		case 5: case 6:	/* radar during the check and nowhere to go */
			cfg80211_radar_event(w, &cd->dfs_chandef, GFP_KERNEL);
			goto out_abort;
		default:	/* idle: give the driver a while to begin */
			if (++cd->dfs_idle > 20) {
				pr_warn("c41shim: %s: the driver never started its channel availability check\n",
					dev->name);
				goto out_abort;
			}
		}
	} else if (st != 2) {	/* C41_DFS_ISM: the driver is leaving the channel */
		pr_info("c41shim: %s: radar: the driver left in-service state (%u)\n", dev->name, st);
		cfg80211_radar_event(w, &cd->dfs_chandef, GFP_KERNEL);
		cd->dfs_phase = C41_DFS_OFF;
		again = false;
	}
	if (again)
		schedule_delayed_work(&cd->dfs_work, C41_DFS_POLL);
	wiphy_unlock(w);
	return;
out_abort:
	if (cd->dfs_phase == C41_DFS_CAC)
		cfg80211_cac_event(dev, &cd->dfs_chandef, NL80211_RADAR_CAC_ABORTED, GFP_KERNEL, 0);
out_stop:
	cd->dfs_phase = C41_DFS_OFF;
	wiphy_unlock(w);
}

static int c41_op_start_ap(struct wiphy *w, struct net_device *dev,
			   struct cfg80211_ap_settings *s)
{
	struct c41_wiphy *cw = cw_of(w);
	struct c41_wdev *cd = container_of(dev->ieee80211_ptr, struct c41_wdev, wdev);
	int (*fn)(void *, void *, void *) = OOP(cw, start_ap);
	u8 *o, *oc;
	int i, r;

	if (!fn)
		return -EOPNOTSUPP;
	c41_retry_country(cw);
	r = c41_sync_iftype(w, dev);
	if (r)
		pr_warn("c41shim: %s: could not put the driver back in AP mode (%d)\n", dev->name, r);
	c41_sync_chan_flags(cw);
	o = kzalloc(OSZ(cfg80211_ap_settings), GFP_KERNEL);
	if (!o)
		return -ENOMEM;
#define AP(type, f)	O(o, type, OF(cfg80211_ap_settings, f))
	chandef_to_old(cw, o + OF(cfg80211_ap_settings, chandef), &s->chandef);
	/* the driver takes the channel from the interface's preset channel
	 * definition, which the 4.1 cfg80211 core filled in before start_ap */
	if (cd->old)
		chandef_to_old(cw, cd->old + OF(wireless_dev, preset_chandef), &s->chandef);
	c41_set_chanspec(dev, &s->chandef);
	beacon_to_old(o + OF(cfg80211_ap_settings, beacon), &s->beacon);
	AP(int, beacon_interval) = s->beacon_interval;
	AP(int, dtim_period) = s->dtim_period;
	AP(const u8 *, ssid) = s->ssid;
	AP(size_t, ssid_len) = s->ssid_len;
	AP(u32, hidden_ssid) = s->hidden_ssid;
	AP(u8, privacy) = s->privacy;
	AP(u32, auth_type) = s->auth_type;
	AP(int, inactivity_timeout) = s->inactivity_timeout;
#undef AP
	oc = o + OF(cfg80211_ap_settings, crypto);
#define CR(type, f)	O(oc, type, OF(cfg80211_crypto_settings, f))
	CR(u32, wpa_versions) = s->crypto.wpa_versions;
	CR(u32, cipher_group) = s->crypto.cipher_group;
	CR(int, n_ciphers_pairwise) = min_t(int, s->crypto.n_ciphers_pairwise,
		(OF(cfg80211_crypto_settings, n_akm_suites) -
		 OF(cfg80211_crypto_settings, ciphers_pairwise)) / 4);
	for (i = 0; i < CR(int, n_ciphers_pairwise); i++)
		O(oc, u32, OF(cfg80211_crypto_settings, ciphers_pairwise) + 4 * i) =
			s->crypto.ciphers_pairwise[i];
	CR(int, n_akm_suites) = min_t(int, s->crypto.n_akm_suites,
		(OF(cfg80211_crypto_settings, control_port) -
		 OF(cfg80211_crypto_settings, akm_suites)) / 4);
	for (i = 0; i < CR(int, n_akm_suites); i++)
		O(oc, u32, OF(cfg80211_crypto_settings, akm_suites) + 4 * i) =
			s->crypto.akm_suites[i];
	CR(u8, control_port) = s->crypto.control_port;
	CR(__be16, control_port_ethertype) = s->crypto.control_port_ethertype;
	CR(u8, control_port_no_encrypt) = s->crypto.control_port_no_encrypt;
#undef CR
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), o);
		OP_LEAVE(cw);
	}
	kfree(o);
	if (!r) {
		c41_sync_rsnxe(dev, &s->beacon, true,
			       s->hidden_ssid != NL80211_HIDDEN_SSID_NOT_IN_USE);
		cd->chandef = s->chandef;
		cd->have_chandef = true;
		if (cw->txp_set && cw->txp_type != NL80211_TX_POWER_AUTOMATIC)
			c41_apply_tx_power(cw);
		if (c41_dfsoffload && c41_dfs_needs_cac(w, &s->chandef)) {
			cd->dfs_chandef = s->chandef;
			cd->dfs_phase = C41_DFS_ANNOUNCE;
			schedule_delayed_work(&cd->dfs_work, HZ / 10);
		}
	}
	return r;
}

static int c41_op_change_beacon(struct wiphy *w, struct net_device *dev,
				struct cfg80211_ap_update *info)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, void *) = OOP(cw, change_beacon);
	u8 ob[C41_SIZEOF_cfg80211_beacon_data];
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	beacon_to_old(ob, &info->beacon);
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), ob);
		OP_LEAVE(cw);
	}
	if (!r)
		c41_sync_rsnxe(dev, &info->beacon, false, false);
	return r;
}

static void c41_sta_track(struct wireless_dev *wdev, const u8 *mac, bool add);

static int c41_op_stop_ap(struct wiphy *w, struct net_device *dev, unsigned int link_id)
{
	struct c41_wiphy *cw = cw_of(w);
	struct c41_wdev *cd = container_of(dev->ieee80211_ptr, struct c41_wdev, wdev);
	int (*fn)(void *, void *) = OOP(cw, stop_ap);
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev));
		OP_LEAVE(cw);
	}
	c41_sta_track(dev->ieee80211_ptr, NULL, false);
	cd->have_chandef = false;
	/* the worker takes the wiphy lock we hold: only mark it stopped */
	if (cd->dfs_phase == C41_DFS_CAC)
		cfg80211_cac_event(dev, &cd->dfs_chandef, NL80211_RADAR_CAC_ABORTED, GFP_KERNEL, 0);
	cd->dfs_phase = C41_DFS_OFF;
	cancel_delayed_work(&cd->dfs_work);
	return r;
}

static int c41_op_del_station(struct wiphy *w, struct wireless_dev *wdev,
			      struct station_del_parameters *params)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, void *) = OOP(cw, del_station);
	u8 op[C41_SIZEOF_station_del_parameters] = {};
	int r;

	if (!fn || !wdev->netdev)
		return -EOPNOTSUPP;
	O(op, const u8 *, OF(station_del_parameters, mac)) = params->mac;
	O(op, u8, OF(station_del_parameters, subtype)) = params->subtype;
	O(op, u16, OF(station_del_parameters, reason_code)) = params->reason_code;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(wdev->netdev), op);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_change_station(struct wiphy *w, struct wireless_dev *wdev, const u8 *mac,
				 struct station_parameters *params)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, const u8 *, void *) = OOP(cw, change_station);
	u8 *op;
	int r;

	if (!fn || !wdev->netdev)
		return -EOPNOTSUPP;
	op = kzalloc(OSZ(station_parameters), GFP_KERNEL);
	if (!op)
		return -ENOMEM;
	O(op, u32, OF(station_parameters, sta_flags_mask)) = params->sta_flags_mask;
	O(op, u32, OF(station_parameters, sta_flags_set)) = params->sta_flags_set;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(wdev->netdev), mac, op);
		OP_LEAVE(cw);
	}
	kfree(op);
	return r;
}

static void rate_from_old(struct rate_info *r, const u8 *o)
{
	r->flags = O(o, u8, OF(rate_info, flags)) & 0x7;	/* MCS, VHT_MCS, SHORT_GI */
	r->mcs = O(o, u8, OF(rate_info, mcs));
	r->legacy = O(o, u16, OF(rate_info, legacy));
	r->nss = O(o, u8, OF(rate_info, nss));
	r->bw = min_t(u8, O(o, u8, OF(rate_info, bw)), RATE_INFO_BW_160);
}

static void sinfo_from_old(struct station_info *s, const u8 *o)
{
	u32 f = O(o, u32, OF(station_info, filled));

#define SI(bit, member, type) \
	if (f & BIT(NL80211_STA_INFO_##bit)) { \
		s->member = O(o, type, OF(station_info, member)); \
		s->filled |= BIT_ULL(NL80211_STA_INFO_##bit); \
	}
	SI(CONNECTED_TIME, connected_time, u32);
	SI(INACTIVE_TIME, inactive_time, u32);
	SI(RX_BYTES, rx_bytes, u64);
	SI(TX_BYTES, tx_bytes, u64);
	SI(RX_BYTES64, rx_bytes, u64);
	SI(TX_BYTES64, tx_bytes, u64);
	SI(SIGNAL, signal, s8);
	SI(SIGNAL_AVG, signal_avg, s8);
	SI(RX_PACKETS, rx_packets, u32);
	SI(TX_PACKETS, tx_packets, u32);
	SI(TX_RETRIES, tx_retries, u32);
	SI(TX_FAILED, tx_failed, u32);
#undef SI
	if (f & BIT(NL80211_STA_INFO_TX_BITRATE)) {
		rate_from_old(&s->txrate, o + OF(station_info, txrate));
		s->filled |= BIT_ULL(NL80211_STA_INFO_TX_BITRATE);
	}
	if (f & BIT(NL80211_STA_INFO_RX_BITRATE)) {
		rate_from_old(&s->rxrate, o + OF(station_info, rxrate));
		s->filled |= BIT_ULL(NL80211_STA_INFO_RX_BITRATE);
	}
	if (f & BIT(NL80211_STA_INFO_STA_FLAGS)) {
		memcpy(&s->sta_flags, o + OF(station_info, sta_flags), sizeof(s->sta_flags));
		s->filled |= BIT_ULL(NL80211_STA_INFO_STA_FLAGS);
	}
	s->generation = O(o, int, OF(station_info, generation));
	s->assoc_req_ies = O(o, const u8 *, OF(station_info, assoc_req_ies));
	s->assoc_req_ies_len = O(o, size_t, OF(station_info, assoc_req_ies_len));
}

static int (*c41_iovar_getbuf)(void *, const char *, const void *, int, void *, int, void *);

void c41_cfg_set_wl_getbuf(int (*getbuf)(void *, const char *, const void *, int, void *, int, void *))
{
	c41_iovar_getbuf = getbuf;
}
EXPORT_SYMBOL(c41_cfg_set_wl_getbuf);

/*
 * The driver's own get_station only reports times for an access point's
 * clients.  The rest is in its "sta_info" record; the layout of the part
 * used here (through the per-antenna RSSI) is the one published in the
 * kernel's brcmfmac driver (struct brcmf_sta_info_le), and later versions
 * of the record only append to it.
 */
struct c41_sta_info {
	__le16 ver, len, cap;
	__le32 flags, idle;
	u8 ea[ETH_ALEN];
	__le32 count;
	u8 rates[16];
	__le32 in, listen_interval_inms;
	__le32 tx_pkts, tx_failures, rx_ucast_pkts, rx_mcast_pkts;
	__le32 tx_rate, rx_rate;		/* kbit/s */
	__le32 rx_decrypt_succeeds, rx_decrypt_failures;
	__le32 tx_tot_pkts, rx_tot_pkts, tx_mcast_pkts;
	__le64 tx_tot_bytes, rx_tot_bytes;
	__le64 tx_ucast_bytes, tx_mcast_bytes, rx_ucast_bytes, rx_mcast_bytes;
	s8 rssi[4], nf[4];
};

static void c41_sta_info_fill(struct net_device *dev, const u8 *mac, struct station_info *s)
{
	struct c41_sta_info *si;
	int i, sig = 0, r;
	u8 *buf;

	if (!c41_iovar_getbuf || !c41_stainfo)
		return;
	buf = kzalloc(2048, GFP_KERNEL);
	if (!buf)
		return;
	r = c41_iovar_getbuf(c41_odev_of(dev), "sta_info", mac, ETH_ALEN, buf, 2048, NULL);
	si = (void *)buf;
	if (r || le16_to_cpu(si->ver) < 4 || le16_to_cpu(si->len) < sizeof(*si) ||
	    !ether_addr_equal(si->ea, mac))
		goto out;
#define SET(bit, member, val) do { \
		s->member = (val); \
		s->filled |= BIT_ULL(NL80211_STA_INFO_##bit); \
	} while (0)
	SET(INACTIVE_TIME, inactive_time, le32_to_cpu(si->idle) * 1000);
	SET(CONNECTED_TIME, connected_time, le32_to_cpu(si->in));
	SET(TX_PACKETS, tx_packets, le32_to_cpu(si->tx_tot_pkts));
	SET(RX_PACKETS, rx_packets, le32_to_cpu(si->rx_tot_pkts));
	SET(TX_BYTES64, tx_bytes, le64_to_cpu(si->tx_tot_bytes));
	SET(RX_BYTES64, rx_bytes, le64_to_cpu(si->rx_tot_bytes));
	SET(TX_FAILED, tx_failed, le32_to_cpu(si->tx_failures));
	for (i = 0; i < 4; i++)
		if (si->rssi[i] < 0 && (!sig || si->rssi[i] > sig))
			sig = si->rssi[i];
	if (sig) {
		SET(SIGNAL, signal, sig);
		SET(SIGNAL_AVG, signal_avg, sig);	/* iwinfo reads this one */
	}
	/* the driver gives rates in kbit/s only: report them as plain rates */
	if (le32_to_cpu(si->tx_rate)) {
		memset(&s->txrate, 0, sizeof(s->txrate));
		SET(TX_BITRATE, txrate.legacy, min_t(u32, le32_to_cpu(si->tx_rate) / 100, U16_MAX));
	}
	if (le32_to_cpu(si->rx_rate)) {
		memset(&s->rxrate, 0, sizeof(s->rxrate));
		SET(RX_BITRATE, rxrate.legacy, min_t(u32, le32_to_cpu(si->rx_rate) / 100, U16_MAX));
	}
#undef SET
out:
	kfree(buf);
}

static int c41_op_get_station(struct wiphy *w, struct wireless_dev *wdev, const u8 *mac,
			      struct station_info *sinfo)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, const u8 *, void *) = OOP(cw, get_station);
	u8 *os;
	int r;

	if (!fn || !wdev->netdev)
		return -EOPNOTSUPP;
	os = kzalloc(OSZ(station_info), GFP_KERNEL);
	if (!os)
		return -ENOMEM;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(wdev->netdev), mac, os);
		OP_LEAVE(cw);
	}
	if (!r) {
		sinfo_from_old(sinfo, os);
		sinfo->assoc_req_ies = NULL;	/* not valid outside the event */
		sinfo->assoc_req_ies_len = 0;
		if (wdev->iftype == NL80211_IFTYPE_AP || wdev->iftype == NL80211_IFTYPE_STATION)
			c41_sta_info_fill(wdev->netdev, mac, sinfo);
	}
	kfree(os);
	return r;
}

/* the driver cannot enumerate stations: keep the list its events describe */
static void c41_sta_track(struct wireless_dev *wdev, const u8 *mac, bool add)
{
	struct c41_wdev *cd = container_of(wdev, struct c41_wdev, wdev);
	unsigned long fl;
	int i;

	spin_lock_irqsave(&c41_wiphys_lock, fl);
	for (i = 0; mac && i < cd->n_stas; i++)
		if (ether_addr_equal(cd->stas[i], mac))
			break;
	if (!mac)
		cd->n_stas = 0;
	else if (add && i == cd->n_stas && i < C41_MAX_STAS)
		ether_addr_copy(cd->stas[cd->n_stas++], mac);
	else if (!add && i < cd->n_stas)
		ether_addr_copy(cd->stas[i], cd->stas[--cd->n_stas]);
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
}

static int c41_op_dump_station(struct wiphy *w, struct wireless_dev *wdev, int idx,
			       u8 *mac, struct station_info *sinfo)
{
	struct c41_wdev *cd = container_of(wdev, struct c41_wdev, wdev);
	unsigned long fl;
	bool ok;

	spin_lock_irqsave(&c41_wiphys_lock, fl);
	ok = idx >= 0 && idx < cd->n_stas;
	if (ok)
		ether_addr_copy(mac, cd->stas[idx]);
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	if (!ok)
		return -ENOENT;
	if (c41_op_get_station(w, wdev, mac, sinfo))
		memset(sinfo, 0, sizeof(*sinfo));	/* just left */
	return 0;
}

static int c41_op_change_bss(struct wiphy *w, struct net_device *dev,
			     struct bss_parameters *params)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, void *) = OOP(cw, change_bss);
	u8 *op;
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	op = kzalloc(OSZ(bss_parameters), GFP_KERNEL);
	if (!op)
		return -ENOMEM;
#define BP(type, f)	O(op, type, OF(bss_parameters, f)) = params->f
	BP(int, use_cts_prot);
	BP(int, use_short_preamble);
	BP(int, use_short_slot_time);
	BP(const u8 *, basic_rates);
	BP(u8, basic_rates_len);
	BP(int, ap_isolate);
	BP(int, ht_opmode);
	BP(s8, p2p_ctwindow);
	BP(s8, p2p_opp_ps);
#undef BP
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), op);
		OP_LEAVE(cw);
	}
	kfree(op);
	return r;
}

/*
 * Scanning from a running access point.  The driver's cfg80211 scan entry
 * refuses that ("not supported"), but its ioctl scan, which the vendor's
 * site survey uses, works with the network up.  So for an interface that
 * is beaconing, start the scan by ioctl, poll for the result list and hand
 * the entries to cfg80211 here.
 */
static bool c41_apscan = true;
module_param_named(apscan, c41_apscan, bool, 0644);
MODULE_PARM_DESC(apscan, "scan from a running access point through the driver's ioctl scan");

static int (*c41_ioctl_get)(void *, unsigned int, void *, unsigned int);

void c41_cfg_set_wl_ioctl_get(int (*fn)(void *, unsigned int, void *, unsigned int))
{
	c41_ioctl_get = fn;
}
EXPORT_SYMBOL(c41_cfg_set_wl_ioctl_get);

#define C41_WLC_SCAN		50
#define C41_WLC_SCAN_RESULTS	51
#define C41_APSCAN_BUF		(128 * 1024)
#define C41_APSCAN_POLL		(HZ / 2)
#define C41_APSCAN_TRIES	30

struct c41_scan_params {			/* as this driver's WLC_SCAN reads it */
	__le32 ssid_len;
	u8 ssid[32];
	u8 bssid[ETH_ALEN];
	s8 bss_type;
	u8 scan_type;
	__le32 nprobes, active_time, passive_time, home_time, channel_num;
	__le32 rsvd[2];			/* the channel list would follow */
} __packed;

struct c41_bss_info {			/* version 109, start of each result */
	__le32 version, length;
	u8 bssid[ETH_ALEN];
	__le16 beacon_period, capability;
	u8 ssid_len, ssid[32];
	u8 pad0;
	__le32 nrates;
	u8 rates[16];
	__le16 chanspec, atim_window;
	u8 dtim_period, pad1;
	__le16 rssi;
	s8 phy_noise;
	u8 n_cap, pad2[2];
	__le32 nbss_cap;
	u8 ctl_ch, pad3[3];
	__le32 reserved32;
	u8 flags, reserved[3];
	u8 basic_mcs[16];
	__le16 ie_offset, pad4;
	__le32 ie_length;
	__le16 snr;
} __packed;

/* take the pending request, optionally only if it belongs to @dev */
static struct cfg80211_scan_request *c41_apscan_take(struct c41_wiphy *cw, struct net_device *dev)
{
	struct cfg80211_scan_request *req;
	unsigned long fl;

	spin_lock_irqsave(&c41_wiphys_lock, fl);
	req = cw->apscan_req;
	if (req && dev && req->wdev->netdev != dev)
		req = NULL;
	if (req)
		cw->apscan_req = NULL;
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	return req;
}

static void c41_apscan_finish(struct c41_wiphy *cw, struct net_device *dev, bool aborted)
{
	struct cfg80211_scan_info info = { .aborted = aborted };
	struct cfg80211_scan_request *req = c41_apscan_take(cw, dev);

	if (req)
		cfg80211_scan_done(req, &info);
}

/* an interface is closing: complete its scan before cfg80211 looks */
void c41_cfg_scan_cancel(struct net_device *dev)
{
	if (dev->ieee80211_ptr && dev->ieee80211_ptr->wiphy)
		c41_apscan_finish(cw_of(dev->ieee80211_ptr->wiphy), dev, true);
}

static int c41_apscan_report(struct c41_wiphy *cw, const u8 *buf, u32 buflen)
{
	u32 count = get_unaligned_le32(buf + 8), off = 12, i;
	int n = 0;

	for (i = 0; i < count && off + sizeof(struct c41_bss_info) <= buflen; i++) {
		const struct c41_bss_info *bi = (const void *)(buf + off);
		u32 len = le32_to_cpu(bi->length), ieo = le16_to_cpu(bi->ie_offset);
		u32 iel = le32_to_cpu(bi->ie_length);
		struct ieee80211_channel *chan;
		struct cfg80211_bss *bss;
		int ch;

		if (len < sizeof(*bi) || len > buflen - off || le32_to_cpu(bi->version) != 109)
			break;
		off += len;
		if (ieo < sizeof(*bi) || ieo > len || iel > len - ieo)
			continue;
		ch = bi->n_cap ? bi->ctl_ch : le16_to_cpu(bi->chanspec) & 0xff;
		chan = ieee80211_get_channel(cw->real, ieee80211_channel_to_frequency(ch,
					ch > 14 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ));
		if (!chan)
			continue;
		bss = cfg80211_inform_bss(cw->real, chan, CFG80211_BSS_FTYPE_UNKNOWN, bi->bssid, 0,
					  le16_to_cpu(bi->capability), le16_to_cpu(bi->beacon_period),
					  (const u8 *)bi + ieo, iel,
					  (s16)le16_to_cpu(bi->rssi) * 100, GFP_KERNEL);
		if (bss) {
			cfg80211_put_bss(cw->real, bss);
			n++;
		}
	}
	return n;
}

static void c41_apscan_work(struct wiphy *w, struct wiphy_work *work)
{
	struct c41_wiphy *cw = cw_of(w);
	struct net_device *dev = NULL;
	unsigned long fl;
	u8 *buf;
	int r;

	spin_lock_irqsave(&c41_wiphys_lock, fl);
	if (cw->apscan_req)
		dev = cw->apscan_req->wdev->netdev;
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	if (!dev)
		return;
	buf = c41_ioctl_get && netif_running(dev) ? kvzalloc(C41_APSCAN_BUF, GFP_KERNEL) : NULL;
	if (!buf) {
		c41_apscan_finish(cw, NULL, true);
		return;
	}
	put_unaligned_le32(C41_APSCAN_BUF, buf);
	{
		OP_ENTER(cw);
		r = c41_ioctl_get(c41_odev_of(dev), C41_WLC_SCAN_RESULTS, buf, C41_APSCAN_BUF);
		OP_LEAVE(cw);
	}
	if (r) {			/* "not ready" while the scan runs */
		kvfree(buf);
		if (++cw->apscan_tries < C41_APSCAN_TRIES)
			wiphy_delayed_work_queue(w, &cw->apscan_work, C41_APSCAN_POLL);
		else
			c41_apscan_finish(cw, NULL, true);
		return;
	}
	c41_apscan_report(cw, buf, min_t(u32, get_unaligned_le32(buf), C41_APSCAN_BUF));
	kvfree(buf);
	c41_apscan_finish(cw, NULL, false);
}

static int c41_apscan_start(struct c41_wiphy *cw, struct cfg80211_scan_request *req)
{
	struct c41_scan_params p = {
		.bss_type = 2,		/* any */
		.nprobes = cpu_to_le32(-1),
		.active_time = cpu_to_le32(-1),
		.passive_time = cpu_to_le32(-1),
		.home_time = cpu_to_le32(-1),
	};
	int r;

	BUILD_BUG_ON(sizeof(p) != 72);
	if (cw->apscan_req)
		return -EBUSY;
	eth_broadcast_addr(p.bssid);
	if (req->n_ssids == 1 && req->ssids[0].ssid_len) {
		p.ssid_len = cpu_to_le32(req->ssids[0].ssid_len);
		memcpy(p.ssid, req->ssids[0].ssid, req->ssids[0].ssid_len);
	}
	{
		OP_ENTER(cw);
		r = c41_ioctl_set(c41_odev_of(req->wdev->netdev), C41_WLC_SCAN, &p, sizeof(p));
		OP_LEAVE(cw);
	}
	if (r)
		return r > 0 ? -EIO : r;
	cw->apscan_tries = 0;
	cw->apscan_req = req;
	wiphy_delayed_work_queue(cw->real, &cw->apscan_work, C41_APSCAN_POLL);
	return 0;
}

/*
 * Channel survey, which hostapd's automatic channel selection ranks the
 * channels by.  The driver has no survey call, but it keeps per-channel
 * statistics from its last scan ("chanim_stats"): noise floor and the share
 * of time, in percent, that the channel was seen busy in various ways.
 */
struct c41_chanim {			/* one record, statistics version 3 */
	__le32 glitch, badplcp;
	u8 cca[9];			/* tx, in-BSS, other BSS, uncategorised, no packet, doze, ... */
	s8 noise;
	__le16 chanspec;
	__le32 timestamp, bphy_glitch, bphy_badplcp;
	u8 idle, pad[3];
} __packed;

static int c41_op_dump_survey(struct wiphy *w, struct net_device *dev, int idx,
			      struct survey_info *info)
{
	struct c41_wiphy *cw = cw_of(w);
	__le32 req[3] = { cpu_to_le32(4096), cpu_to_le32(3), cpu_to_le32(0xff) /* all */ };
	const struct c41_chanim *st;
	u32 count, len, busy;
	u8 *buf;
	int ch, r;

	BUILD_BUG_ON(sizeof(*st) != 36);
	if (!c41_iovar_getbuf)
		return -EOPNOTSUPP;
	buf = kzalloc(4096, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	{
		OP_ENTER(cw);
		r = c41_iovar_getbuf(c41_odev_of(dev), "chanim_stats", req, sizeof(req), buf, 4096, NULL);
		OP_LEAVE(cw);
	}
	len = get_unaligned_le32(buf);
	count = get_unaligned_le32(buf + 8);
	if (r || get_unaligned_le32(buf + 4) != 3 || !count || len > 4096 ||
	    len != 12 + count * sizeof(*st))
		r = r ? r : -EOPNOTSUPP;
	else if (idx >= count)
		r = -ENOENT;
	if (r) {
		kfree(buf);
		return r > 0 ? -EIO : r;
	}
	st = (const void *)(buf + 12 + idx * sizeof(*st));
	ch = le16_to_cpu(st->chanspec) & 0xff;
	if (!(st->cca[0] | st->cca[1] | st->cca[2] | st->cca[3] | st->cca[4])) {
		/*
		 * The scan leaves the channel the radio sat on empty.  Take
		 * the driver's running statistics for the current channel
		 * instead, if this is that channel.
		 */
		u8 *cur = kzalloc(256, GFP_KERNEL);

		req[0] = cpu_to_le32(256);
		req[2] = cpu_to_le32(1);
		if (cur) {
			OP_ENTER(cw);
			r = c41_iovar_getbuf(c41_odev_of(dev), "chanim_stats", req, sizeof(req),
					     cur, 256, NULL);
			OP_LEAVE(cw);
			if (!r && get_unaligned_le32(cur + 4) == 3 && get_unaligned_le32(cur + 8) == 1 &&
			    get_unaligned_le32(cur) == 12 + sizeof(*st) &&
			    (get_unaligned_le16(cur + 12 + offsetof(struct c41_chanim, chanspec)) & 0xff) == ch) {
				memcpy(buf + 12 + idx * sizeof(*st), cur + 12, sizeof(*st));
			}
			kfree(cur);
		}
	}
	memset(info, 0, sizeof(*info));
	info->channel = ieee80211_get_channel(w, ieee80211_channel_to_frequency(ch,
				ch > 14 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ));
	if (info->channel) {
		busy = min(st->cca[0] + st->cca[1] + st->cca[2] + st->cca[3] + st->cca[4], 100);
		info->noise = st->noise;
		info->time = 1000;	/* the driver reports shares, not durations */
		info->time_busy = busy * 10;
		info->time_tx = min_t(u32, st->cca[0], busy) * 10;
		info->filled = SURVEY_INFO_NOISE_DBM | SURVEY_INFO_TIME | SURVEY_INFO_TIME_BUSY |
			       SURVEY_INFO_TIME_TX;
	}
	kfree(buf);
	return 0;	/* an entry without a channel is skipped by nl80211 */
}

static int c41_op_scan(struct wiphy *w, struct cfg80211_scan_request *req)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *) = OOP(cw, scan);
	u8 *o;
	int i, n = 0, r;

	if (c41_apscan && c41_ioctl_get && c41_ioctl_set && req->wdev->netdev &&
	    req->wdev->iftype == NL80211_IFTYPE_AP && req->wdev->links[0].ap.beacon_interval)
		return c41_apscan_start(cw, req);
	if (!fn)
		return -EOPNOTSUPP;
	if (cw->scan_real || cw->apscan_req)
		return -EBUSY;
	c41_sync_chan_flags(cw);
	o = kzalloc(OSZ(cfg80211_scan_request) + req->n_channels * sizeof(void *), GFP_KERNEL);
	if (!o)
		return -ENOMEM;
#define SR(type, f)	O(o, type, OF(cfg80211_scan_request, f))
	SR(void *, ssids) = req->ssids;		/* cfg80211_ssid is unchanged */
	SR(int, n_ssids) = req->n_ssids;
	SR(const u8 *, ie) = req->ie;
	SR(size_t, ie_len) = req->ie_len;
	SR(u32, flags) = req->flags & (NL80211_SCAN_FLAG_LOW_PRIORITY | NL80211_SCAN_FLAG_FLUSH |
				       NL80211_SCAN_FLAG_AP);
	for (i = 0; i < OLD_BANDS; i++)
		O(o, u32, OF(cfg80211_scan_request, rates) + 4 * i) = req->rates[i];
	SR(void *, wdev) = owdev_of(req->wdev);
	eth_broadcast_addr(o + OF(cfg80211_scan_request, mac_addr_mask));
	SR(void *, wiphy) = cw->old;
	SR(unsigned long, scan_start) = jiffies;
	SR(u8, no_cck) = req->no_cck;
	for (i = 0; i < req->n_channels; i++) {
		u8 *oc = ochan_of(cw, req->channels[i]);

		if (oc)
			O(o, void *, OF(cfg80211_scan_request, channels) + n++ * sizeof(void *)) = oc;
	}
	SR(u32, n_channels) = n;
#undef SR
	BUILD_BUG_ON(sizeof(struct cfg80211_ssid) != 33);
	kfree(cw->scan_stale);
	cw->scan_stale = NULL;
	cw->scan_old = o;
	cw->scan_real = req;
	{
		OP_ENTER(cw);
		r = fn(cw->old, o);
		OP_LEAVE(cw);
	}
	if (r && cw->scan_real == req) {
		cw->scan_real = NULL;
		cw->scan_old = NULL;
		kfree(o);
	}
	return r;
}

static int c41_op_set_wiphy_params(struct wiphy *w, int radio_idx, u32 changed)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, u32) = OOP(cw, set_wiphy_params);
	int r;

	if (!fn || !(changed & 0xf))	/* e.g. coverage class: not in the driver */
		return -EOPNOTSUPP;
	OW(cw->old, u32, frag_threshold) = w->frag_threshold;
	OW(cw->old, u32, rts_threshold) = w->rts_threshold;
	OW(cw->old, u8, retry_short) = w->retry_short;
	OW(cw->old, u8, retry_long) = w->retry_long;
	{
		OP_ENTER(cw);
		r = fn(cw->old, changed & 0xf);	/* RETRY_SHORT/LONG, FRAG, RTS */
		OP_LEAVE(cw);
	}
	return r;
}

/*
 * Transmit power.  The driver can only take a power setting while its radio
 * is running (an access point started, or a client connected); before that
 * the call just sits waiting.  OpenWrt sets the power before it starts the
 * access point, so remember the request and apply it once the radio runs.
 */
static bool c41_radio_running(struct c41_wiphy *cw)
{
	struct wireless_dev *wdev;

	list_for_each_entry(wdev, &cw->real->wdev_list, list)
		if (wdev->links[0].ap.beacon_interval || wdev->connected)
			return true;
	return false;
}

static int c41_apply_tx_power(struct c41_wiphy *cw)
{
	int (*fn)(void *, void *, int, int) = OOP(cw, set_tx_power);
	int type = cw->txp_type, mbm = cw->txp_mbm, r;

	if (!fn)
		return -EOPNOTSUPP;
	if (type == NL80211_TX_POWER_AUTOMATIC) {
		/* no such request in the driver: ask for its maximum, which
		 * the regulatory and board limits then cap as usual */
		type = NL80211_TX_POWER_FIXED;
		mbm = 3100;
	}
	{
		OP_ENTER(cw);
		r = fn(cw->old, NULL, type, mbm);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_set_tx_power(struct wiphy *w, struct wireless_dev *wdev, int radio_idx,
			       enum nl80211_tx_power_setting type, int mbm)
{
	struct c41_wiphy *cw = cw_of(w);

	if (!OOP(cw, set_tx_power))
		return -EOPNOTSUPP;
	cw->txp_type = type;
	cw->txp_mbm = mbm;
	cw->txp_set = true;
	if (!c41_radio_running(cw))
		return 0;		/* applied when the radio starts */
	return c41_apply_tx_power(cw);
}

/*
 * What the driver reports as transmit power is the setting it was given:
 * with no limit set that is its ceiling of 31 dBm, far more than the radio
 * sends.  The power it really aims for on the current channel, after the
 * regulatory and board limits, is in "txpwr_target_max": per antenna chain,
 * in quarter dBm.  Layout (little endian, packed): s32 version (0),
 * u16 chanspec, s8 txpwr[4], u8 rf_cores.  Report the smaller of the two.
 */
static bool c41_realtxpwr = true;
module_param_named(realtxpwr, c41_realtxpwr, bool, 0644);

static int c41_txpwr_target_dbm(struct wireless_dev *wdev)
{
	u8 buf[64] = {};
	int i, n, q = 0;

	if (!c41_realtxpwr || !c41_iovar_getbuf || !wdev || !wdev->netdev)
		return -ENODATA;
	if (c41_iovar_getbuf(c41_odev_of(wdev->netdev), "txpwr_target_max", NULL, 0, buf, sizeof(buf), NULL))
		return -ENODATA;
	n = buf[10];
	if (get_unaligned_le32(buf) != 0 || n < 1 || n > 4)
		return -ENODATA;
	for (i = 0; i < n; i++)
		q = max(q, (int)(s8)buf[6 + i]);
	if (q <= 0)
		return -ENODATA;
	return q / 4;
}

static int c41_op_get_tx_power(struct wiphy *w, struct wireless_dev *wdev, int radio_idx,
			       unsigned int link_id, int *dbm)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, int *) = OOP(cw, get_tx_power);
	int r, t;

	if (!fn)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, owdev_of(wdev), dbm);
		OP_LEAVE(cw);
	}
	if (!r && c41_radio_running(cw)) {
		t = c41_txpwr_target_dbm(wdev);
		if (t > 0 && t < *dbm)
			*dbm = t;
	}
	return r;
}

static int c41_op_remain_on_channel(struct wiphy *w, struct wireless_dev *wdev,
				    struct ieee80211_channel *chan, unsigned int duration,
				    u64 *cookie, const u8 *rx_addr)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, void *, unsigned int, u64 *) = OOP(cw, remain_on_channel);
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, owdev_of(wdev), ochan_of(cw, chan), duration, cookie);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_cancel_remain_on_channel(struct wiphy *w, struct wireless_dev *wdev,
					   u64 cookie)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, u64) = OOP(cw, cancel_remain_on_channel);
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, owdev_of(wdev), cookie);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_mgmt_tx(struct wiphy *w, struct wireless_dev *wdev,
			  struct cfg80211_mgmt_tx_params *p, u64 *cookie)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, void *, u64 *) = OOP(cw, mgmt_tx);
	u8 op[C41_SIZEOF_cfg80211_mgmt_tx_params] = {};
	int r;

	if (!fn)
		return -EOPNOTSUPP;
#define TP(type, f)	O(op, type, OF(cfg80211_mgmt_tx_params, f))
	TP(void *, chan) = ochan_of(cw, p->chan);
	TP(u8, offchan) = p->offchan;
	TP(unsigned int, wait) = p->wait;
	TP(const u8 *, buf) = p->buf;
	TP(size_t, len) = p->len;
	TP(u8, no_cck) = p->no_cck;
	TP(u8, dont_wait_for_ack) = p->dont_wait_for_ack;
	TP(int, n_csa_offsets) = p->n_csa_offsets;
	TP(const u16 *, csa_offsets) = p->csa_offsets;
#undef TP
	{
		OP_ENTER(cw);
		r = fn(cw->old, owdev_of(wdev), op, cookie);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_mgmt_tx_cancel_wait(struct wiphy *w, struct wireless_dev *wdev, u64 cookie)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, u64) = OOP(cw, mgmt_tx_cancel_wait);
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, owdev_of(wdev), cookie);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_set_power_mgmt(struct wiphy *w, struct net_device *dev, bool enabled,
				 int timeout)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, bool, int) = OOP(cw, set_power_mgmt);
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), enabled, timeout);
		OP_LEAVE(cw);
	}
	return r;
}

static void c41_op_update_mgmt_frame_registrations(struct wiphy *w, struct wireless_dev *wdev,
						   struct mgmt_frame_regs *upd)
{
	struct c41_wiphy *cw = cw_of(w);
	struct c41_wdev *cd = container_of(wdev, struct c41_wdev, wdev);
	void (*fn)(void *, void *, u16, bool) = OOP(cw, mgmt_frame_register);
	u32 diff = cd->stypes ^ upd->interface_stypes;
	int st;

	cd->stypes = upd->interface_stypes;
	if (!fn || !cd->old)
		return;
	for (st = 0; st < 16; st++)
		if (diff & BIT(st)) {
			OP_ENTER(cw);
			fn(cw->old, cd->old, IEEE80211_FTYPE_MGMT | (st << 4),
			   !!(upd->interface_stypes & BIT(st)));
			OP_LEAVE(cw);
		}
}

/*
 * As a client the driver picks the channel itself; ask it.  The "chanspec"
 * value is the 802.11ac-era encoding also used by brcmfmac: centre channel
 * in the low byte, sideband in 0x0700, width in 0x3800, band in 0xc000.
 */
static int c41_client_chandef(struct wiphy *w, struct wireless_dev *wdev,
			      struct cfg80211_chan_def *chandef)
{
	struct c41_wdev *cd = container_of(wdev, struct c41_wdev, wdev);
	enum nl80211_band band;
	u32 cs, sb, cf, ctl;
	u8 buf[64] = {};

	if (!cd->n_stas || !c41_iovar_getbuf || !wdev->netdev)
		return -ENODATA;
	if (c41_iovar_getbuf(c41_odev_of(wdev->netdev), "chanspec", NULL, 0, buf, sizeof(buf), NULL))
		return -ENODATA;
	cs = get_unaligned_le32(buf);
	band = (cs & 0xc000) == 0xc000 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	cf = ieee80211_channel_to_frequency(cs & 0xff, band);
	sb = (cs & 0x0700) >> 8;
	memset(chandef, 0, sizeof(*chandef));
	switch (cs & 0x3800) {
	case 0x1800: chandef->width = NL80211_CHAN_WIDTH_40; ctl = cf - 10 + 20 * (sb & 1); break;
	case 0x2000: chandef->width = NL80211_CHAN_WIDTH_80; ctl = cf - 30 + 20 * (sb & 3); break;
	case 0x2800: chandef->width = NL80211_CHAN_WIDTH_160; ctl = cf - 70 + 20 * sb; break;
	default: chandef->width = NL80211_CHAN_WIDTH_20; ctl = cf; break;
	}
	chandef->chan = ieee80211_get_channel(w, ctl);
	chandef->center_freq1 = cf;
	if (!cf || !chandef->chan || !cfg80211_chandef_valid(chandef))
		return -ENODATA;
	return 0;
}

static int c41_op_get_channel(struct wiphy *w, struct wireless_dev *wdev, unsigned int link_id,
			      struct cfg80211_chan_def *chandef)
{
	struct c41_wdev *cd = container_of(wdev, struct c41_wdev, wdev);

	if (wdev->iftype == NL80211_IFTYPE_STATION)
		return c41_client_chandef(w, wdev, chandef);
	if (!cd->have_chandef)
		return -ENODATA;
	*chandef = cd->chandef;
	return 0;
}

static int c41_op_set_ap_chanwidth(struct wiphy *w, struct net_device *dev,
				   unsigned int link_id, struct cfg80211_chan_def *chandef)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, void *) = OOP(cw, set_ap_chanwidth);
	u8 od[C41_SIZEOF_cfg80211_chan_def];
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	chandef_to_old(cw, od, chandef);
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), od);
		OP_LEAVE(cw);
	}
	return r;
}

/*
 * WPA3 on an access point.  hostapd runs the SAE exchange and reports the
 * result here straight away.  The driver however wants that answer later:
 * its "scb_assoc" command is for client mode only.  As an access point it
 * hands the station's association request up (c41_cfg80211_rx_mgmt) and
 * waits for an association response frame to come back through mgmt_tx,
 * which it turns into its "associate this station" command.  hostapd does
 * not listen for association requests in this mode, so remember which
 * stations it has authenticated and answer the request for it.
 */
static int c41_external_auth_call(struct c41_wiphy *cw, struct net_device *dev,
				  u32 action, const u8 *bssid, const u8 *ssid, u8 ssid_len,
				  u32 kms, u16 status)
{
	int (*fn)(void *, void *, void *) = OOP(cw, external_auth);
	u8 op[C41_SIZEOF_cfg80211_external_auth_params] = {};
	int r;

	if (!fn)
		return -EOPNOTSUPP;
	O(op, u32, OF(cfg80211_external_auth_params, action)) = action;
	memcpy(op + OF(cfg80211_external_auth_params, bssid), bssid, ETH_ALEN);
	memcpy(op + OF(cfg80211_external_auth_params, ssid__ssid), ssid,
	       min_t(u8, ssid_len, IEEE80211_MAX_SSID_LEN));
	O(op, u8, OF(cfg80211_external_auth_params, ssid__ssid_len)) = ssid_len;
	O(op, u32, OF(cfg80211_external_auth_params, key_mgmt_suite)) = kms;
	O(op, u16, OF(cfg80211_external_auth_params, status)) = status;
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), op);
		OP_LEAVE(cw);
	}
	return r;
}

static int c41_op_external_auth(struct wiphy *w, struct net_device *dev,
				struct cfg80211_external_auth_params *p)
{
	struct wireless_dev *wdev = dev->ieee80211_ptr;

	if (c41_splitassoc && wdev->iftype == NL80211_IFTYPE_AP) {
		struct c41_wdev *cd = container_of(wdev, struct c41_wdev, wdev);
		unsigned long fl;
		int i, at = 0;

		spin_lock_irqsave(&c41_wiphys_lock, fl);
		for (i = 0; i < C41_SAE_OK; i++) {
			if (ether_addr_equal(cd->sae_ok[i], p->bssid)) {
				at = i;
				break;
			}
			if (time_before(cd->sae_ok_at[i], cd->sae_ok_at[at]))
				at = i;
		}
		if (p->status) {
			if (i < C41_SAE_OK)
				eth_zero_addr(cd->sae_ok[at]);
		} else {
			ether_addr_copy(cd->sae_ok[at], p->bssid);
			cd->sae_ok_at[at] = jiffies;
		}
		spin_unlock_irqrestore(&c41_wiphys_lock, fl);
		return 0;
	}
	return c41_external_auth_call(cw_of(w), dev, p->action, p->bssid, p->ssid.ssid,
				      p->ssid.ssid_len, p->key_mgmt_suite, p->status);
}

static void c41_assoc_work(struct work_struct *work)
{
	struct c41_wdev *cd = container_of(work, struct c41_wdev, assoc_work);
	struct wiphy *w = cd->wdev.wiphy;
	struct cfg80211_mgmt_tx_params tp = {};
	struct ieee80211_mgmt *m;
	u8 frame[30] = {};
	unsigned long fl;
	u64 cookie = 0;
	int r = -ENODEV;

	/* a bare (re)association response: the driver builds the real one */
	m = (void *)frame;
	spin_lock_irqsave(&c41_wiphys_lock, fl);
	ether_addr_copy(m->da, cd->assoc_mac);
	m->frame_control = cpu_to_le16(IEEE80211_FTYPE_MGMT | (cd->assoc_reassoc ?
				       IEEE80211_STYPE_REASSOC_RESP : IEEE80211_STYPE_ASSOC_RESP));
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	wiphy_lock(w);
	if (cd->wdev.netdev && cd->wdev.iftype == NL80211_IFTYPE_AP && cd->have_chandef) {
		ether_addr_copy(m->sa, cd->wdev.netdev->dev_addr);
		ether_addr_copy(m->bssid, cd->wdev.netdev->dev_addr);
		m->u.assoc_resp.capab_info = cpu_to_le16(WLAN_CAPABILITY_ESS | WLAN_CAPABILITY_PRIVACY);
		m->u.assoc_resp.status_code = cpu_to_le16(WLAN_STATUS_SUCCESS);
		tp.chan = cd->chandef.chan;
		tp.buf = frame;
		tp.len = sizeof(frame);
		r = c41_op_mgmt_tx(w, &cd->wdev, &tp, &cookie);
	}
	wiphy_unlock(w);
	if (r)
		pr_warn("c41shim: %s: association answer refused by the driver (%d)\n",
			cd->wdev.netdev ? cd->wdev.netdev->name : "?", r);
}

/* an association request the driver passed up: answer if hostapd agreed */
static void c41_assoc_req_seen(struct wireless_dev *wdev, const u8 *sa, bool reassoc)
{
	struct c41_wdev *cd = container_of(wdev, struct c41_wdev, wdev);
	unsigned long fl;
	bool ok = false;
	int i;

	spin_lock_irqsave(&c41_wiphys_lock, fl);
	for (i = 0; i < C41_SAE_OK; i++)
		if (ether_addr_equal(cd->sae_ok[i], sa) &&
		    time_before(jiffies, cd->sae_ok_at[i] + 10 * HZ)) {
			eth_zero_addr(cd->sae_ok[i]);
			ether_addr_copy(cd->assoc_mac, sa);
			cd->assoc_reassoc = reassoc;
			ok = true;
		}
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	if (ok)
		schedule_work(&cd->assoc_work);
}

/*
 * Station-mode connection is not bridged.  The operations exist because
 * hostapd refuses a driver that advertises neither connect nor
 * authenticate/associate, even when it is only used as an access point.
 */
/* Client (station) mode: the driver does the association itself. */
static int c41_op_connect(struct wiphy *w, struct net_device *dev,
			  struct cfg80211_connect_params *sme)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, void *) = OOP(cw, connect);
	u8 *o;
	int i, n, r;

#define CP(f)	OF(cfg80211_connect_params, f)
	if (!fn)
		return -EOPNOTSUPP;
	if (sme->auth_type > NL80211_AUTHTYPE_SAE && sme->auth_type != NL80211_AUTHTYPE_AUTOMATIC)
		return -EOPNOTSUPP;
	o = kzalloc(OSZ(cfg80211_connect_params), GFP_KERNEL);
	if (!o)
		return -ENOMEM;
	c41_sync_iftype(w, dev);
	c41_retry_country(cw);
	{
		OP_ENTER(cw);
		c41_fix_sta_role(dev, true, "before connecting");
		OP_LEAVE(cw);
	}
	O(o, void *, CP(channel)) = sme->channel ? ochan_of(cw, sme->channel) : NULL;
	O(o, void *, CP(channel_hint)) = sme->channel_hint ? ochan_of(cw, sme->channel_hint) : NULL;
	O(o, const u8 *, CP(bssid)) = sme->bssid;
	O(o, const u8 *, CP(bssid_hint)) = sme->bssid_hint;
	O(o, const u8 *, CP(ssid)) = sme->ssid;
	O(o, u32, CP(ssid_len)) = sme->ssid_len;
	/* the old kernel's "automatic" follows its five real types */
	O(o, u32, CP(auth_type)) = sme->auth_type == NL80211_AUTHTYPE_AUTOMATIC ? 5 : sme->auth_type;
	O(o, const u8 *, CP(ie)) = sme->ie;
	O(o, u32, CP(ie_len)) = sme->ie_len;
	O(o, u8, CP(privacy)) = sme->privacy;
	O(o, u32, CP(mfp)) = sme->mfp == NL80211_MFP_REQUIRED;
	/*
	 * The driver only knows versions 1 and 2 and treats anything else as
	 * "no WPA"; it picks WPA3 from the SAE key management suite once
	 * version 2 is set.  wpa_supplicant sends version 3 alone for SAE.
	 */
	O(o, u32, CP(crypto__wpa_versions)) = (sme->crypto.wpa_versions & 3) |
		(sme->crypto.wpa_versions & NL80211_WPA_VERSION_3 ? NL80211_WPA_VERSION_2 : 0);
	O(o, u32, CP(crypto__cipher_group)) = sme->crypto.cipher_group;
	n = min_t(int, sme->crypto.n_ciphers_pairwise, 5);
	O(o, s32, CP(crypto__n_ciphers_pairwise)) = n;
	for (i = 0; i < n; i++)
		O(o, u32, CP(crypto__ciphers_pairwise) + 4 * i) = sme->crypto.ciphers_pairwise[i];
	n = min_t(int, sme->crypto.n_akm_suites, 2);
	O(o, s32, CP(crypto__n_akm_suites)) = n;
	for (i = 0; i < n; i++)
		O(o, u32, CP(crypto__akm_suites) + 4 * i) = sme->crypto.akm_suites[i];
	O(o, u8, CP(crypto__control_port)) = sme->crypto.control_port;
	O(o, __be16, CP(crypto__control_port_ethertype)) = sme->crypto.control_port_ethertype;
	O(o, u8, CP(crypto__control_port_no_encrypt)) = sme->crypto.control_port_no_encrypt;
	O(o, const u8 *, CP(key)) = sme->key;
	O(o, u8, CP(key_len)) = sme->key_len;
	O(o, u8, CP(key_idx)) = sme->key_idx;
	O(o, s32, CP(bg_scan_period)) = sme->bg_scan_period;
#undef CP
	{
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), o);
		OP_LEAVE(cw);
	}
	kfree(o);
	return r;
}

static int c41_op_disconnect(struct wiphy *w, struct net_device *dev, u16 reason_code)
{
	struct c41_wiphy *cw = cw_of(w);
	int (*fn)(void *, void *, u16) = OOP(cw, disconnect);
	int r = 0;

	if (fn && dev->ieee80211_ptr->iftype == NL80211_IFTYPE_STATION) {
		OP_ENTER(cw);
		r = fn(cw->old, c41_odev_of(dev), reason_code);
		OP_LEAVE(cw);
	}
	return r;
}

static const struct cfg80211_ops c41_cfg_ops = {
	.connect		= c41_op_connect,
	.disconnect		= c41_op_disconnect,
	.add_virtual_intf	= c41_op_add_virtual_intf,
	.del_virtual_intf	= c41_op_del_virtual_intf,
	.change_virtual_intf	= c41_op_change_virtual_intf,
	.add_key		= c41_op_add_key,
	.get_key		= c41_op_get_key,
	.del_key		= c41_op_del_key,
	.set_default_key	= c41_op_set_default_key,
	.set_default_mgmt_key	= c41_op_set_default_mgmt_key,
	.start_ap		= c41_op_start_ap,
	.change_beacon		= c41_op_change_beacon,
	.stop_ap		= c41_op_stop_ap,
	.del_station		= c41_op_del_station,
	.change_station		= c41_op_change_station,
	.get_station		= c41_op_get_station,
	.dump_station		= c41_op_dump_station,
	.change_bss		= c41_op_change_bss,
	.scan			= c41_op_scan,
	.dump_survey		= c41_op_dump_survey,
	.set_wiphy_params	= c41_op_set_wiphy_params,
	.set_tx_power		= c41_op_set_tx_power,
	.get_tx_power		= c41_op_get_tx_power,
	.remain_on_channel	= c41_op_remain_on_channel,
	.cancel_remain_on_channel = c41_op_cancel_remain_on_channel,
	.mgmt_tx		= c41_op_mgmt_tx,
	.mgmt_tx_cancel_wait	= c41_op_mgmt_tx_cancel_wait,
	.set_power_mgmt		= c41_op_set_power_mgmt,
	.update_mgmt_frame_registrations = c41_op_update_mgmt_frame_registrations,
	.get_channel		= c41_op_get_channel,
	.set_ap_chanwidth	= c41_op_set_ap_chanwidth,
	.external_auth		= c41_op_external_auth,
};

/* ------------------------------------------------- wiphy life cycle */

static void c41_regd_work(struct work_struct *work);

void *c41_wiphy_new_nm(const void *ops, int sizeof_priv, const char *name)
{
	struct c41_wiphy *cw;
	struct wiphy *w;
	unsigned long fl;
	u8 *old;

	old = kzalloc(ALIGN(OSZ(wiphy), 32) + sizeof_priv, GFP_KERNEL);
	if (!old)
		return NULL;
	w = wiphy_new_nm(&c41_cfg_ops, sizeof(*cw), name);
	if (!w) {
		kfree(old);
		return NULL;
	}
	cw = wiphy_priv(w);
	cw->real = w;
	cw->old = old;
	cw->oops = ops;
	INIT_WORK(&cw->regd_work, c41_regd_work);
	wiphy_delayed_work_init(&cw->apscan_work, c41_apscan_work);
	/* the defaults the old wiphy_new() would have set */
	OW(old, u8, retry_short) = 7;
	OW(old, u8, retry_long) = 4;
	OW(old, u32, frag_threshold) = (u32)-1;
	OW(old, u32, rts_threshold) = (u32)-1;
	OW(old, u8, coverage_class) = 0;
	OW(old, u16, max_num_csa_counters) = 1;
	spin_lock_irqsave(&c41_wiphys_lock, fl);
	list_add_tail(&cw->list, &c41_wiphys);
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	return old;
}
C41_EXPORT(wiphy_new_nm);

static void c41_free_bands(struct wiphy *w)
{
	int b;

	for (b = 0; b < NUM_NL80211_BANDS; b++) {
		struct ieee80211_supported_band *sb = w->bands[b];

		if (!sb)
			continue;
		kfree(sb->channels);
		kfree(sb->bitrates);
		kfree(sb);
		w->bands[b] = NULL;
	}
}

static void c41_free_combs(struct c41_wiphy *cw)
{
	int i;

	for (i = 0; cw->combs && i < cw->n_combs; i++)
		kfree(cw->combs[i].limits);
	kfree(cw->combs);
	cw->combs = NULL;
	cw->real->iface_combinations = NULL;
	cw->real->n_iface_combinations = 0;
}

void c41_wiphy_free(void *old)
{
	struct c41_wiphy *cw = cw_of_old(old);
	unsigned long fl;

	if (!cw) {
		kfree(old);
		return;
	}
	spin_lock_irqsave(&c41_wiphys_lock, fl);
	list_del(&cw->list);
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	c41_free_bands(cw->real);
	c41_free_combs(cw);
	kfree(cw->scan_old);
	kfree(cw->scan_stale);
	wiphy_free(cw->real);
	kfree(old);
}
C41_EXPORT(wiphy_free);

static int c41_build_band(struct c41_wiphy *cw, int b)
{
	u8 *osb = O(cw->old, u8 *, OF(wiphy, bands) + b * sizeof(void *));
	struct ieee80211_supported_band *sb;
	u8 *och, *ort;
	int i, nch, nrt;

	if (!osb)
		return 0;
	nch = O(osb, int, OF(ieee80211_supported_band, n_channels));
	nrt = O(osb, int, OF(ieee80211_supported_band, n_bitrates));
	och = O(osb, u8 *, OF(ieee80211_supported_band, channels));
	ort = O(osb, u8 *, OF(ieee80211_supported_band, bitrates));
	if (nch <= 0 || nrt <= 0 || !och || !ort)
		return 0;
	sb = kzalloc(sizeof(*sb), GFP_KERNEL);
	if (!sb)
		return -ENOMEM;
	sb->channels = kcalloc(nch, sizeof(*sb->channels), GFP_KERNEL);
	sb->bitrates = kcalloc(nrt, sizeof(*sb->bitrates), GFP_KERNEL);
	if (!sb->channels || !sb->bitrates) {
		kfree(sb->channels);
		kfree(sb->bitrates);
		kfree(sb);
		return -ENOMEM;
	}
	sb->band = b;
	sb->n_channels = nch;
	sb->n_bitrates = nrt;
	for (i = 0; i < nch; i++) {
		u8 *oc = och + i * OSZ(ieee80211_channel);
		struct ieee80211_channel *c = &sb->channels[i];

		c->band = b;
		c->center_freq = O(oc, u16, OF(ieee80211_channel, center_freq));
		c->hw_value = O(oc, u16, OF(ieee80211_channel, hw_value));
		c->flags = O(oc, u32, OF(ieee80211_channel, flags)) & OLD_CHAN_FLAGS;
		if (c41_dfsoffload && (c->flags & IEEE80211_CHAN_RADAR))
			c->flags &= ~IEEE80211_CHAN_NO_IR;
		c->max_antenna_gain = O(oc, int, OF(ieee80211_channel, max_antenna_gain));
		c->max_power = O(oc, int, OF(ieee80211_channel, max_power));
		c->max_reg_power = O(oc, int, OF(ieee80211_channel, max_reg_power));
	}
	for (i = 0; i < nrt; i++) {
		u8 *or = ort + i * OSZ(ieee80211_rate);

		sb->bitrates[i].flags = O(or, u32, OF(ieee80211_rate, flags));
		sb->bitrates[i].bitrate = O(or, u16, OF(ieee80211_rate, bitrate));
		sb->bitrates[i].hw_value = O(or, u16, OF(ieee80211_rate, hw_value));
		sb->bitrates[i].hw_value_short = O(or, u16, OF(ieee80211_rate, hw_value_short));
	}
	BUILD_BUG_ON(sizeof(sb->ht_cap) != OSZ(ieee80211_sta_ht_cap));
	BUILD_BUG_ON(sizeof(sb->vht_cap) != OSZ(ieee80211_sta_vht_cap));
	memcpy(&sb->ht_cap, osb + OF(ieee80211_supported_band, ht_cap), sizeof(sb->ht_cap));
	memcpy(&sb->vht_cap, osb + OF(ieee80211_supported_band, vht_cap), sizeof(sb->vht_cap));
	c41_fix_ht_cap(cw->real, sb);
	cw->real->bands[b] = sb;
	return 0;
}

/* old WIPHY_FLAG_* (4.1) -> current */
static u32 c41_wiphy_flags(u32 o)
{
	static const struct { u32 o, n; } map[] = {
		{ BIT(3), WIPHY_FLAG_NETNS_OK },
		{ BIT(4), WIPHY_FLAG_PS_ON_BY_DEFAULT },
		{ BIT(5), WIPHY_FLAG_4ADDR_AP },
		{ BIT(6), WIPHY_FLAG_4ADDR_STATION },
		{ BIT(14), WIPHY_FLAG_AP_UAPSD },
		{ BIT(17), WIPHY_FLAG_HAVE_AP_SME },
		{ BIT(18), WIPHY_FLAG_REPORTS_OBSS },
		{ BIT(19), WIPHY_FLAG_AP_PROBE_RESP_OFFLOAD },
		{ BIT(20), WIPHY_FLAG_OFFCHAN_TX },
		{ BIT(21), WIPHY_FLAG_HAS_REMAIN_ON_CHANNEL },
	};
	u32 n = 0;
	int i;

	for (i = 0; i < ARRAY_SIZE(map); i++)
		if (o & map[i].o)
			n |= map[i].n;
	return n;
}

static struct ieee80211_regdomain *c41_regd_from_old(const u8 *o)
{
	u32 i, n = O(o, u32, OF(ieee80211_regdomain, n_reg_rules));
	struct ieee80211_regdomain *rd;

	if (n > 64)
		return NULL;
	rd = kzalloc(struct_size(rd, reg_rules, n), GFP_KERNEL);
	if (!rd)
		return NULL;
	rd->n_reg_rules = n;
	memcpy(rd->alpha2, o + OF(ieee80211_regdomain, alpha2), 2);
	rd->dfs_region = O(o, u32, OF(ieee80211_regdomain, dfs_region));
	for (i = 0; i < n; i++) {
		const u8 *or = o + OF(ieee80211_regdomain, reg_rules) + i * OSZ(ieee80211_reg_rule);
		struct ieee80211_reg_rule *r = &rd->reg_rules[i];

#define RR(f)	O(or, u32, OF(ieee80211_reg_rule, f))
		r->freq_range.start_freq_khz = RR(freq_range__start_freq_khz);
		r->freq_range.end_freq_khz = RR(freq_range__end_freq_khz);
		r->freq_range.max_bandwidth_khz = RR(freq_range__max_bandwidth_khz);
		r->power_rule.max_antenna_gain = RR(power_rule__max_antenna_gain);
		r->power_rule.max_eirp = RR(power_rule__max_eirp);
		r->flags = RR(flags) & 0x1fff;
		r->dfs_cac_ms = RR(dfs_cac_ms);
#undef RR
	}
	return rd;
}

static int c41_wiphy_register_real(struct c41_wiphy *cw);

/*
 * With the driver's band-update routine available the real registration
 * waits for the radio's first interface: only then can the driver say
 * which band the radio has, and a registered wiphy cannot lose a band.
 */
int c41_wiphy_register(void *old)
{
	struct c41_wiphy *cw = cw_of_old(old);

	if (!cw)
		return -ENODEV;
	if (c41_band_update && c41_earlyband) {
		cw->deferred = true;
		return 0;
	}
	return c41_wiphy_register_real(cw);
}

static int c41_wiphy_register_real(struct c41_wiphy *cw)
{
	void *old = cw->old;
	struct wiphy *w;
	struct device *parent;
	const u8 *ost, *ocomb;
	int b, i, n, r;

	if (!cw)
		return -ENODEV;
	w = cw->real;

	parent = OW(old, void *, dev__parent) ? c41_real_device(OW(old, void *, dev__parent)) : NULL;
	if (parent)
		set_wiphy_dev(w, parent);
	memcpy(w->perm_addr, old + OF(wiphy, perm_addr), ETH_ALEN);
	memcpy(w->addr_mask, old + OF(wiphy, addr_mask), ETH_ALEN);
	/* access point and station (for scanning); the rest is not bridged */
	w->interface_modes = OW(old, u16, interface_modes) &
		(BIT(NL80211_IFTYPE_AP) | BIT(NL80211_IFTYPE_STATION));
	w->flags |= c41_wiphy_flags(OW(old, u32, flags));
	w->regulatory_flags = OW(old, u32, regulatory_flags) & 0x3f;
	w->reg_notifier = c41_reg_notifier;
	w->features = OW(old, u32, features) &
		(NL80211_FEATURE_SK_TX_STATUS | NL80211_FEATURE_INACTIVITY_TIMER |
		 NL80211_FEATURE_SAE | NL80211_FEATURE_LOW_PRIORITY_SCAN |
		 NL80211_FEATURE_SCAN_FLUSH | NL80211_FEATURE_AP_SCAN);
	w->ap_sme_capa = OW(old, u32, ap_sme_capa);
	w->signal_type = OW(old, u32, signal_type);
	w->max_scan_ssids = OW(old, u8, max_scan_ssids);
	w->max_scan_ie_len = OW(old, u16, max_scan_ie_len);
	w->n_cipher_suites = OW(old, int, n_cipher_suites);
	w->cipher_suites = OW(old, const u32 *, cipher_suites);
	w->max_remain_on_channel_duration = OW(old, u16, max_remain_on_channel_duration);
	w->max_num_pmkids = OW(old, u8, max_num_pmkids);
	w->available_antennas_tx = OW(old, u32, available_antennas_tx);
	w->available_antennas_rx = OW(old, u32, available_antennas_rx);
	w->probe_resp_offload = OW(old, u32, probe_resp_offload);
	w->extended_capabilities = OW(old, const u8 *, extended_capabilities);
	w->extended_capabilities_mask = OW(old, const u8 *, extended_capabilities_mask);
	w->extended_capabilities_len = OW(old, u8, extended_capabilities_len);
	w->max_ap_assoc_sta = OW(old, u16, max_ap_assoc_sta);

	ost = OW(old, const u8 *, mgmt_stypes);
	if (ost) {
		for (i = 0; i < OLD_IFTYPES && i < NUM_NL80211_IFTYPES; i++) {
			cw->stypes[i].tx = O(ost, u16, i * OSZ(ieee80211_txrx_stypes) +
					     OF(ieee80211_txrx_stypes, tx));
			cw->stypes[i].rx = O(ost, u16, i * OSZ(ieee80211_txrx_stypes) +
					     OF(ieee80211_txrx_stypes, rx));
		}
		w->mgmt_stypes = cw->stypes;
	}

	/* interface combinations: keep the limits that only involve bridged types */
	n = OW(old, int, n_iface_combinations);
	ocomb = OW(old, const u8 *, iface_combinations);
	BUILD_BUG_ON(sizeof(struct ieee80211_iface_limit) != OSZ(ieee80211_iface_limit));
	if (n > 0 && n < 8 && ocomb) {
		cw->combs = kcalloc(n, sizeof(*cw->combs), GFP_KERNEL);
		if (!cw->combs)
			return -ENOMEM;
		cw->n_combs = n;
		for (i = 0; i < n; i++) {
			const u8 *oc = ocomb + i * OSZ(ieee80211_iface_combination);

#define IC(type, f)	O(oc, type, OF(ieee80211_iface_combination, f))
			{
				/* a combination may only name advertised types */
				const struct ieee80211_iface_limit *ol = IC(void *, limits);
				struct ieee80211_iface_limit *nl;
				int j, k = 0, nlim = IC(u8, n_limits);

				nl = kcalloc(nlim ?: 1, sizeof(*nl), GFP_KERNEL);
				if (!nl)
					return -ENOMEM;
				for (j = 0; ol && j < nlim; j++) {
					u16 t = ol[j].types & w->interface_modes;

					if (!t)
						continue;
					nl[k].max = ol[j].max;
					nl[k++].types = t;
				}
				cw->combs[i].limits = nl;
				cw->combs[i].n_limits = k;
			}
			cw->combs[i].num_different_channels = IC(u32, num_different_channels);
			cw->combs[i].max_interfaces = IC(u16, max_interfaces);
			cw->combs[i].beacon_int_infra_match = IC(u8, beacon_int_infra_match);
			/*
			 * Radar detection is not bridged by default (see dfsoffload
			 * for the experimental path), so do not claim it:
			 * hostapd then leaves the radar channels alone, also when
			 * it picks a channel itself, instead of failing to start.
			 * Client mode can still follow an access point onto them.
			 */
			if (c41_claimdfs || c41_dfsoffload) {
				cw->combs[i].radar_detect_widths = IC(u8, radar_detect_widths);
				cw->combs[i].radar_detect_regions = IC(u8, radar_detect_regions);
			}
			if (c41_dfsoffload && !cw->combs[i].radar_detect_widths)
				cw->combs[i].radar_detect_widths =
					BIT(NL80211_CHAN_WIDTH_20_NOHT) | BIT(NL80211_CHAN_WIDTH_20) |
					BIT(NL80211_CHAN_WIDTH_40) | BIT(NL80211_CHAN_WIDTH_80);
#undef IC
		}
		w->iface_combinations = cw->combs;
		w->n_iface_combinations = n;
	}
	/* the driver runs the channel availability check and radar detection
	 * itself; hostapd then starts the access point and waits for our events */
	if (c41_dfsoffload)
		wiphy_ext_feature_set(w, NL80211_EXT_FEATURE_DFS_OFFLOAD);

	for (b = 0; b < OLD_BANDS && b < NUM_NL80211_BANDS; b++) {
		if (b == NL80211_BAND_60GHZ)
			continue;
		r = c41_build_band(cw, b);
		if (r)
			goto fail;
	}
	c41_sync_chan_flags(cw);
	if (cw->old_regd && (w->regulatory_flags & REGULATORY_CUSTOM_REG)) {
		struct ieee80211_regdomain *rd = c41_regd_from_old(cw->old_regd);

		if (rd) {
			wiphy_apply_custom_regulatory(w, rd);
			kfree(rd);
			c41_sync_chan_flags(cw);
		}
	}

	r = wiphy_register(w);
	if (r && w->iface_combinations) {
		/* the current rules for combinations are stricter; go without */
		pr_warn("c41shim: wiphy_register %d with the driver's interface combinations; retrying without\n", r);
		c41_free_combs(cw);
		r = wiphy_register(w);
	}
	if (r)
		goto fail;
	cw->registered = true;
	OW(old, u8, registered) = 1;
	if (c41_debug)
		pr_info("c41shim: %s registered: modes %04x flags %08x, 2.4 GHz %d ch, 5 GHz %d ch\n",
			wiphy_name(w), w->interface_modes, w->flags,
			w->bands[0] ? w->bands[0]->n_channels : 0,
			w->bands[1] ? w->bands[1]->n_channels : 0);
	return 0;
fail:
	pr_warn("c41shim: wiphy registration failed (%d)\n", r);
	c41_free_bands(w);
	return r;
}
C41_EXPORT(wiphy_register);

void c41_wiphy_unregister(void *old)
{
	struct c41_wiphy *cw = cw_of_old(old);

	if (cw && cw->registered) {
		cw->registered = false;
		cancel_work_sync(&cw->regd_work);
		kfree(cw->regd_pending);
		cw->regd_pending = NULL;
		c41_apscan_finish(cw, NULL, true);
		wiphy_lock(cw->real);
		wiphy_delayed_work_cancel(cw->real, &cw->apscan_work);
		wiphy_unlock(cw->real);
		wiphy_unregister(cw->real);
	}
}
C41_EXPORT(wiphy_unregister);

static void c41_regd_work(struct work_struct *work)
{
	struct c41_wiphy *cw = container_of(work, struct c41_wiphy, regd_work);
	struct ieee80211_regdomain *rd;
	unsigned long fl;

	spin_lock_irqsave(&c41_wiphys_lock, fl);
	rd = cw->regd_pending;
	cw->regd_pending = NULL;
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	if (rd && cw->registered) {
		wiphy_apply_custom_regulatory(cw->real, rd);
		/* the driver's rules stop at 40 MHz although it runs 80 MHz;
		 * its channel table is what counts */
		c41_sync_chan_flags(cw);
	}
	kfree(rd);
}

/*
 * The driver calls this from its open path, i.e. under the RTNL, and the
 * current kernel function takes the RTNL itself: apply it from a work item.
 */
void c41_wiphy_apply_custom_regulatory(void *old, const void *oregd)
{
	struct c41_wiphy *cw = cw_of_old(old);
	struct ieee80211_regdomain *rd, *stale;
	unsigned long fl;

	if (!cw)
		return;
	if (!cw->registered) {		/* applied when the bands exist */
		cw->old_regd = oregd;
		return;
	}
	rd = c41_regd_from_old(oregd);
	if (!rd)
		return;
	spin_lock_irqsave(&c41_wiphys_lock, fl);
	stale = cw->regd_pending;
	cw->regd_pending = rd;
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	kfree(stale);
	schedule_work(&cw->regd_work);
}
C41_EXPORT(wiphy_apply_custom_regulatory);

int c41_regulatory_hint(void *old, const char *alpha2)
{
	struct c41_wiphy *cw = cw_of_old(old);

	if (!cw || !cw->registered)
		return -ENODEV;
	if (cw->real->regulatory_flags & REGULATORY_CUSTOM_REG)
		return 0;
	return regulatory_hint(cw->real, alpha2);
}
C41_EXPORT(regulatory_hint);

/* ------------------------------------------------ net_device hook-up */

static void c41_chsw_work(struct work_struct *work)
{
	struct c41_wdev *cd = container_of(work, struct c41_wdev, chsw);
	struct wiphy *w = cd->wdev.wiphy;

	wiphy_lock(w);
	if (cd->wdev.netdev && cd->have_chandef &&
	    cd->wdev.iftype == NL80211_IFTYPE_AP && cd->wdev.links[0].ap.beacon_interval)
		cfg80211_ch_switch_notify(cd->wdev.netdev, &cd->chandef, 0);
	wiphy_unlock(w);
}

/*
 * Downlink OFDMA.  The driver turns it on by itself as soon as two 802.11ax
 * stations are associated, and on this hardware that costs more than half
 * of the combined download speed (measured with two 2x2 stations on 80 MHz:
 * about 250 Mbit/s with it, 550-680 without).  The scheduler's policy 0
 * switches it off; -1 is the driver's own choice.
 *
 * The parameter block of the "msched" iovar as the vendor's tool sends it
 * for "policy <n>": 160 bytes, a 1 at offset 8, -1 at 9 (all bandwidths),
 * the keyword at 13 and the value as 16 bits at 114.
 */
static bool c41_dlofdma;
module_param_named(dlofdma, c41_dlofdma, bool, 0644);

static void c41_set_dlofdma(struct net_device *dev)
{
	s16 policy = c41_dlofdma ? -1 : 0;
	u8 *par, *buf;
	int r;

	if (!c41_iovar_setbuf)
		return;
	par = kzalloc(160, GFP_KERNEL);
	buf = kzalloc(256, GFP_KERNEL);
	if (par && buf) {
		par[8] = 1;
		memset(par + 9, 0xff, 4);
		memcpy(par + 13, "policy", 6);
		put_unaligned_le16(policy, par + 114);
		r = c41_iovar_setbuf(c41_odev_of(dev), "msched", par, 160, buf, 256, NULL);
		if (r)
			pr_debug("c41shim: %s: msched policy %d: %d\n", dev->name, policy, r);
	}
	kfree(par);
	kfree(buf);
}

/* after the driver brought the radio up: its band tables are final */
void c41_cfg_netdev_sync(struct net_device *dev)
{
	struct wireless_dev *wdev = dev->ieee80211_ptr;

	if (!wdev)
		return;
	c41_sync_chan_flags(cw_of(wdev->wiphy));
	if (wdev->iftype == NL80211_IFTYPE_AP)
		c41_set_dlofdma(dev);
	/*
	 * Opening the interface makes the driver resume the last network it
	 * ran, on its old channel and with nobody managing it, until hostapd
	 * starts a new one; if that start fails it stays on the air.  Take
	 * it down: start_ap brings it up again.
	 */
	if (c41_quietopen && c41_iovar_setbuf && wdev->iftype == NL80211_IFTYPE_AP &&
	    !wdev->links[0].ap.beacon_interval) {
		struct { __le32 cfg, val; } bss = { cpu_to_le32(-1), 0 };
		u8 *buf = kzalloc(256, GFP_KERNEL);
		int r;

		if (!buf)
			return;
		r = c41_iovar_setbuf(c41_odev_of(dev), "bss", &bss, sizeof(bss), buf, 256, NULL);
		if (r)
			pr_debug("c41shim: %s: bss down after open: %d\n", dev->name, r);
		kfree(buf);
	}
}

void c41_cfg_set_band_update(int (*fn)(void *cfg, int notify))
{
	c41_band_update = fn;
}
EXPORT_SYMBOL(c41_cfg_set_band_update);

/* before register_netdevice(): give the real device a real wireless_dev */
int c41_cfg_netdev_attach(struct net_device *dev, u8 *odev)
{
	u8 *owdev = O(odev, u8 *, OF(net_device, ieee80211_ptr));
	struct c41_wiphy *cw;
	struct c41_wdev *cd;

	if (!owdev)
		return 0;
	cw = cw_of_old(O(owdev, void *, OF(wireless_dev, wiphy)));
	if (cw && cw->deferred && !cw->registered) {
		int r = c41_band_update ? c41_band_update(wiphy_priv_old(cw->old), 0) : 0;

		if (r)
			pr_warn("c41shim: %s: early band update failed (%d)\n", dev->name, r);
		cw->deferred = false;
		/* The driver reports a locally administered variant of its
		 * address as the radio's permanent address (it was only ever
		 * used for P2P).  OpenWrt gives the first interface of a radio
		 * exactly that address, so report the real one. */
		memcpy(cw->old + OF(wiphy, perm_addr), dev->dev_addr, ETH_ALEN);
		r = c41_wiphy_register_real(cw);
		if (r)
			return r;
		/*
		 * OpenWrt names the first access point of a radio phyN-ap0 and
		 * treats an interface with any other name as a stranger that
		 * holds the radio's address: it then moves the access point to
		 * a locally administered address.  The radio's own interface
		 * cannot be deleted, so give it the expected name instead.
		 */
		if (c41_owrtnames)
			snprintf(dev->name, IFNAMSIZ, "%s-ap0", wiphy_name(cw->real));
	}
	if (!cw || !cw->registered) {
		c41_once("%s: wireless_dev without a registered wiphy; not attached to cfg80211\n",
			 dev->name);
		return 0;
	}
	cd = kzalloc(sizeof(*cd), GFP_KERNEL);
	if (!cd)
		return -ENOMEM;
	cd->old = owdev;
	INIT_WORK(&cd->chsw, c41_chsw_work);
	INIT_WORK(&cd->assoc_work, c41_assoc_work);
	INIT_DELAYED_WORK(&cd->dfs_work, c41_dfs_work);
	cd->wdev.wiphy = cw->real;
	cd->wdev.iftype = O(owdev, u32, OF(wireless_dev, iftype));
	if (!(cw->real->interface_modes & BIT(cd->wdev.iftype)))
		cd->wdev.iftype = NL80211_IFTYPE_AP;
	cd->wdev.netdev = dev;
	dev->ieee80211_ptr = &cd->wdev;
	SET_NETDEV_DEV(dev, wiphy_dev(cw->real));
	SET_NETDEV_DEVTYPE(dev, &(static const struct device_type){ .name = "wlan" });
	return 0;
}

/* after the device is gone */
void c41_cfg_netdev_detach(struct net_device *dev)
{
	struct c41_wdev *cd;

	if (!dev->ieee80211_ptr)
		return;
	cd = container_of(dev->ieee80211_ptr, struct c41_wdev, wdev);
	cancel_work_sync(&cd->chsw);
	cancel_work_sync(&cd->assoc_work);
	cd->dfs_phase = C41_DFS_OFF;
	cancel_delayed_work_sync(&cd->dfs_work);
	dev->ieee80211_ptr = NULL;
	kfree(cd);
}

/* ------------------------------------------------------------- events */

/*
 * Some stations (seen: Nintendo 3DS) put a WPS element next to the RSN
 * element in every association request.  hostapd's handler for driver
 * association events picks the WPS element first, and a hostapd built
 * without WPS (OpenWrt's wpad-basic) then validates it as if it were the
 * RSN element and rejects the station.  Drop the WPS element when the
 * request also carries an RSN or WPA element.  Returns the copy to free.
 */
static bool c41_stripwps = true;
module_param_named(stripwps, c41_stripwps, bool, 0644);
MODULE_PARM_DESC(stripwps, "drop the WPS element from association requests that also carry RSN/WPA");

static bool c41_ie_is_ms(const u8 *e, u8 type)
{
	return e[0] == WLAN_EID_VENDOR_SPECIFIC && e[1] >= 4 &&
	       e[2] == 0x00 && e[3] == 0x50 && e[4] == 0xf2 && e[5] == type;
}

static u8 *c41_strip_wps_ie(struct station_info *s, gfp_t gfp)
{
	const u8 *in = s->assoc_req_ies, *e;
	size_t len = s->assoc_req_ies_len, n = 0;
	bool rsn = false, wps = false;
	u8 *out;

	if (!in || len < 2)
		return NULL;
	for (e = in; e + 2 <= in + len && e + 2 + e[1] <= in + len; e += 2 + e[1]) {
		if (e[0] == WLAN_EID_RSN || c41_ie_is_ms(e, 1))
			rsn = true;
		else if (c41_ie_is_ms(e, 4))
			wps = true;
	}
	if (!rsn || !wps)
		return NULL;
	out = kmalloc(len, gfp);
	if (!out)
		return NULL;
	for (e = in; e + 2 <= in + len && e + 2 + e[1] <= in + len; e += 2 + e[1]) {
		if (c41_ie_is_ms(e, 4))
			continue;
		memcpy(out + n, e, 2 + e[1]);
		n += 2 + e[1];
	}
	s->assoc_req_ies = out;
	s->assoc_req_ies_len = n;
	return out;
}

void c41_cfg80211_new_sta(u8 *odev, const u8 *mac, const u8 *osinfo, unsigned int ogfp)
{
	struct wireless_dev *wdev = rwdev_of_odev(odev);
	struct station_info *s;
	u8 *ies = NULL;

	if (!wdev)
		return;
	s = kzalloc(sizeof(*s), c41_gfp(ogfp));
	if (!s)
		return;
	if (osinfo)
		sinfo_from_old(s, osinfo);
	if (c41_stripwps)
		ies = c41_strip_wps_ie(s, c41_gfp(ogfp));
	c41_sta_track(wdev, mac, true);
	cfg80211_new_sta(wdev, mac, s, c41_gfp(ogfp));
	kfree(ies);
	kfree(s);
}
C41_EXPORT(cfg80211_new_sta);

void c41_cfg80211_del_sta_sinfo(u8 *odev, const u8 *mac, const u8 *osinfo, unsigned int ogfp)
{
	struct wireless_dev *wdev = rwdev_of_odev(odev);

	if (wdev) {
		c41_sta_track(wdev, mac, false);
		cfg80211_del_sta_sinfo(wdev, mac, NULL, c41_gfp(ogfp));
	}
}
C41_EXPORT(cfg80211_del_sta_sinfo);

bool c41_cfg80211_rx_mgmt(u8 *owdev, int freq, int sig_dbm, const u8 *buf, size_t len, u32 flags)
{
	struct wireless_dev *wdev = rwdev_of_old(owdev);

	if (!wdev)
		return false;
	/* association or reassociation request on an access point */
	if (c41_splitassoc && wdev->iftype == NL80211_IFTYPE_AP && len >= 24 &&
	    (buf[0] & 0xdc) == 0x00)
		c41_assoc_req_seen(wdev, buf + 10, buf[0] & 0x20);
	return cfg80211_rx_mgmt(wdev, freq, sig_dbm, buf, len, flags & 0x3);
}
C41_EXPORT(cfg80211_rx_mgmt);

void c41_cfg80211_mgmt_tx_status(u8 *owdev, u64 cookie, const u8 *buf, size_t len, bool ack,
				 unsigned int ogfp)
{
	struct wireless_dev *wdev = rwdev_of_old(owdev);

	if (wdev)
		cfg80211_mgmt_tx_status(wdev, cookie, buf, len, ack, c41_gfp(ogfp));
}
C41_EXPORT(cfg80211_mgmt_tx_status);

void c41_cfg80211_scan_done(u8 *oreq, bool aborted)
{
	struct cfg80211_scan_info info = { .aborted = aborted };
	struct cfg80211_scan_request *req = NULL;
	struct c41_wiphy *cw;
	unsigned long fl;

	spin_lock_irqsave(&c41_wiphys_lock, fl);
	list_for_each_entry(cw, &c41_wiphys, list)
		if (cw->scan_old == oreq && cw->scan_real) {
			req = cw->scan_real;
			cw->scan_real = NULL;
			/* the driver may still look at the request it was given */
			cw->scan_stale = cw->scan_old;
			cw->scan_old = NULL;
			break;
		}
	spin_unlock_irqrestore(&c41_wiphys_lock, fl);
	if (req)
		cfg80211_scan_done(req, &info);
}
C41_EXPORT(cfg80211_scan_done);

/*
 * Scan entries.  The driver reads fields of the entries it looks up (BSSID,
 * element list, beacon interval), writes the channel into them, and keeps
 * using the element list for a moment after handing the entry back.  So it
 * never sees the real cfg80211_bss: it gets a private copy in the old
 * layout, and copies handed back are only freed a few hand-backs later.
 */
struct c41_bss_shadow {
	u32 magic;
	struct cfg80211_bss *real;
	u8 obss[ALIGN(C41_SIZEOF_cfg80211_bss, 8)];
	/* old struct cfg80211_bss_ies: u64 tsf, rcu_head, int len @16, bool @20, data @21 */
	u8 oies[];
};
#define C41_BSS_MAGIC	0xc41b55e5
static struct c41_bss_shadow *c41_bss_grave[8];
static unsigned int c41_bss_grave_pos;
static DEFINE_SPINLOCK(c41_bss_grave_lock);

static void *c41_bss_shadow_new(struct c41_wiphy *cw, struct cfg80211_bss *bss)
{
	const struct cfg80211_bss_ies *ies;
	struct c41_bss_shadow *sh;
	int len;

	if (!bss)
		return NULL;
	rcu_read_lock();
	ies = rcu_dereference(bss->ies);
	len = ies ? ies->len : 0;
	sh = kzalloc(sizeof(*sh) + 21 + len + 1, GFP_ATOMIC);
	if (sh && len)
		memcpy(sh->oies + 21, ies->data, len);
	rcu_read_unlock();
	if (!sh) {
		cfg80211_put_bss(cw->real, bss);
		return NULL;
	}
	sh->magic = C41_BSS_MAGIC;
	sh->real = bss;
	*(s32 *)(sh->oies + 16) = len;
	O(sh->obss, void *, OF(cfg80211_bss, channel)) = ochan_of(cw, bss->channel);
	O(sh->obss, void *, OF(cfg80211_bss, ies)) = sh->oies;
	O(sh->obss, void *, OF(cfg80211_bss, beacon_ies)) = sh->oies;
	O(sh->obss, void *, OF(cfg80211_bss, proberesp_ies)) = sh->oies;
	O(sh->obss, s32, OF(cfg80211_bss, signal)) = bss->signal;
	O(sh->obss, u16, OF(cfg80211_bss, beacon_interval)) = bss->beacon_interval;
	O(sh->obss, u16, OF(cfg80211_bss, capability)) = bss->capability;
	memcpy(sh->obss + OF(cfg80211_bss, bssid), bss->bssid, ETH_ALEN);
	return sh->obss;
}

static struct c41_bss_shadow *c41_bss_shadow_of(void *obss)
{
	struct c41_bss_shadow *sh;

	if (!obss)
		return NULL;
	sh = container_of(obss, struct c41_bss_shadow, obss);
	return sh->magic == C41_BSS_MAGIC ? sh : NULL;
}

void *c41_cfg80211_inform_bss_width_frame(void *owiphy, const u8 *ochan, int scan_width,
					  void *mgmt, size_t len, s32 signal, unsigned int ogfp)
{
	struct c41_wiphy *cw = cw_of_old(owiphy);
	struct ieee80211_channel *chan;

	if (!cw || !cw->registered)
		return NULL;
	chan = rchan_of(cw, ochan);
	if (!chan)
		return NULL;
	return c41_bss_shadow_new(cw, cfg80211_inform_bss_frame(cw->real, chan, mgmt, len, signal,
								 c41_gfp(ogfp)));
}
C41_EXPORT(cfg80211_inform_bss_width_frame);

void *c41_cfg80211_get_bss(void *owiphy, const u8 *ochan, const u8 *bssid, const u8 *ssid,
			   size_t ssid_len, int bss_type, int privacy)
{
	struct c41_wiphy *cw = cw_of_old(owiphy);

	if (!cw || !cw->registered)
		return NULL;
	/* bss_type and privacy values are unchanged since the old kernel */
	return c41_bss_shadow_new(cw, cfg80211_get_bss(cw->real, ochan ? rchan_of(cw, ochan) : NULL,
						       bssid, ssid, ssid_len, bss_type, privacy));
}
C41_EXPORT(cfg80211_get_bss);

void c41_cfg80211_unlink_bss(void *owiphy, void *obss)
{
	struct c41_wiphy *cw = cw_of_old(owiphy);
	struct c41_bss_shadow *sh = c41_bss_shadow_of(obss);

	if (cw && sh)
		cfg80211_unlink_bss(cw->real, sh->real);
}
C41_EXPORT(cfg80211_unlink_bss);

void c41_cfg80211_put_bss(void *owiphy, void *obss)
{
	struct c41_wiphy *cw = cw_of_old(owiphy);
	struct c41_bss_shadow *sh = c41_bss_shadow_of(obss), *dead;
	unsigned long fl;

	if (!cw || !sh || !sh->real)
		return;
	cfg80211_put_bss(cw->real, sh->real);
	sh->real = NULL;
	spin_lock_irqsave(&c41_bss_grave_lock, fl);
	dead = c41_bss_grave[c41_bss_grave_pos];
	c41_bss_grave[c41_bss_grave_pos] = sh;
	c41_bss_grave_pos = (c41_bss_grave_pos + 1) % ARRAY_SIZE(c41_bss_grave);
	spin_unlock_irqrestore(&c41_bss_grave_lock, fl);
	if (dead) {
		dead->magic = 0;
		kfree(dead);
	}
}
C41_EXPORT(cfg80211_put_bss);

void c41_cfg80211_ch_switch_notify(u8 *odev, const u8 *ochandef)
{
	struct wireless_dev *wdev = rwdev_of_odev(odev);
	struct c41_wdev *cd;
	struct cfg80211_chan_def d;

	if (!wdev)
		return;
	cd = container_of(wdev, struct c41_wdev, wdev);
	if (!chandef_from_old(cw_of(wdev->wiphy), &d, ochandef))
		return;
	cd->chandef = d;
	cd->have_chandef = true;
	schedule_work(&cd->chsw);	/* the notification needs the wiphy lock */
}
C41_EXPORT(cfg80211_ch_switch_notify);

int c41_cfg80211_external_auth_request(u8 *odev, const u8 *op, unsigned int ogfp)
{
	struct net_device *dev = odev ? c41_real_dev(odev) : NULL;
	struct cfg80211_external_auth_params p = {};

	if (!dev || !dev->ieee80211_ptr)
		return -ENODEV;
	p.action = O(op, u32, OF(cfg80211_external_auth_params, action));
	memcpy(p.bssid, op + OF(cfg80211_external_auth_params, bssid), ETH_ALEN);
	memcpy(&p.ssid, op + OF(cfg80211_external_auth_params, ssid), sizeof(p.ssid));
	p.key_mgmt_suite = O(op, u32, OF(cfg80211_external_auth_params, key_mgmt_suite));
	p.status = O(op, u16, OF(cfg80211_external_auth_params, status));
	return cfg80211_external_auth_request(dev, &p, c41_gfp(ogfp));
}
C41_EXPORT(cfg80211_external_auth_request);

void c41_cfg80211_ready_on_channel(u8 *owdev, u64 cookie, const u8 *ochan, unsigned int duration,
				   unsigned int ogfp)
{
	struct wireless_dev *wdev = rwdev_of_old(owdev);
	struct ieee80211_channel *chan = wdev ? rchan_of(cw_of(wdev->wiphy), ochan) : NULL;

	if (chan)
		cfg80211_ready_on_channel(wdev, cookie, chan, duration, c41_gfp(ogfp));
}
C41_EXPORT(cfg80211_ready_on_channel);

void c41_cfg80211_remain_on_channel_expired(u8 *owdev, u64 cookie, const u8 *ochan,
					    unsigned int ogfp)
{
	struct wireless_dev *wdev = rwdev_of_old(owdev);
	struct ieee80211_channel *chan = wdev ? rchan_of(cw_of(wdev->wiphy), ochan) : NULL;

	if (chan)
		cfg80211_remain_on_channel_expired(wdev, cookie, chan, c41_gfp(ogfp));
}
C41_EXPORT(cfg80211_remain_on_channel_expired);

void c41_cfg80211_michael_mic_failure(u8 *odev, const u8 *addr, int key_type, int key_id,
				      const u8 *tsc, unsigned int ogfp)
{
	struct net_device *dev = odev ? c41_real_dev(odev) : NULL;

	if (dev && dev->ieee80211_ptr)
		cfg80211_michael_mic_failure(dev, addr, key_type, key_id, tsc, c41_gfp(ogfp));
}
C41_EXPORT(cfg80211_michael_mic_failure);

/*
 * Station-mode results and non-netdev wireless devices are not bridged:
 * the real wiphy does not offer connect, so the driver never has anything
 * to report through these.
 */
/* The driver also reports these for interfaces that are not clients (for
 * instance at "down"); the new cfg80211 warns about that, so filter. */
static struct wireless_dev *c41_client_wdev(u8 *odev)
{
	struct wireless_dev *wdev = rwdev_of_odev(odev);

	return wdev && wdev->netdev && wdev->iftype == NL80211_IFTYPE_STATION ? wdev : NULL;
}

void c41_cfg80211_connect_result(u8 *odev, const u8 *bssid, const u8 *req_ie, size_t req_ie_len,
				 const u8 *resp_ie, size_t resp_ie_len, u16 status,
				 unsigned int ogfp)
{
	struct wireless_dev *wdev = c41_client_wdev(odev);

	if (!wdev)
		return;
	/* the access point is this interface's one "station" */
	c41_sta_track(wdev, NULL, false);
	if (!status && bssid)
		c41_sta_track(wdev, bssid, true);
	cfg80211_connect_result(wdev->netdev, bssid, req_ie, req_ie_len, resp_ie,
				resp_ie_len, status, c41_gfp(ogfp));
}
C41_EXPORT(cfg80211_connect_result);

void c41_cfg80211_disconnected(u8 *odev, u16 reason, const u8 *ie, size_t ie_len,
			       unsigned int ogfp)
{
	struct wireless_dev *wdev = c41_client_wdev(odev);

	if (!wdev)
		return;
	c41_sta_track(wdev, NULL, false);
	cfg80211_disconnected(wdev->netdev, reason, ie, ie_len, !reason, c41_gfp(ogfp));
}
C41_EXPORT(cfg80211_disconnected);

void c41_cfg80211_roamed(u8 *odev, const u8 *ochan, const u8 *bssid, const u8 *req_ie,
			 size_t req_ie_len, const u8 *resp_ie, size_t resp_ie_len,
			 unsigned int ogfp)
{
	struct wireless_dev *wdev = c41_client_wdev(odev);
	struct cfg80211_roam_info info = {
		.req_ie = req_ie, .req_ie_len = req_ie_len,
		.resp_ie = resp_ie, .resp_ie_len = resp_ie_len,
	};

	if (!wdev)
		return;
	c41_sta_track(wdev, NULL, false);
	if (bssid)
		c41_sta_track(wdev, bssid, true);
	info.links[0].bssid = bssid;
	info.links[0].channel = ochan ? rchan_of(cw_of(wdev->wiphy), ochan) : NULL;
	cfg80211_roamed(wdev->netdev, &info, c41_gfp(ogfp));
}
C41_EXPORT(cfg80211_roamed);

C41_STUB(cfg80211_unregister_wdev, 0);
C41_STUB(cfg80211_ibss_joined, 0);
