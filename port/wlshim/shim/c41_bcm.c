// SPDX-License-Identifier: GPL-2.0-only
/*
 * c41shim: Broadcom vendor-kernel hooks, the NVRAM variable store, and
 * placeholders for the 4.1 cfg80211 interface.
 *
 * The vendor kernel's packet accelerators (flow cache, "archer", blog,
 * BPM) do not exist here; every hook reports "not available" in the way
 * the vendor's own headers do when the feature is configured out.
 */
#include <linux/etherdevice.h>
#include <linux/firmware.h>
#include <linux/ieee80211.h>
#include <linux/of.h>
#include <linux/of_net.h>
#include "c41.h"

#define C41_STUB(name, ret)			\
	long c41_##name(void) { return ret; }	\
	C41_EXPORT(name)

/* ------------------------------------------------------- accelerators */

C41_STUB(bcmFun_get, 0);			/* NULL: function not registered */
C41_STUB(bcmLog_logIsEnabled, 0);		/* NULL: logging off */
C41_STUB(bcm_mcast_control_filter, 1);
C41_STUB(bcm_mcast_is_snooping_enabled, 0);
C41_STUB(bcm_mcast_notify_register, 0);
C41_STUB(bcm_mcast_notify_unregister, 0);
C41_STUB(_blog_emit, 1);			/* PKT_NORM */
C41_STUB(blog_sinit, 1);			/* PKT_NORM */
C41_STUB(blog_notify_async_wait, 0);
C41_STUB(fcacheStatus, 0);			/* flow cache disabled */
/*
 * archer_wlan_bind(dev, ctx, 0, xfer_callback, radio): the driver checks
 * that the accelerator's slot number equals the radio number.  Nothing
 * is ever pushed through the callback here; frames reach the driver
 * through its net_device.
 */
long c41_archer_wlan_bind(void *odev, void *ctx, long zero, void *xfer, long radio)
{
	return radio;
}
C41_EXPORT(archer_wlan_bind);
C41_STUB(archer_wlan_unbind, 0);
C41_STUB(archer_wlan_rx_register, 0);
C41_STUB(dpsta_register, 0);
C41_STUB(dpsta_unregister, 0);
C41_STUB(dpsta_recv, 0);
C41_STUB(kerSysGetWifiLed, 0);
C41_STUB(kerSysWifiLed, 0);

long c41_archer_wlan_rx_send(void)
{
	WARN_ONCE(1, "c41shim: packet handed to the absent archer accelerator\n");
	return -1;
}
C41_EXPORT(archer_wlan_rx_send);

/* hook pointers the vendor kernel exports for the driver to fill in */
void *c41_fdb_check_expired_wl_hook;
C41_EXPORT(fdb_check_expired_wl_hook);
void *c41_wl_pktc_req_hook;
C41_EXPORT(wl_pktc_req_hook);
void *c41_wl_pktc_del_hook;
C41_EXPORT(wl_pktc_del_hook);

/*
 * gbpm_g: buffer pool manager hook table (include/linux/gbpm.h of the
 * header generation the binaries were built from: 21 hooks and a debug
 * word).  dma_rxfill calls alloc_buf_skb_attach(len) and expects an
 * sk_buff of that length back; nothing else is referenced by these
 * binaries, so the other slots warn.
 */
#define C41_BPM_HEADROOM 208

static long c41_gbpm_none(void)
{
	WARN_ONCE(1, "c41shim: unexpected buffer pool manager hook called\n");
	return 0;
}

static void *c41_gbpm_alloc_buf_skb(u32 len)
{
	u8 *s = c41_oskb_alloc(len, C41_BPM_HEADROOM, GFP_ATOMIC);

	if (s) {
		O(s, u8 *, OF(sk_buff, tail)) += len;
		O(s, u32, OF(sk_buff, len)) = len;
	}
	return s;
}

static void c41_gbpm_free_skb(void *oskb)
{
	c41_oskb_free(oskb);
}

void *c41_gbpm_g[22] = {
	[0 ... 21] = c41_gbpm_none,
	[9] = c41_gbpm_alloc_buf_skb,
	[11] = c41_gbpm_free_skb,
	[21] = NULL,				/* debug word */
};
C41_EXPORT(gbpm_g);

/* --------------------------------------------------------- MAC address */

static u8 c41_base_mac[ETH_ALEN];

/* vendor: int kerSysGetMacAddress(unsigned char *addr, unsigned long id) */
int c41_kerSysGetMacAddress(u8 *addr, unsigned long id)
{
	ether_addr_copy(addr, c41_base_mac);
	addr[5] += id & 0xf;
	return 0;
}
C41_EXPORT(kerSysGetMacAddress);

/* --------------------------------------------------------------- NVRAM */

/*
 * The stock firmware keeps board and radio variables in a kernel-side
 * key/value store filled from flash by userspace.  Here it is filled from
 * the firmware file c41/nvram.txt ("name=value" lines, # comments).
 * Values are never freed while loaded: the driver keeps pointers to them.
 */
struct c41_nv {
	struct list_head list;
	char *val;
	char name[];
};
static LIST_HEAD(c41_nvs);
static DEFINE_SPINLOCK(c41_nv_lock);

static struct c41_nv *c41_nv_find(const char *name)
{
	struct c41_nv *v;

	list_for_each_entry(v, &c41_nvs, list)
		if (!strcmp(v->name, name))
			return v;
	return NULL;
}

char *c41_wlcsm_nvram_k_get(const char *name)
{
	struct c41_nv *v;
	char *val = NULL;
	unsigned long fl;

	if (!name)
		return NULL;
	spin_lock_irqsave(&c41_nv_lock, fl);
	v = c41_nv_find(name);
	if (v)
		val = v->val;
	spin_unlock_irqrestore(&c41_nv_lock, fl);
	if (c41_debug > 2 || (c41_debug > 1 && !val))
		pr_info("c41shim: nvram get %s -> %s\n", name, val ? val : "(unset)");
	return val;
}
C41_EXPORT(wlcsm_nvram_k_get);

int c41_wlcsm_nvram_k_set(const char *name, const char *value)
{
	struct c41_nv *v, *n = NULL;
	char *val = value ? kstrdup(value, GFP_ATOMIC) : NULL;
	unsigned long fl;

	if (!name || (value && !val))
		return -ENOMEM;
	spin_lock_irqsave(&c41_nv_lock, fl);
	v = c41_nv_find(name);
	if (!v) {
		spin_unlock_irqrestore(&c41_nv_lock, fl);
		n = kzalloc(sizeof(*n) + strlen(name) + 1, GFP_ATOMIC);
		if (!n) {
			kfree(val);
			return -ENOMEM;
		}
		strcpy(n->name, name);
		spin_lock_irqsave(&c41_nv_lock, fl);
		v = c41_nv_find(name);
		if (!v) {
			list_add_tail(&n->list, &c41_nvs);
			v = n;
			n = NULL;
		}
	}
	v->val = val;		/* the previous value is deliberately leaked */
	spin_unlock_irqrestore(&c41_nv_lock, fl);
	kfree(n);
	return 0;
}
C41_EXPORT(wlcsm_nvram_k_set);

/* "name=value\0name=value\0\0" */
int c41_wlcsm_nvram_getall(char *buf, int count)
{
	struct c41_nv *v;
	unsigned long fl;
	int len = 0;

	if (!buf || count < 2)
		return -EINVAL;
	spin_lock_irqsave(&c41_nv_lock, fl);
	list_for_each_entry(v, &c41_nvs, list) {
		int need = strlen(v->name) + 1 + (v->val ? strlen(v->val) : 0) + 1;

		if (!v->val)
			continue;
		if (len + need + 1 > count)
			break;
		len += sprintf(buf + len, "%s=%s", v->name, v->val) + 1;
	}
	spin_unlock_irqrestore(&c41_nv_lock, fl);
	buf[len] = '\0';
	/* callers treat 0 as failure: the stock helper returns the size */
	return len + 1;
}
C41_EXPORT(wlcsm_nvram_getall);

int c41_nvram_init(void)
{
	const struct firmware *fw;
	struct device_node *np;
	char *copy, *p, *line;
	int n = 0;

	eth_random_addr(c41_base_mac);
	np = of_find_compatible_node(NULL, NULL, "brcm,bcm47622-vpci");
	if (np) {
		of_get_mac_address(np, c41_base_mac);
		of_node_put(np);
	}

	if (firmware_request_nowarn(&fw, "c41/nvram.txt", NULL)) {
		pr_warn("c41shim: no c41/nvram.txt; the driver will see an empty NVRAM\n");
		return 0;
	}
	copy = kmemdup_nul(fw->data, fw->size, GFP_KERNEL);
	release_firmware(fw);
	if (!copy)
		return -ENOMEM;
	p = copy;
	while ((line = strsep(&p, "\n"))) {
		char *eq;

		line = strim(line);
		eq = strchr(line, '=');
		if (*line == '#' || !eq)
			continue;
		*eq = '\0';
		if (!c41_wlcsm_nvram_k_set(line, eq + 1))
			n++;
	}
	kfree(copy);
	pr_info("c41shim: %d NVRAM variables loaded\n", n);
	return 0;
}

void c41_nvram_exit(void)
{
	struct c41_nv *v, *tmp;

	list_for_each_entry_safe(v, tmp, &c41_nvs, list) {
		list_del(&v->list);
		kfree(v->val);
		kfree(v);
	}
}

/* ------------------------------------------------------------ cfg80211 */

/* The wiphy, operations and events are bridged in c41_cfg80211.c; what is
 * left here are helpers that work on the driver's own old-layout tables. */
#define WIPHY(w, type, f)	O(w, type, OF(wiphy, f))
#define C41_NUM_BANDS_MAX	4

const u8 *c41_cfg80211_find_ie(u8 eid, const u8 *ies, int len)
{
	while (len > 2 && ies[0] != eid) {
		len -= ies[1] + 2;
		ies += ies[1] + 2;
	}
	if (len < 2 || len < 2 + ies[1])
		return NULL;
	return ies;
}
C41_EXPORT(cfg80211_find_ie);

/* 4.1 enum ieee80211_band: 0 = 2.4 GHz, 1 = 5 GHz, 2 = 60 GHz */
int c41_ieee80211_channel_to_frequency(int chan, int band)
{
	if (chan <= 0)
		return 0;
	switch (band) {
	case 0:
		if (chan == 14)
			return 2484;
		return chan < 14 ? 2407 + chan * 5 : 0;
	case 1:
		if (chan >= 182 && chan <= 196)
			return 4000 + chan * 5;
		return 5000 + chan * 5;
	case 2:
		return chan < 5 ? 56160 + chan * 2160 : 0;
	}
	return 0;
}
C41_EXPORT(ieee80211_channel_to_frequency);

int c41_ieee80211_frequency_to_channel(int freq)
{
	if (freq == 2484)
		return 14;
	if (freq < 2484)
		return (freq - 2407) / 5;
	if (freq >= 4910 && freq <= 4980)
		return (freq - 4000) / 5;
	if (freq <= 45000)
		return (freq - 5000) / 5;
	if (freq >= 58320 && freq <= 64800)
		return (freq - 56160) / 2160;
	return 0;
}
C41_EXPORT(ieee80211_frequency_to_channel);

void *c41___ieee80211_get_channel(void *wiphy, int freq)
{
	int b, i;

	for (b = 0; b < C41_NUM_BANDS_MAX; b++) {
		u8 *sband = O(wiphy, u8 *, OF(wiphy, bands) + b * sizeof(void *));
		u8 *chans;

		if (OF(wiphy, bands) + (b + 1) * sizeof(void *) > OF(wiphy, dev))
			break;
		if (!sband)
			continue;
		chans = O(sband, u8 *, OF(ieee80211_supported_band, channels));
		for (i = 0; i < O(sband, int, OF(ieee80211_supported_band, n_channels)); i++) {
			u8 *c = chans + i * OSZ(ieee80211_channel);

			if (O(c, u16, OF(ieee80211_channel, center_freq)) == freq)
				return c;
		}
	}
	return NULL;
}
C41_EXPORT(__ieee80211_get_channel);

/* nl80211_channel_type: 0 NO_HT, 1 HT20, 2 HT40MINUS, 3 HT40PLUS
 * nl80211_chan_width:   0 20_NOHT, 1 20, 2 40 */
void c41_cfg80211_chandef_create(void *chandef, void *chan, int chan_type)
{
	u32 freq;

	if (WARN_ON_ONCE(!chan))
		return;
	freq = O(chan, u16, OF(ieee80211_channel, center_freq));
	memset(chandef, 0, OSZ(cfg80211_chan_def));
	O(chandef, void *, OF(cfg80211_chan_def, chan)) = chan;
	O(chandef, u32, OF(cfg80211_chan_def, width)) = chan_type >= 2 ? 2 : chan_type;
	if (chan_type == 2)
		freq -= 10;
	else if (chan_type == 3)
		freq += 10;
	O(chandef, u32, OF(cfg80211_chan_def, center_freq1)) = freq;
}
C41_EXPORT(cfg80211_chandef_create);
