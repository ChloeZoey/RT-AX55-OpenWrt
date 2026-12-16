/*
 * wlblob: carrier module for the router's own stock driver objects
 * (hnd, bcmlibs, emf, igs, wl), preprocessed by blob/prepare.py.
 * This file only calls their original init/exit functions in dependency
 * order.  The objects are proprietary and are never redistributed with
 * this source; they are taken from the firmware already on the device.
 */
#include <linux/module.h>

#define BLOBS(X) X(bcmlibs) X(hnd) X(emf) X(igs) X(wl)

#define DECL(n) int blob_##n##_init(void); void blob_##n##_exit(void);
BLOBS(DECL)

static const struct {
	const char *name;
	int (*init)(void);
	void (*exit)(void);
} blobs[] = {
#define ENT(n) { #n, blob_##n##_init, blob_##n##_exit },
	BLOBS(ENT)
};

/*
 * The driver only finalises its band tables (which band a radio has, its
 * HT/VHT capabilities) when an interface is brought up.  The shim calls
 * this routine as soon as the primary interface exists so that the
 * information is right from the start.  It also ignores the channel it
 * is given when an access point starts (the vendor's tools set the radio's
 * channel separately), so the shim sets the driver's "chanspec" variable
 * itself.  Both are absent in the self-test object.
 */
int blob_wl_update_wiphybands(void *cfg, int notify) __attribute__((weak));
int blob_wldev_iovar_setint(void *ndev, const char *name, int val) __attribute__((weak));
int blob_wldev_iovar_setbuf(void *ndev, const char *name, const void *param, int paramlen,
			    void *buf, int buflen, void *buf_sync) __attribute__((weak));
int blob_wldev_ioctl_set(void *ndev, unsigned int cmd, const void *arg, unsigned int len)
	__attribute__((weak));
int blob_wldev_iovar_getbuf(void *ndev, const char *name, const void *param, int paramlen,
			    void *buf, int buflen, void *buf_sync) __attribute__((weak));
int blob_wldev_ioctl_get(void *ndev, unsigned int cmd, void *arg, unsigned int len)
	__attribute__((weak));
void c41_cfg_set_wl_ioctl_get(int (*fn)(void *, unsigned int, void *, unsigned int));
void c41_cfg_set_wl_getbuf(int (*getbuf)(void *, const char *, const void *, int, void *, int, void *));
void c41_cfg_set_wl_ioctl(int (*setbuf)(void *, const char *, const void *, int, void *, int, void *),
			  int (*ioctl_set)(void *, unsigned int, const void *, unsigned int));
void c41_cfg_set_band_update(int (*fn)(void *cfg, int notify));
void c41_cfg_set_iovar_setint(int (*fn)(void *ndev, const char *name, int val));

static int __init wlblob_init(void)
{
	int i, r;

	c41_cfg_set_band_update(blob_wl_update_wiphybands);
	c41_cfg_set_iovar_setint(blob_wldev_iovar_setint);
	c41_cfg_set_wl_ioctl(blob_wldev_iovar_setbuf, blob_wldev_ioctl_set);
	c41_cfg_set_wl_getbuf(blob_wldev_iovar_getbuf);
	c41_cfg_set_wl_ioctl_get(blob_wldev_ioctl_get);

	for (i = 0; i < ARRAY_SIZE(blobs); i++) {
		pr_info("wlblob: starting %s\n", blobs[i].name);
		r = blobs[i].init();
		if (r) {
			pr_err("wlblob: %s failed to start: %d\n", blobs[i].name, r);
			while (--i >= 0)
				blobs[i].exit();
			c41_cfg_set_band_update(NULL);
			c41_cfg_set_iovar_setint(NULL);
			c41_cfg_set_wl_ioctl(NULL, NULL);
			c41_cfg_set_wl_getbuf(NULL);
			c41_cfg_set_wl_ioctl_get(NULL);
			return r;
		}
	}
	return 0;
}

static void __exit wlblob_exit(void)
{
	int i;

	for (i = ARRAY_SIZE(blobs) - 1; i >= 0; i--)
		blobs[i].exit();
	c41_cfg_set_band_update(NULL);
	c41_cfg_set_iovar_setint(NULL);
	c41_cfg_set_wl_ioctl(NULL, NULL);
	c41_cfg_set_wl_getbuf(NULL);
	c41_cfg_set_wl_ioctl_get(NULL);
}

module_init(wlblob_init);
module_exit(wlblob_exit);
MODULE_DESCRIPTION("Stock Broadcom WLAN driver objects for BCM6755, run through c41shim");
MODULE_LICENSE("Proprietary");
