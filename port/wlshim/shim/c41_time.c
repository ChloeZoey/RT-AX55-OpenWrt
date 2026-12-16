// SPDX-License-Identifier: GPL-2.0-only
/*
 * c41shim: timers, work items and tasklets.
 *
 * The old objects embed 4.1-layout timer_list / work_struct /
 * delayed_work / tasklet_struct in their own structures and initialise
 * parts of them inline.  Each one gets a current-kernel twin, found by
 * the old object's address.  Twins are never freed while the shim is
 * loaded: the old code gives no signal when it frees the containing
 * structure, and the same addresses are reused by the allocator.
 */
#include <linux/interrupt.h>
#include <linux/timer.h>
#include <linux/workqueue.h>
#include "c41.h"

/* -------------------------------------------------------------- timers */

struct c41_timer {
	struct c41_shadow sh;
	struct timer_list t;
	bool setup;
};

#define OT_PENDING(o)	O(o, void *, OF(timer_list, entry__next))

static void c41_timer_fire(struct timer_list *t)
{
	struct c41_timer *s = container_of(t, struct c41_timer, t);
	void *old = s->sh.old;
	void (*fn)(unsigned long) = O(old, void *, OF(timer_list, function));

	OT_PENDING(old) = NULL;
	if (fn)
		fn(O(old, unsigned long, OF(timer_list, data)));
}

static struct c41_timer *c41_timer_get(void *old)
{
	struct c41_timer *s = c41_shadow_get(old, C41_SH_TIMER, sizeof(*s), NULL);

	if (s && !s->setup) {
		timer_setup(&s->t, c41_timer_fire, 0);
		s->setup = true;
	}
	return s;
}

void c41_init_timer_key(void *old, unsigned int flags, const char *name, void *key)
{
	struct c41_timer *s = c41_shadow_find(old, C41_SH_TIMER);

	/* re-initialising memory that used to hold a live timer */
	if (s && s->setup)
		timer_delete(&s->t);
	OT_PENDING(old) = NULL;
}
C41_EXPORT(init_timer_key);

int c41_mod_timer(void *old, unsigned long expires)
{
	struct c41_timer *s = c41_timer_get(old);

	if (!s)
		return 0;
	O(old, unsigned long, OF(timer_list, expires)) = expires;
	OT_PENDING(old) = (void *)1;
	return mod_timer(&s->t, expires);
}
C41_EXPORT(mod_timer);

void c41_add_timer(void *old)
{
	c41_mod_timer(old, O(old, unsigned long, OF(timer_list, expires)));
}
C41_EXPORT(add_timer);

int c41_del_timer(void *old)
{
	struct c41_timer *s = c41_shadow_find(old, C41_SH_TIMER);
	int r = 0;

	if (s && s->setup)
		r = timer_delete(&s->t);
	OT_PENDING(old) = NULL;
	return r;
}
C41_EXPORT(del_timer);

int c41_del_timer_sync(void *old)
{
	struct c41_timer *s = c41_shadow_find(old, C41_SH_TIMER);
	int r = 0;

	if (s && s->setup)
		r = timer_delete_sync(&s->t);
	OT_PENDING(old) = NULL;
	return r;
}
C41_EXPORT(del_timer_sync);

/* ---------------------------------------------------------------- work */

struct c41_work {
	struct c41_shadow sh;
	struct work_struct w;
	bool setup;
};

struct c41_dwork {
	struct c41_shadow sh;
	struct delayed_work dw;
	bool setup;
};

/* bit 0 of work_struct.data is WORK_STRUCT_PENDING in 4.1 as well */
#define OW_DATA(o)	(&O(o, unsigned long, OF(work_struct, data)))

static void c41_work_run(void *old)
{
	void (*fn)(void *) = O(old, void *, OF(work_struct, func));

	clear_bit(0, OW_DATA(old));
	if (fn)
		fn(old);
}

static void c41_work_fn(struct work_struct *w)
{
	c41_work_run(container_of(w, struct c41_work, w)->sh.old);
}

static void c41_dwork_fn(struct work_struct *w)
{
	c41_work_run(container_of(to_delayed_work(w), struct c41_dwork, dw)->sh.old);
}

bool c41_queue_work_on(int cpu, struct workqueue_struct *wq, void *old)
{
	struct c41_work *s = c41_shadow_get(old, C41_SH_WORK, sizeof(*s), NULL);

	if (!s)
		return false;
	if (!s->setup) {
		INIT_WORK(&s->w, c41_work_fn);
		s->setup = true;
	}
	set_bit(0, OW_DATA(old));
	return queue_work_on(cpu, wq, &s->w);
}
C41_EXPORT(queue_work_on);

bool c41_queue_delayed_work_on(int cpu, struct workqueue_struct *wq, void *old,
			       unsigned long delay)
{
	struct c41_dwork *s = c41_shadow_get(old, C41_SH_DWORK, sizeof(*s), NULL);

	if (!s)
		return false;
	if (!s->setup) {
		INIT_DELAYED_WORK(&s->dw, c41_dwork_fn);
		s->setup = true;
	}
	set_bit(0, OW_DATA(old));
	return queue_delayed_work_on(cpu, wq, &s->dw, delay);
}
C41_EXPORT(queue_delayed_work_on);

bool c41_cancel_delayed_work_sync(void *old)
{
	struct c41_dwork *s = c41_shadow_find(old, C41_SH_DWORK);
	bool r = false;

	if (s && s->setup)
		r = cancel_delayed_work_sync(&s->dw);
	clear_bit(0, OW_DATA(old));
	return r;
}
C41_EXPORT(cancel_delayed_work_sync);

/* INIT_DELAYED_WORK stores this address in the embedded timer; never run */
void c41_delayed_work_timer_fn(unsigned long data)
{
	WARN_ONCE(1, "c41shim: old delayed_work timer fired directly\n");
}
C41_EXPORT(delayed_work_timer_fn);

/* ------------------------------------------------------------ tasklets */

struct c41_tasklet {
	struct c41_shadow sh;
	struct tasklet_struct t;
	bool setup;
};

#define OTL_STATE(o)	(&O(o, unsigned long, OF(tasklet_struct, state)))

static void c41_tasklet_fn(struct tasklet_struct *t)
{
	struct c41_tasklet *s = container_of(t, struct c41_tasklet, t);
	void *old = s->sh.old;
	void (*fn)(unsigned long) = O(old, void *, OF(tasklet_struct, func));

	/* 4.1 semantics: bit 0 SCHED, bit 1 RUN, count != 0 means disabled */
	if (test_and_set_bit(1, OTL_STATE(old))) {
		tasklet_schedule(&s->t);
		return;
	}
	if (atomic_read(&O(old, atomic_t, OF(tasklet_struct, count)))) {
		clear_bit(1, OTL_STATE(old));
		tasklet_schedule(&s->t);
		return;
	}
	clear_bit(0, OTL_STATE(old));
	if (fn)
		fn(O(old, unsigned long, OF(tasklet_struct, data)));
	clear_bit(1, OTL_STATE(old));
}

void c41___tasklet_schedule(void *old)
{
	struct c41_tasklet *s = c41_shadow_get(old, C41_SH_TASKLET, sizeof(*s), NULL);

	if (!s)
		return;
	if (!s->setup) {
		tasklet_setup(&s->t, c41_tasklet_fn);
		s->setup = true;
	}
	tasklet_schedule(&s->t);
}
C41_EXPORT(__tasklet_schedule);
