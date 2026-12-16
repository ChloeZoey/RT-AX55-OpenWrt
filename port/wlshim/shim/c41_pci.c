// SPDX-License-Identifier: GPL-2.0-only
/*
 * c41shim: PCI driver registration, DMA and interrupts.
 *
 * The old driver is handed 4.1-layout copies of struct pci_dev / pci_bus
 * and calls the DMA API through an inlined 4.1 dma_map_ops table.
 */
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/pci.h>
#include <asm/memory.h>
#include "c41.h"

struct c41_obus {
	u8 o[C41_SIZEOF_pci_bus];
	struct pci_bus *real;
};

struct c41_opdev {
	u8 o[C41_SIZEOF_pci_dev];
	struct pci_dev *real;
	struct c41_obus *obus;
	struct list_head list;
};

struct c41_pci_driver {
	struct pci_driver real;
	void *old;
	const void *old_ids;
	struct list_head list;
};

#define C41_OLD_ID_SIZE C41_SIZEOF_pci_device_id

static LIST_HEAD(c41_opdevs);
static LIST_HEAD(c41_pci_drivers);
static DEFINE_SPINLOCK(c41_pci_lock);
extern void *c41_mem_map;

static struct c41_opdev *c41_opdev_of(void *odevice)
{
	struct c41_opdev *d;
	void *want = odevice ? (u8 *)odevice - OF(pci_dev, dev) : NULL;

	list_for_each_entry(d, &c41_opdevs, list)
		if (!want || (void *)d == want)
			return d;
	return NULL;
}

static struct device *c41_dma_fallback;	/* see c41_dma_dev() */

struct device *c41_real_device(void *odevice)
{
	struct c41_opdev *d = c41_opdev_of(odevice);

	if (!d) {
		c41_once("DMA call for unknown device %p\n", odevice);
		return NULL;
	}
	return &d->real->dev;
}

static struct c41_opdev *c41_opdev_new(struct pci_dev *pdev)
{
	struct c41_opdev *d = kzalloc(sizeof(*d), GFP_KERNEL);
	struct c41_obus *b = kzalloc(sizeof(*b), GFP_KERNEL);
	int i;

	if (!d || !b) {
		kfree(d);
		kfree(b);
		return NULL;
	}
	b->real = pdev->bus;
	O(b, u8, OF(pci_bus, number)) = pdev->bus->number;
	d->real = pdev;
	d->obus = b;
	O(d, void *, OF(pci_dev, bus)) = b;
	O(d, u32, OF(pci_dev, devfn)) = pdev->devfn;
	O(d, u16, OF(pci_dev, vendor)) = pdev->vendor;
	O(d, u16, OF(pci_dev, device)) = pdev->device;
	O(d, u16, OF(pci_dev, subsystem_vendor)) = pdev->subsystem_vendor;
	O(d, u16, OF(pci_dev, subsystem_device)) = pdev->subsystem_device;
	O(d, u32, OF(pci_dev, class)) = pdev->class;
	O(d, u8, OF(pci_dev, revision)) = pdev->revision;
	O(d, u32, OF(pci_dev, irq)) = pdev->irq;
	for (i = 0; i < 6; i++) {
		u8 *r = d->o + OF(pci_dev, resource) + i * C41_SIZEOF_resource;

		O(r, u32, OF(resource, start)) = pci_resource_start(pdev, i);
		O(r, u32, OF(resource, end)) = pci_resource_end(pdev, i);
		O(r, u32, OF(resource, flags)) = pci_resource_flags(pdev, i);
	}
	spin_lock(&c41_pci_lock);
	list_add_tail(&d->list, &c41_opdevs);
	spin_unlock(&c41_pci_lock);
	return d;
}

static int c41_pci_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct c41_pci_driver *drv = container_of(pdev->driver, struct c41_pci_driver, real);
	int (*probe)(void *, const void *) = O(drv->old, void *, OF(pci_driver, probe));
	struct c41_opdev *d;
	int idx = id - drv->real.id_table;
	int r;

	d = c41_opdev_new(pdev);
	if (!d)
		return -ENOMEM;
	pci_set_drvdata(pdev, d);
	if (!c41_dma_fallback)
		WRITE_ONCE(c41_dma_fallback, &pdev->dev);
	r = probe(d, (const u8 *)drv->old_ids + idx * C41_OLD_ID_SIZE);
	if (r || c41_debug)
		pci_info(pdev, "c41shim: driver probe returned %d\n", r);
	if (r) {
		spin_lock(&c41_pci_lock);
		list_del(&d->list);
		spin_unlock(&c41_pci_lock);
		kfree(d->obus);
		kfree(d);
	}
	return r;
}

static void c41_pci_remove(struct pci_dev *pdev)
{
	struct c41_pci_driver *drv = container_of(pdev->driver, struct c41_pci_driver, real);
	void (*remove)(void *) = O(drv->old, void *, OF(pci_driver, remove));
	struct c41_opdev *d = pci_get_drvdata(pdev);

	if (remove)
		remove(d);
	if (c41_dma_fallback == &pdev->dev)
		WRITE_ONCE(c41_dma_fallback, NULL);
	spin_lock(&c41_pci_lock);
	list_del(&d->list);
	spin_unlock(&c41_pci_lock);
	kfree(d->obus);
	kfree(d);
}

int c41___pci_register_driver(void *old, void *owner, const char *modname)
{
	const u8 *oid = O(old, const u8 *, OF(pci_driver, id_table));
	struct c41_pci_driver *drv;
	struct pci_device_id *ids;
	int n = 0, i, r;

	/* 4.1 pci_device_id: vendor, device, subvendor, subdevice, class,
	 * class_mask, driver_data; terminated by an all-zero entry */
	while (memchr_inv(oid + n * C41_OLD_ID_SIZE, 0, C41_OLD_ID_SIZE))
		n++;
	drv = kzalloc(sizeof(*drv), GFP_KERNEL);
	ids = kcalloc(n + 1, sizeof(*ids), GFP_KERNEL);
	if (!drv || !ids) {
		kfree(drv);
		kfree(ids);
		return -ENOMEM;
	}
	for (i = 0; i < n; i++) {
		const u32 *e = (const u32 *)(oid + i * C41_OLD_ID_SIZE);

		ids[i].vendor = e[0];
		ids[i].device = e[1];
		ids[i].subvendor = e[2];
		ids[i].subdevice = e[3];
		ids[i].class = e[4];
		ids[i].class_mask = e[5];
		ids[i].driver_data = e[6];
	}
	drv->old = old;
	drv->old_ids = oid;
	drv->real.name = O(old, const char *, OF(pci_driver, name));
	drv->real.id_table = ids;
	drv->real.probe = c41_pci_probe;
	drv->real.remove = c41_pci_remove;
	list_add(&drv->list, &c41_pci_drivers);
	r = pci_register_driver(&drv->real);
	if (r) {
		list_del(&drv->list);
		kfree(ids);
		kfree(drv);
	}
	return r;
}
C41_EXPORT(__pci_register_driver);

void c41_pci_unregister_driver(void *old)
{
	struct c41_pci_driver *drv;

	list_for_each_entry(drv, &c41_pci_drivers, list)
		if (drv->old == old) {
			pci_unregister_driver(&drv->real);
			list_del(&drv->list);
			kfree(drv->real.id_table);
			kfree(drv);
			return;
		}
}
C41_EXPORT(pci_unregister_driver);

int c41_pci_enable_device(struct c41_opdev *d)
{
	return pci_enable_device(d->real);
}
C41_EXPORT(pci_enable_device);

void c41_pci_disable_device(struct c41_opdev *d)
{
	pci_disable_device(d->real);
}
C41_EXPORT(pci_disable_device);

void c41_pci_set_master(struct c41_opdev *d)
{
	pci_set_master(d->real);
}
C41_EXPORT(pci_set_master);

int c41_pci_bus_read_config_dword(struct c41_obus *b, unsigned int devfn, int where, u32 *val)
{
	int r = pci_bus_read_config_dword(b->real, devfn, where, val);

	if (c41_debug > 1)
		pr_info("c41shim: cfg read %02x.%x +%02x -> %08x (%d)\n", PCI_SLOT(devfn),
			PCI_FUNC(devfn), where, *val, r);
	return r;
}
C41_EXPORT(pci_bus_read_config_dword);

int c41_pci_bus_write_config_dword(struct c41_obus *b, unsigned int devfn, int where, u32 val)
{
	if (c41_debug > 1)
		pr_info("c41shim: cfg write %02x.%x +%02x <- %08x\n", PCI_SLOT(devfn),
			PCI_FUNC(devfn), where, val);
	return pci_bus_write_config_dword(b->real, devfn, where, val);
}
C41_EXPORT(pci_bus_write_config_dword);

/* ------------------------------------------------------------------ DMA */

static void *c41_page_to_virt(void *opage, unsigned long offset)
{
	unsigned long idx = ((unsigned long)opage - (unsigned long)c41_mem_map) / C41_SIZEOF_page;

	return (void *)(PAGE_OFFSET + (idx << PAGE_SHIFT) + offset);
}

/*
 * osl_cache_flush()/osl_cache_inv() in the stock hnd module call the sync
 * members with a NULL device and a physical address.  Both radios sit
 * behind the same bus, so any probed radio stands in.
 */
static struct device *c41_dma_dev(void *odev)
{
	struct device *dev = odev ? c41_real_device(odev) : NULL;

	return dev ? dev : READ_ONCE(c41_dma_fallback);
}

static void *c41_dma_alloc(void *odev, size_t size, dma_addr_t *handle, unsigned int gfp, void *attrs)
{
	struct device *dev = c41_dma_dev(odev);

	return dev ? dma_alloc_coherent(dev, size, handle, c41_gfp(gfp)) : NULL;
}

static void c41_dma_free(void *odev, size_t size, void *vaddr, dma_addr_t handle, void *attrs)
{
	struct device *dev = c41_dma_dev(odev);

	if (dev)
		dma_free_coherent(dev, size, vaddr, handle);
}

static dma_addr_t c41_dma_map_page(void *odev, void *opage, unsigned long offset,
				   size_t size, int dir, void *attrs)
{
	struct device *dev = c41_dma_dev(odev);
	dma_addr_t a;

	if (!dev)
		return ~(dma_addr_t)0;
	a = dma_map_single(dev, c41_page_to_virt(opage, offset), size, dir);
	return dma_mapping_error(dev, a) ? ~(dma_addr_t)0 : a;
}

static void c41_dma_unmap_page(void *odev, dma_addr_t handle, size_t size, int dir, void *attrs)
{
	struct device *dev = c41_dma_dev(odev);

	if (dev)
		dma_unmap_single(dev, handle, size, dir);
}

static void c41_dma_sync_cpu(void *odev, dma_addr_t handle, size_t size, int dir)
{
	struct device *dev = c41_dma_dev(odev);

	if (dev)
		dma_sync_single_for_cpu(dev, handle, size, dir);
}

static void c41_dma_sync_dev(void *odev, dma_addr_t handle, size_t size, int dir)
{
	struct device *dev = c41_dma_dev(odev);

	if (dev)
		dma_sync_single_for_device(dev, handle, size, dir);
}

static int c41_dma_mapping_error(void *odev, dma_addr_t a)
{
	return a == ~(dma_addr_t)0;
}

static int c41_dma_supported(void *odev, u64 mask)
{
	return 1;
}

static int c41_dma_set_mask(void *odev, u64 mask)
{
	struct device *dev = c41_dma_dev(odev);

	return dev ? dma_set_mask_and_coherent(dev, mask) : -EIO;
}

static long c41_dma_unsupported(void)
{
	WARN_ONCE(1, "c41shim: unsupported 4.1 dma_map_ops member called\n");
	return 0;
}

void *c41_arm_dma_ops[C41_SIZEOF_dma_map_ops / sizeof(void *)];
C41_EXPORT(arm_dma_ops);

#define DMA_OP(member, fn) \
	c41_arm_dma_ops[OF(dma_map_ops, member) / sizeof(void *)] = (void *)(fn)

/* ----------------------------------------------------------- interrupts */

int c41_request_threaded_irq(unsigned int irq, irq_handler_t handler, irq_handler_t thread_fn,
			     unsigned long flags, const char *name, void *dev)
{
	if (!irq) {
		pr_err("c41shim: driver asked for interrupt 0 (%s); is the "
		       "interrupt described in the device tree?\n", name);
		return -EINVAL;
	}
	return request_threaded_irq(irq, handler, thread_fn, flags, name, dev);
}
C41_EXPORT(request_threaded_irq);

/*
 * 4.1 vendor kernel: Linux interrupt number for a raw GIC SPI number.
 * The WLAN driver indexes it with 47/48 (radio 0: D11 MAC, M2M DMA) and
 * 51/52 (radio 1).  Filled from the "brcm,bcm47622-vpci" node.
 */
unsigned int c41_bcm_legacy_irq_map[256];
C41_EXPORT(bcm_legacy_irq_map);

static void c41_irq_map_init(void)
{
	static const struct { const char *name; int spi; } m[] = {
		{ "wlan0-d11mac", 47 }, { "wlan0-m2m", 48 },
		{ "wlan1-d11mac", 51 }, { "wlan1-m2m", 52 },
	};
	struct device_node *np = of_find_compatible_node(NULL, NULL, "brcm,bcm47622-vpci");
	int i, irq;

	if (!np) {
		pr_warn("c41shim: no brcm,bcm47622-vpci node; WLAN interrupts unknown\n");
		return;
	}
	for (i = 0; i < ARRAY_SIZE(m); i++) {
		irq = of_irq_get_byname(np, m[i].name);
		if (irq > 0)
			c41_bcm_legacy_irq_map[m[i].spi] = irq;
		else
			pr_warn("c41shim: interrupt %s missing from device tree\n", m[i].name);
	}
	of_node_put(np);
}

int c41_pci_init(void)
{
	DMA_OP(alloc, c41_dma_alloc);
	DMA_OP(free, c41_dma_free);
	DMA_OP(mmap, c41_dma_unsupported);
	DMA_OP(get_sgtable, c41_dma_unsupported);
	DMA_OP(map_page, c41_dma_map_page);
	DMA_OP(unmap_page, c41_dma_unmap_page);
	DMA_OP(map_sg, c41_dma_unsupported);
	DMA_OP(unmap_sg, c41_dma_unsupported);
	DMA_OP(sync_single_for_cpu, c41_dma_sync_cpu);
	DMA_OP(sync_single_for_device, c41_dma_sync_dev);
	DMA_OP(sync_sg_for_cpu, c41_dma_unsupported);
	DMA_OP(sync_sg_for_device, c41_dma_unsupported);
	DMA_OP(mapping_error, c41_dma_mapping_error);
	DMA_OP(dma_supported, c41_dma_supported);
	DMA_OP(set_dma_mask, c41_dma_set_mask);
	c41_irq_map_init();
	return 0;
}
