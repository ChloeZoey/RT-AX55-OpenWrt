// SPDX-License-Identifier: GPL-2.0-only
/*
 * Virtual PCI host for the on-chip WLAN cores of BCM47622-family SoCs
 * (BCM6755 on the ASUS RT-AX55).
 *
 * The two radios are plain memory-mapped cores, but the vendor Wi-Fi driver
 * only binds through struct pci_dev. The vendor kernel therefore emulates a
 * PCI bus with one function per radio, config space only. This is the same
 * emulation on the mainline PCI core.
 *
 * Derived from (both GPL-2.0):
 *   - Broadcom SDK 5.02axhnd.675x,
 *     bcmdrivers/opensource/bus/pci/host/impl1/arm/pcie-vcore.c, pcie-vdev.h
 *     (config-space template, device table for this chip) and
 *     shared/opensource/pmc/impl1/pmc_wlan.c (power-up sequence)
 *   - the Cudy WR3600 port's vpcie66.c (use of pci_host_bridge on a
 *     current kernel)
 *
 * What the vendor driver expects on this chip (from the stock boot log and
 * pcie-vdev.h):
 *   0000:01:00.0  14e4:f6ca rev 2  BAR0 0x85000000/16M  irq = WLAN0 D11MAC
 *   0000:01:01.0  14e4:f6ca rev 2  BAR0 0x86000000/16M  irq = WLAN1 D11MAC
 *
 * STATUS: compile-tested only. Open points:
 *   - the vendor power-up also calls ubus_master_remap_port() when
 *     CONFIG_BCM_UBUS_DECODE_REMAP is set, so that the radio (a bus master)
 *     can reach DDR; whether this chip needs it is not known yet
 *   - on chip revision A0 the vendor additionally enables an RF clock; the
 *     RT-AX55 carries revision A1, so that is not implemented
 */

#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/pci.h>
#include <linux/platform_device.h>

#define VPCI_NUM_DEV		2
#define VPCI_BUS		1
#define VPCI_CFG_WORDS		64
#define VPCI_DEVICE_ID		0xf6ca
#define VPCI_REV		0x02

/*
 * BPCM register layout of this chip generation (BPCM.h, the BCM96846/
 * BCM963178/BCM947622 variant). It differs from the BCM4908/BCM63138 layout
 * that drivers/pmdomain/bcm/bcm-pmb.c implements.
 */
#define BPCM_CAPABILITIES	0x04
#define  BPCM_CAP_NUM_ZONES	0x000000ff
#define BPCM_SR_CONTROL		0x14
#define BPCM_ZONE0		0x80
#define BPCM_ZONE_SIZE		0x20
#define  ZONE_DPG_CTL_EN	BIT(8)
#define  ZONE_PWR_DN_REQ	BIT(9)
#define  ZONE_PWR_UP_REQ	BIT(10)
#define  ZONE_MEM_PWR_CTL_EN	BIT(11)
#define  ZONE_BLK_RESET_ASSERT	BIT(12)
#define  ZONE_PWR_ON_STATE	BIT(26)

/*
 * PMB master of this chip generation ("PMC3"): a config word and four
 * keyholes (pmc_direct_access_pmc3.h).  This is not the master that
 * <linux/reset/bcm63xx_pmb.h> drives; reading that layout's data register
 * here raises a bus error.
 */
#define PMB3_CONFIG		0x00
#define  PMB3_NUM_REGS_SHIFT	20
#define  PMB3_NUM_REGS_MASK	0x3ff
#define PMB3_KH_CONTROL		0x10
#define  PMB3_START		BIT(31)
#define  PMB3_TIMEOUT		BIT(30)
#define  PMB3_BUSY		BIT(28)
#define  PMB3_WRITE		BIT(24)
#define PMB3_KH_WR_DATA		0x14
#define PMB3_KH_MUTEX		0x18
#define PMB3_KH_RD_DATA		0x1c

static int pmb3_op(void __iomem *pmb, unsigned int addr, u32 off, u32 *val, bool wr)
{
	u32 nregs, ctl;
	int n, err = 0;

	for (n = 0; !(readl(pmb + PMB3_KH_MUTEX) & 1); n++) {
		if (n > 10000)
			return -EBUSY;
		udelay(1);
	}
	nregs = (readl(pmb + PMB3_CONFIG) >> PMB3_NUM_REGS_SHIFT) & PMB3_NUM_REGS_MASK;
	if (wr)
		writel(*val, pmb + PMB3_KH_WR_DATA);
	writel(PMB3_START | (wr ? PMB3_WRITE : 0) | ((addr & 0xff) * nregs) | (off >> 2),
	       pmb + PMB3_KH_CONTROL);
	for (n = 0; (ctl = readl(pmb + PMB3_KH_CONTROL)) & PMB3_BUSY; n++) {
		if (n > 10000) {
			err = -ETIMEDOUT;
			break;
		}
		udelay(1);
	}
	if (!err && (ctl & PMB3_TIMEOUT))
		err = -ETIMEDOUT;
	if (!err && !wr)
		*val = readl(pmb + PMB3_KH_RD_DATA);
	writel(1, pmb + PMB3_KH_MUTEX);
	return err;
}

#define bpcm_rd(pmb, addr, off, valp)	pmb3_op(pmb, addr, off, valp, false)
static int pmb3_wr(void __iomem *pmb, unsigned int addr, u32 off, u32 val)
{
	return pmb3_op(pmb, addr, off, &val, true);
}
#define bpcm_wr(pmb, addr, off, val)	pmb3_wr(pmb, addr, off, val)

/* PMB bus 0 device addresses: core, PHY1, PHY2 (pmc_drv.h) */
static const u8 vpci_pmb_addr[VPCI_NUM_DEV][3] = {
	{ 5, 6, 7 },
	{ 8, 9, 10 },
};

static bool powerup = true;
module_param(powerup, bool, 0444);
MODULE_PARM_DESC(powerup, "power up the WLAN cores through the PMB in probe");

static bool coherent = true;
module_param(coherent, bool, 0444);
MODULE_PARM_DESC(coherent, "route the WLAN cores' DMA through the CPU coherency port");

struct vpci_dev {
	struct resource win;
	int irq;
	u32 cfg[VPCI_CFG_WORDS];
};

struct vpci {
	struct device *dev;
	struct pci_host_bridge *bridge;
	void __iomem *pmb;
	struct resource busn;
	struct resource mem;	/* one bridge window spanning both radios */
	struct vpci_dev vd[VPCI_NUM_DEV];
};

/* pcie-vdev.h PCIE_VDEV_FILL_CFG_REG(); the zero words are filled per device */
static const u32 vpci_cfg_tpl[VPCI_CFG_WORDS] = {
	0x00000000, 0x00100000, 0x00000000, 0x00000000, /* 00 */
	0x00000000, 0x00000000, 0x00000004, 0x00000000, /* 10 */
	0x0000000c, 0x00000000, 0x00000000, 0x00000000, /* 20 */
	0x00000000, 0x00000048, 0x00000000, 0x00000000, /* 30 */
	0x00000000, 0x00000000, 0x06035801, 0x00004108, /* 40 */
	0x00000000, 0x00000000, 0x008b6805, 0x00000000, /* 50 */
	0x00000000, 0x00000000, 0x0000a009, 0x00000000, /* 60 */
	0x28100000, 0x00000000, 0x00000000, 0x00000000, /* 70 */
	0x28000000, 0x00000000, 0x00000080, 0x00000000, /* 80 */
	0x00000000, 0x00000100, 0x00000000, 0x00000000, /* 90 */
	0x003fac11, 0x00008000, 0x00008800, 0x00020010, /* a0 */
	0x00008f82, 0x00102c10, 0x0046dc22, 0x10220000, /* b0 */
	0x00000000, 0x00000000, 0x00000000, 0x00000000, /* c0 */
	0x0008081f, 0x00000000, 0x00000006, 0x00000002, /* d0 */
	0x00000000, 0x00000000, 0x00000000, 0x00000000, /* e0 */
	0x00000000, 0x00000000, 0x00000000, 0x00000000, /* f0 */
};

static void vpci_build_cfg(struct vpci_dev *vd)
{
	u32 id = (VPCI_DEVICE_ID << 16) | PCI_VENDOR_ID_BROADCOM;

	memcpy(vd->cfg, vpci_cfg_tpl, sizeof(vd->cfg));
	vd->cfg[PCI_VENDOR_ID / 4] = id;
	vd->cfg[PCI_REVISION_ID / 4] = 0x02800000 | VPCI_REV;
	vd->cfg[PCI_BASE_ADDRESS_0 / 4] = (u32)vd->win.start | PCI_BASE_ADDRESS_MEM_TYPE_64;
	vd->cfg[PCI_SUBSYSTEM_VENDOR_ID / 4] = id;
	/* INTA#; the vendor stores the low byte of the Linux irq number here */
	vd->cfg[PCI_INTERRUPT_LINE / 4] = 0x100 | (vd->irq & 0xff);
}

static struct vpci_dev *vpci_lookup(struct pci_bus *bus, unsigned int devfn)
{
	struct vpci *v = bus->sysdata;

	if (bus->number != VPCI_BUS || PCI_FUNC(devfn) || PCI_SLOT(devfn) >= VPCI_NUM_DEV)
		return NULL;
	return &v->vd[PCI_SLOT(devfn)];
}

static int vpci_cfg_read(struct pci_bus *bus, unsigned int devfn, int where,
			 int size, u32 *val)
{
	struct vpci_dev *vd = vpci_lookup(bus, devfn);

	*val = ~0;
	if (!vd)
		return PCIBIOS_DEVICE_NOT_FOUND;
	if (where < 0 || where + size > sizeof(vd->cfg) || (size != 1 && size != 2 && size != 4))
		return PCIBIOS_BAD_REGISTER_NUMBER;

	*val = 0;
	memcpy(val, (u8 *)vd->cfg + where, size);

	if (size == 4) {
		/* BAR sizing: the core wrote ~0 and reads the size mask back */
		if (where == PCI_BASE_ADDRESS_0 && *val == 0xffffffff)
			*val = ~(u32)(resource_size(&vd->win) - 1) | PCI_BASE_ADDRESS_MEM_TYPE_64;
		else if (where > PCI_BASE_ADDRESS_1 && where <= PCI_BASE_ADDRESS_5 &&
			 *val == 0xffffffff)
			*val = 0;
		else if (where == PCI_ROM_ADDRESS)
			*val = 0;	/* no expansion ROM */
	}
	return PCIBIOS_SUCCESSFUL;
}

static int vpci_cfg_write(struct pci_bus *bus, unsigned int devfn, int where,
			  int size, u32 val)
{
	struct vpci_dev *vd = vpci_lookup(bus, devfn);

	if (!vd)
		return PCIBIOS_DEVICE_NOT_FOUND;
	if (where < 0 || where + size > sizeof(vd->cfg) || (size != 1 && size != 2 && size != 4))
		return PCIBIOS_BAD_REGISTER_NUMBER;

	/* plain store, like the vendor emulation */
	memcpy((u8 *)vd->cfg + where, &val, size);
	return PCIBIOS_SUCCESSFUL;
}

static struct pci_ops vpci_ops = {
	.read = vpci_cfg_read,
	.write = vpci_cfg_write,
};

static int vpci_map_irq(const struct pci_dev *dev, u8 slot, u8 pin)
{
	struct vpci *v = dev->bus->sysdata;

	return slot < VPCI_NUM_DEV ? v->vd[slot].irq : -1;
}

/* pmc_drv.c PowerOnDevice() + pmc_wlan.c pmc_wlan_power_up() */
static int vpci_power_up(struct vpci *v, int unit)
{
	int i, z, err;
	u32 cap, val;

	for (i = 0; i < ARRAY_SIZE(vpci_pmb_addr[unit]); i++) {
		u8 addr = vpci_pmb_addr[unit][i];

		err = bpcm_rd(v->pmb, addr, BPCM_CAPABILITIES, &cap);
		if (err)
			goto fail;
		for (z = 0; z < (cap & BPCM_CAP_NUM_ZONES); z++) {
			u32 off = BPCM_ZONE0 + z * BPCM_ZONE_SIZE;

			err = bpcm_rd(v->pmb, addr, off, &val);
			if (err)
				goto fail;
			dev_info(v->dev, "wlan%d: PMB %u zone %d control %08x\n", unit, addr, z, val);
			if (val & ZONE_PWR_ON_STATE)
				continue;
			val &= ~ZONE_PWR_DN_REQ;
			val |= ZONE_DPG_CTL_EN | ZONE_PWR_UP_REQ | ZONE_MEM_PWR_CTL_EN |
			       ZONE_BLK_RESET_ASSERT;
			err = bpcm_wr(v->pmb, addr, off, val);
			if (err)
				goto fail;
		}
		/* release soft reset */
		err = bpcm_wr(v->pmb, addr, BPCM_SR_CONTROL, 0);
		if (err)
			goto fail;
		continue;
fail:
		dev_warn(v->dev, "wlan%d: PMB device %u: %d\n", unit, addr, err);
		return err;
	}
	msleep(10);
	return 0;
}

/*
 * The vendor kernel runs with "global coherency": every UBUS master's
 * memory traffic goes through the CPU's coherency port with the cache
 * attribute forced on, so devices and CPU caches stay consistent without
 * cache maintenance.  The stock WLAN driver relies on that; it hands
 * receive buffers to the radio by plain virt_to_phys().
 * bcm_ubus_impl1.c: ubus_master_decode_wnd_cfg() for this chip, and
 * ubus_remap_to_biu_cfg_wlu_srcpid(all, 1).
 */
#define UBUS_MST_DECODE_CTRL		0xa00
#define  UBUS_DECODE_CACHE_SEL_MASK	(3 << 4)
#define  UBUS_DECODE_CACHE_SEL_CFG_REG	(2 << 4)
#define UBUS_MST_DECODE_CACHE_CFG	0xa04
#define COH_WLU_SRCPID			0xd8
#define COH_WLU_SRCPID_REGS		8

static void vpci_coherency(struct platform_device *pdev)
{
	static const char * const mst[] = { "ubus-wlan0", "ubus-wlan1" };
	void __iomem *p;
	u32 v;
	int i;

	for (i = 0; i < ARRAY_SIZE(mst); i++) {
		p = devm_platform_ioremap_resource_byname(pdev, mst[i]);
		if (IS_ERR(p)) {
			dev_warn(&pdev->dev, "%s: not mapped, coherency left as found\n", mst[i]);
			return;
		}
		v = readl(p + UBUS_MST_DECODE_CTRL);
		dev_info(&pdev->dev, "%s: decode ctrl %08x cache_cfg %08x\n", mst[i], v,
			 readl(p + UBUS_MST_DECODE_CACHE_CFG));
		writel(1, p + UBUS_MST_DECODE_CACHE_CFG);
		writel((v & ~UBUS_DECODE_CACHE_SEL_MASK) | UBUS_DECODE_CACHE_SEL_CFG_REG,
		       p + UBUS_MST_DECODE_CTRL);
	}
	p = devm_platform_ioremap_resource_byname(pdev, "coherency");
	if (IS_ERR(p)) {
		dev_warn(&pdev->dev, "coherency port not mapped\n");
		return;
	}
	dev_info(&pdev->dev, "coherency: wlu_srcpid[0] was %08x\n", readl(p + COH_WLU_SRCPID));
	for (i = 0; i < COH_WLU_SRCPID_REGS; i++)
		writel(0xffffffff, p + COH_WLU_SRCPID + 4 * i);
}

static int vpci_probe(struct platform_device *pdev)
{
	struct pci_host_bridge *bridge;
	struct vpci *v;
	int i, err;

	bridge = devm_pci_alloc_host_bridge(&pdev->dev, sizeof(*v));
	if (!bridge)
		return -ENOMEM;
	v = pci_host_bridge_priv(bridge);
	v->dev = &pdev->dev;
	v->bridge = bridge;

	v->pmb = devm_platform_ioremap_resource_byname(pdev, "pmb");
	if (IS_ERR(v->pmb))
		return PTR_ERR(v->pmb);

	if (coherent)
		vpci_coherency(pdev);

	/* devm_pci_alloc_host_bridge() parsed "ranges"/"bus-range" if present; start clean */
	pci_free_resource_list(&bridge->windows);
	v->busn = (struct resource)DEFINE_RES_NAMED(VPCI_BUS, 1, "vpci", IORESOURCE_BUS);
	pci_add_resource(&bridge->windows, &v->busn);

	for (i = 0; i < VPCI_NUM_DEV; i++) {
		struct vpci_dev *vd = &v->vd[i];

		err = of_address_to_resource(pdev->dev.of_node, i, &vd->win);
		if (err)
			return err;
		vd->win.name = i ? "wlan1" : "wlan0";
		vd->irq = platform_get_irq(pdev, i);
		if (vd->irq < 0)
			return vd->irq;

		if (powerup)
			vpci_power_up(v, i);
		vpci_build_cfg(vd);
	}

	/*
	 * One window for the bridge. Two adjacent windows would be merged by
	 * pci_register_host_bridge(), which then releases the first one; that
	 * crashes for a resource that was never inserted in the tree.
	 */
	v->mem = (struct resource)DEFINE_RES_MEM_NAMED(v->vd[0].win.start,
			v->vd[VPCI_NUM_DEV - 1].win.end - v->vd[0].win.start + 1, "vpci");
	pci_add_resource(&bridge->windows, &v->mem);

	bridge->sysdata = v;
	bridge->busnr = VPCI_BUS;
	bridge->ops = &vpci_ops;
	bridge->swizzle_irq = pci_common_swizzle;
	bridge->map_irq = vpci_map_irq;

	err = pci_host_probe(bridge);
	if (err)
		return dev_err_probe(&pdev->dev, err, "pci_host_probe\n");

	platform_set_drvdata(pdev, v);
	for (i = 0; i < VPCI_NUM_DEV; i++)
		dev_info(&pdev->dev, "01:%02x.0 14e4:%04x BAR0 %pR irq %d\n", i,
			 VPCI_DEVICE_ID, &v->vd[i].win, v->vd[i].irq);
	return 0;
}

static void vpci_remove(struct platform_device *pdev)
{
	struct vpci *v = platform_get_drvdata(pdev);

	pci_stop_root_bus(v->bridge->bus);
	pci_remove_root_bus(v->bridge->bus);
}

static const struct of_device_id vpci_of_match[] = {
	{ .compatible = "brcm,bcm47622-vpci" },
	{ }
};
MODULE_DEVICE_TABLE(of, vpci_of_match);

static struct platform_driver vpci_driver = {
	.probe = vpci_probe,
	.remove = vpci_remove,
	.driver = {
		.name = "bcmbca-vpci",
		.of_match_table = vpci_of_match,
	},
};
module_platform_driver(vpci_driver);

MODULE_DESCRIPTION("Virtual PCI host for BCM47622-family on-chip WLAN cores");
MODULE_LICENSE("GPL");
