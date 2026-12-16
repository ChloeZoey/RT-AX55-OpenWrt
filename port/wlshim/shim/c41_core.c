// SPDX-License-Identifier: GPL-2.0-only
/*
 * c41shim core: memory, printing, time, user access, files, threads.
 */
#include <linux/of.h>
#include <linux/cpuhotplug.h>
#include <asm/tlbflush.h>
#include <linux/smp.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/hashtable.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/random.h>
#include <linux/sched/signal.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <linux/umh.h>
#include <linux/vmalloc.h>
#include <linux/cpumask.h>
#include <net/ipv6.h>
#include <asm/memory.h>
#include "c41.h"

/* ------------------------------------------------------------ shadows */

static DEFINE_HASHTABLE(c41_shadows, 8);
static DEFINE_SPINLOCK(c41_shadow_lock);

void *c41_shadow_find(void *old, int kind)
{
	struct c41_shadow *s;
	unsigned long fl;

	spin_lock_irqsave(&c41_shadow_lock, fl);
	hash_for_each_possible(c41_shadows, s, node, (unsigned long)old)
		if (s->old == old && s->kind == kind) {
			spin_unlock_irqrestore(&c41_shadow_lock, fl);
			return s;
		}
	spin_unlock_irqrestore(&c41_shadow_lock, fl);
	return NULL;
}

/* The shadow struct must begin with struct c41_shadow. */
void *c41_shadow_get(void *old, int kind, size_t size, bool *created)
{
	struct c41_shadow *s = c41_shadow_find(old, kind), *t;
	unsigned long fl;

	if (created)
		*created = false;
	if (s)
		return s;
	s = kzalloc(size, GFP_ATOMIC);
	if (!s)
		return NULL;
	s->old = old;
	s->kind = kind;
	spin_lock_irqsave(&c41_shadow_lock, fl);
	hash_for_each_possible(c41_shadows, t, node, (unsigned long)old)
		if (t->old == old && t->kind == kind) {
			spin_unlock_irqrestore(&c41_shadow_lock, fl);
			kfree(s);
			return t;
		}
	hash_add(c41_shadows, &s->node, (unsigned long)old);
	spin_unlock_irqrestore(&c41_shadow_lock, fl);
	if (created)
		*created = true;
	return s;
}

void c41_shadow_exit(void)
{
	struct c41_shadow *s;
	struct hlist_node *tmp;
	int b;

	/* callers have already stopped timers and work */
	hash_for_each_safe(c41_shadows, b, tmp, s, node) {
		hash_del(&s->node);
		kfree(s);
	}
}

/* ------------------------------------------------------------- memory */

/*
 * 4.1 with SLAB inlines kmalloc() of a constant size as
 * kmem_cache_alloc(kmalloc_caches[index], flags).  Hand out fake cache
 * pointers that encode the index.
 */
#define C41_CACHE_TAG 0x4b430000ul
void *c41_kmalloc_caches[32];
C41_EXPORT(kmalloc_caches);

void *c41_kmem_cache_alloc(void *cache, unsigned int flags)
{
	unsigned long v = (unsigned long)cache;
	unsigned int idx = v & 0xff;
	size_t size;

	if ((v & ~0xfful) != C41_CACHE_TAG || idx >= 26) {
		WARN_ONCE(1, "c41shim: kmem_cache_alloc on unknown cache %p\n", cache);
		return NULL;
	}
	size = idx == 1 ? 96 : idx == 2 ? 192 : 1ul << idx;
	return kmalloc(size, c41_gfp(flags));
}
C41_EXPORT(kmem_cache_alloc);

void *c41___kmalloc(size_t size, unsigned int flags)
{
	return kmalloc(size, c41_gfp(flags));
}
C41_EXPORT(__kmalloc);

void *c41_kmemdup(const void *src, size_t len, unsigned int flags)
{
	return kmemdup(src, len, c41_gfp(flags));
}
C41_EXPORT(kmemdup);

void *c41_vmalloc(unsigned long size)
{
	return vmalloc(size);
}
C41_EXPORT(vmalloc);

void c41___memzero(void *p, size_t n)
{
	memset(p, 0, n);
}
C41_EXPORT(__memzero);

/* virt_to_page() is inlined as mem_map + pfn * sizeof(4.1 struct page). */
void *c41_mem_map = (void *)0x10000000;
C41_EXPORT(mem_map);

int c41_debug;
module_param_named(debug, c41_debug, int, 0644);
EXPORT_SYMBOL_GPL(c41_debug);

void __iomem *c41___arm_ioremap(phys_addr_t phys, size_t size, unsigned int mtype)
{
	void __iomem *va = ioremap(phys, size);

	if (c41_debug) {
		pr_info("c41shim: ioremap %pa +%zx -> %p\n", &phys, size, va);
		if (va && c41_debug > 8)
			pr_info("c41shim:   [0]=%08x [4]=%08x [fc]=%08x\n", readl(va),
				readl(va + 4), size > 0xfc ? readl(va + 0xfc) : 0);
	}
	return va;
}
C41_EXPORT(__arm_ioremap);

void c41___arm_iounmap(void __iomem *addr)
{
	iounmap(addr);
}
C41_EXPORT(__arm_iounmap);

/* ------------------------------------------------------------ printing */

int c41_printk(const char *fmt, ...)
{
	va_list ap;
	int r;

	va_start(ap, fmt);
	r = vprintk(fmt, ap);
	va_end(ap);
	return r;
}
C41_EXPORT(printk);

int c41_bcm_printk(const char *fmt, ...)
{
	va_list ap;
	int r;

	va_start(ap, fmt);
	r = vprintk(fmt, ap);
	va_end(ap);
	return r;
}
C41_EXPORT(bcm_printk);

int c41___printk_ratelimit(const char *func)
{
	return __printk_ratelimit(func);
}
C41_EXPORT(__printk_ratelimit);

void c41_warn_slowpath_null(const char *file, int line)
{
	WARN(1, "c41shim: WARN in driver object at %s:%d\n", file, line);
}
C41_EXPORT(warn_slowpath_null);

/* ---------------------------------------------------------------- time */

unsigned long c41_msecs_to_jiffies(unsigned int m)
{
	return msecs_to_jiffies(m);
}
C41_EXPORT(msecs_to_jiffies);

void c41_usleep_range(unsigned long min, unsigned long max)
{
	usleep_range(min, max);
}
C41_EXPORT(usleep_range);

struct c41_timeval { long tv_sec; long tv_usec; };

void c41_do_gettimeofday(struct c41_timeval *tv)
{
	struct timespec64 ts;

	ktime_get_real_ts64(&ts);
	tv->tv_sec = ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / 1000;
}
C41_EXPORT(do_gettimeofday);

void c41_getnstimeofday64(struct timespec64 *ts)
{
	ktime_get_real_ts64(ts);
}
C41_EXPORT(getnstimeofday64);

u32 c41_prandom_u32(void)
{
	return get_random_u32();
}
C41_EXPORT(prandom_u32);

/* inline preempt_enable() ends up here when a reschedule is pending */
void c41_preempt_schedule(void)
{
}
C41_EXPORT(preempt_schedule);

void c41__raw_spin_unlock(raw_spinlock_t *l)
{
	raw_spin_unlock(l);
}
C41_EXPORT(_raw_spin_unlock);

/* 4.1: const struct cpumask *const cpu_online_mask */
const struct cpumask *c41_cpu_online_mask;
C41_EXPORT(cpu_online_mask);

/* Only the address is expected to be used (comparisons against current). */
u8 c41_init_task[C41_SIZEOF_task_struct];
C41_EXPORT(init_task);

/* --------------------------------------------------------- user access */

/*
 * The old objects ran with set_fs(KERNEL_DS) when they wanted to feed
 * kernel buffers through their own ioctl path; there is no set_fs() now
 * and the patched get_fs() always says "user".  So a kernel address may
 * legitimately arrive here from the driver's internal callers.  It must
 * never be honoured for a request that came from user space: threads
 * that are inside a user-originated ioctl are tracked, and for them a
 * kernel address fails like any other bad user pointer.
 */
#define C41_MAX_USER_IOCTL 16
static struct task_struct *c41_user_ioctl[C41_MAX_USER_IOCTL];
static DEFINE_SPINLOCK(c41_user_ioctl_lock);

/* returns a slot to pass to c41_user_ioctl_exit(), or -EBUSY */
int c41_user_ioctl_enter(void)
{
	unsigned long fl;
	int i, slot = -EBUSY;

	spin_lock_irqsave(&c41_user_ioctl_lock, fl);
	for (i = 0; i < C41_MAX_USER_IOCTL; i++)
		if (!c41_user_ioctl[i]) {
			c41_user_ioctl[i] = current;
			slot = i;
			break;
		}
	spin_unlock_irqrestore(&c41_user_ioctl_lock, fl);
	return slot;
}

void c41_user_ioctl_exit(int slot)
{
	unsigned long fl;

	spin_lock_irqsave(&c41_user_ioctl_lock, fl);
	c41_user_ioctl[slot] = NULL;
	spin_unlock_irqrestore(&c41_user_ioctl_lock, fl);
}

static bool c41_kernel_ptr_ok(void)
{
	unsigned long fl;
	bool ok = true;
	int i;

	if (in_interrupt())
		return true;
	spin_lock_irqsave(&c41_user_ioctl_lock, fl);
	for (i = 0; i < C41_MAX_USER_IOCTL; i++)
		if (c41_user_ioctl[i] == current)
			ok = false;
	spin_unlock_irqrestore(&c41_user_ioctl_lock, fl);
	return ok;
}

unsigned long c41___copy_from_user(void *to, const void __user *from, unsigned long n)
{
	if ((unsigned long)from >= TASK_SIZE) {
		if (!c41_kernel_ptr_ok())
			return n;
		memcpy(to, (const void *)from, n);
		return 0;
	}
	return copy_from_user(to, from, n);
}
C41_EXPORT(__copy_from_user);

unsigned long c41___copy_to_user(void __user *to, const void *from, unsigned long n)
{
	if ((unsigned long)to >= TASK_SIZE) {
		if (!c41_kernel_ptr_ok())
			return n;
		memcpy((void *)to, from, n);
		return 0;
	}
	return copy_to_user(to, from, n);
}
C41_EXPORT(__copy_to_user);

/*
 * 4.1's wait_event() macros leave the wait entry's owner and wake
 * function to prepare_to_wait_event(); current kernels expect the caller
 * to have run init_wait_entry().  The entry and head layouts are the same.
 */
long c41_prepare_to_wait_event(struct wait_queue_head *wq, struct wait_queue_entry *we,
			       int state)
{
	we->private = current;
	we->func = autoremove_wake_function;
	return prepare_to_wait_event(wq, we, state);
}
C41_EXPORT(prepare_to_wait_event);

/* --------------------------------------------------------------- files */

struct file *c41_filp_open(const char *name, int flags, umode_t mode)
{
	return filp_open(name, flags, mode);
}
C41_EXPORT(filp_open);

int c41_filp_close(struct file *f, void *id)
{
	return filp_close(f, NULL);
}
C41_EXPORT(filp_close);

/* 4.1: int kernel_read(struct file *, loff_t offset, char *addr, unsigned long count) */
int c41_kernel_read(struct file *f, loff_t offset, char *addr, unsigned long count)
{
	return kernel_read(f, addr, count, &offset);
}
C41_EXPORT(kernel_read);

/* 4.1: ssize_t kernel_write(struct file *, const char *buf, size_t count, loff_t pos) */
ssize_t c41_kernel_write(struct file *f, const char *buf, size_t count, loff_t pos)
{
	return kernel_write(f, buf, count, &pos);
}
C41_EXPORT(kernel_write);

/* ------------------------------------------------------------- threads */

struct task_struct *c41_kthread_create_on_node(int (*fn)(void *), void *data,
					       int node, const char *fmt, ...)
{
	char name[TASK_COMM_LEN];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(name, sizeof(name), fmt, ap);
	va_end(ap);
	return kthread_create_on_node(fn, data, node, "%s", name);
}
C41_EXPORT(kthread_create_on_node);

int c41_send_sig_info(int sig, void *info, struct task_struct *p)
{
	return send_sig(sig, p, 1);
}
C41_EXPORT(send_sig_info);

int c41_call_usermodehelper(const char *path, char **argv, char **envp, int wait)
{
	return call_usermodehelper(path, argv, envp, wait);
}
C41_EXPORT(call_usermodehelper);

int c41___ipv6_addr_type(const struct in6_addr *a)
{
	return __ipv6_addr_type(a);
}
C41_EXPORT(__ipv6_addr_type);

/* ---------------------------------------------------------------- proc */

/*
 * /proc entries of the old objects are not created: their file_operations
 * and seq_file users assume 4.1 layouts.  They are diagnostics only.
 */
static int c41_fake_pde;

void *c41_proc_mkdir(const char *name, void *parent)
{
	return &c41_fake_pde;
}
C41_EXPORT(proc_mkdir);

void *c41_proc_create_data(const char *name, umode_t mode, void *parent,
			   const void *fops, void *data)
{
	return &c41_fake_pde;
}
C41_EXPORT(proc_create_data);

void c41_remove_proc_entry(const char *name, void *parent)
{
}
C41_EXPORT(remove_proc_entry);

#define C41_NEVER(name)							\
	long c41_##name(void)						\
	{								\
		WARN_ONCE(1, "c41shim: unexpected call to " #name "\n");	\
		return -ENOSYS;						\
	}								\
	C41_EXPORT(name)

C41_NEVER(PDE_DATA);
C41_NEVER(single_open);
C41_NEVER(seq_read);
C41_NEVER(seq_lseek);
C41_NEVER(seq_release);
C41_NEVER(seq_printf);
C41_NEVER(seq_puts);
C41_NEVER(generic_file_llseek);

/* ---------------------------------------------------------------- init */

/*
 * The stock driver was built for the vendor's "global coherency" kernel: it
 * allocates descriptor rings with kmalloc and posts receive buffers by plain
 * virt_to_phys(), with no cache maintenance, relying on the interconnect to
 * keep bus masters and CPU caches consistent.  Without that the radio reads
 * stale rings (receive halts with a descriptor protocol error).  Reproduce
 * the vendor boot-time setup:
 *   - normal memory outer-shareable, PRRR.NOSn = 0 (proc-v7-2level.S)
 *   - CCI-500 snooping on the CPU cluster interface
 *     (bcm_arm_setup.c: cci_coherent_enable())
 * The bus side (cache attribute on the WLAN UBUS masters) is done by
 * bcmbca_vpci.  glbcoh=0 turns this off.
 */
static int c41_glbcoh = 1;
module_param_named(glbcoh, c41_glbcoh, int, 0444);
static int c41_glbcoh_hp = -1;

#define CCI500_PHYS		0x81100000
#define CCI500_STATUS		0x000c
#define CCI500_SI_CPU_SNOOP	0x2000

static int c41_prrr_cpu(unsigned int cpu)
{
	unsigned long fl;
	u32 prrr;

	local_irq_save(fl);
	asm volatile("mrc p15, 0, %0, c10, c2, 0" : "=r" (prrr));
	if (prrr & 0xff000000) {
		asm volatile("mcr p15, 0, %0, c10, c2, 0" : : "r" (prrr & 0x00ffffff));
		isb();
		local_flush_tlb_all();
	}
	local_irq_restore(fl);
	return 0;
}

static void c41_glbcoh_enable(void)
{
	void __iomem *cci = ioremap(CCI500_PHYS, 0x3000);
	int n = 1000;

	c41_glbcoh_hp = cpuhp_setup_state(CPUHP_AP_ONLINE_DYN, "c41shim:prrr", c41_prrr_cpu, NULL);
	if (c41_glbcoh_hp < 0)
		pr_warn("c41shim: no CPU hotplug state (%d); later CPUs stay non-coherent\n",
			c41_glbcoh_hp);
	if (!cci) {
		pr_warn("c41shim: cannot map the CCI; DMA will not be coherent\n");
		return;
	}
	writel(readl(cci + CCI500_SI_CPU_SNOOP) | 1, cci + CCI500_SI_CPU_SNOOP);
	while ((readl(cci + CCI500_STATUS) & 1) && --n)
		udelay(10);
	pr_info("c41shim: global coherency on (CCI snoop_ctrl %08x)\n",
		readl(cci + CCI500_SI_CPU_SNOOP));
	iounmap(cci);
}

static int __init c41_init(void)
{
	if (c41_glbcoh) {
		/* only on the SoC whose registers these are */
		struct device_node *np = of_find_compatible_node(NULL, NULL, "brcm,bcm47622-vpci");

		if (np) {
			of_node_put(np);
			c41_glbcoh_enable();
		}
	}

	int i, r;

	/*
	 * The old objects have HZ, PAGE_OFFSET and the thread_info offsets
	 * compiled in.
	 */
	BUILD_BUG_ON(HZ != 1000);
	BUILD_BUG_ON(PAGE_OFFSET != 0xC0000000ul);
	BUILD_BUG_ON(offsetof(struct task_struct, thread_info) != 0);
	BUILD_BUG_ON(offsetof(struct thread_info, flags) != 0);
	BUILD_BUG_ON(offsetof(struct thread_info, preempt_count) != 4);
	BUILD_BUG_ON(offsetof(struct thread_info, cpu) != 8);
	BUILD_BUG_ON(THREAD_SIZE != 8192);
	BUILD_BUG_ON(sizeof(raw_spinlock_t) != 4);
	BUILD_BUG_ON(sizeof(struct mutex) > C41_SIZEOF_mutex);
	BUILD_BUG_ON(sizeof(struct semaphore) > C41_SIZEOF_semaphore);
	BUILD_BUG_ON(sizeof(struct completion) > C41_SIZEOF_completion);

	for (i = 0; i < ARRAY_SIZE(c41_kmalloc_caches); i++)
		c41_kmalloc_caches[i] = (void *)(C41_CACHE_TAG | i);
	c41_cpu_online_mask = cpu_online_mask;

	r = c41_nvram_init();
	if (r)
		return r;
	r = c41_net_init();
	if (r)
		c41_nvram_exit();
	return r;
}

static void __exit c41_exit(void)
{
	if (c41_glbcoh_hp >= 0)
		cpuhp_remove_state_nocalls(c41_glbcoh_hp);
	c41_net_exit();
	c41_nvram_exit();
	c41_shadow_exit();
}

module_init(c41_init);
module_exit(c41_exit);
MODULE_DESCRIPTION("Compatibility layer for Broadcom 4.1.52 vendor-kernel driver objects");
MODULE_LICENSE("GPL");
