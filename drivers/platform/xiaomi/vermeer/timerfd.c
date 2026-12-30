// SPDX-License-Identifier: GPL-2.0-only
/* Attribute synchronous EPOLLWAKEUP activation without changing timer policy. */
#include <clocksource/arm_arch_timer.h>
#include <linux/init.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/timekeeping.h>
#include <linux/of.h>
#include <linux/suspend.h>
#include <linux/vermeer_diag.h>
#include <trace/events/vermeer_timerfd.h>
#include <trace/events/vermeer_timerfd_ws.h>

struct timer_origin {
	u64 cookie, when, tick;
	int clockid, creator, setter, fd;
	bool canceled, resume, offsets, repeat;
	s64 real_delta, boot_delta;
};

static DEFINE_PER_CPU(struct timer_origin, firing);
static DEFINE_RAW_SPINLOCK(origin_lock);
static struct timer_source {
	int id;
	unsigned long generation;
	struct timer_origin origin;
} sources[128];

/* timerfd holds wqh.lock with local IRQs off through wake_up_locked_poll().
 * Ignore arm/consume events; they do not bracket epoll notification.
 */
static void timer_event(void *unused, const char *phase, u64 cookie, int clockid,
			pid_t creator, pid_t setter, int fd, s64 value, s64 interval)
{
	struct timer_origin *o = this_cpu_ptr(&firing);
	bool resume = !strcmp(phase, "resume_change");
	bool canceled = resume || !strcmp(phase, "clock_change");

	if (canceled || !strcmp(phase, "fire"))
		*o = (struct timer_origin) {
			.cookie = cookie, .clockid = clockid, .creator = creator,
			.setter = setter, .fd = fd, .canceled = canceled, .resume = resume,
		};
	else if (o->cookie == cookie && o->resume &&
		 (!strcmp(phase, "resume_offsets") || !strcmp(phase, "resume_repeat"))) {
		o->repeat = !strcmp(phase, "resume_repeat");
		o->offsets = !o->repeat;
		o->real_delta = value;
		o->boot_delta = interval;
	} else if (!strcmp(phase, "notified"))
		o->cookie = 0;
}

static void timer_source_event(void *unused, int id, bool active, unsigned long gen)
{
	struct timer_source *s = &sources[(unsigned int)id % ARRAY_SIZE(sources)];
	unsigned long flags;

	raw_spin_lock_irqsave(&origin_lock, flags);
	if (active) {
		s->id = id;
		s->generation = gen;
		s->origin = *this_cpu_ptr(&firing);
		s->origin.when = ktime_get_boottime_ns();
		s->origin.tick = arch_timer_read_counter();
	} else if (s->id == id && s->generation == gen) {
		s->origin.cookie = 0;
	}
	raw_spin_unlock_irqrestore(&origin_lock, flags);
}

/* A collision or an activation outside the poll callback is unattributed. */
void vermeer_timerfd_pending(int id, unsigned long gen)
{
	struct timer_source *s = &sources[(unsigned int)id % ARRAY_SIZE(sources)];
	struct timer_origin o = {};
	unsigned long flags;

	if (pm_suspend_target_state != PM_SUSPEND_TO_IDLE)
		return;
	raw_spin_lock_irqsave(&origin_lock, flags);
	if (s->id == id && s->generation == gen && s->origin.cookie)
		o = s->origin;
	raw_spin_unlock_irqrestore(&origin_lock, flags);
	if (!o.cookie) {
		pr_info_ratelimited("K70TimerPending: id=%d gen=%lu unknown\n", id, gen);
		return;
	}
	pr_info_ratelimited("K70TimerPending: id=%d gen=%lu cookie=%llu clock=%d creator=%d setter=%d fd=%d canceled=%d resume_work=%d tick=%llu age_ms=%llu offsets=%d repeat=%d real_delta_ns=%lld boot_delta_ns=%lld\n",
			    id, gen, o.cookie, o.clockid, o.creator, o.setter, o.fd,
			    o.canceled, o.resume, o.tick,
			    div_u64(ktime_get_boottime_ns() - o.when, NSEC_PER_MSEC),
			    o.offsets, o.repeat, o.real_delta, o.boot_delta);
}

static int __init vermeer_timer_init(void)
{
	int ret;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;
	ret = register_trace_vermeer_timerfd(timer_event, NULL);
	if (ret)
		return ret;
	ret = register_trace_vermeer_timerfd_ws(timer_source_event, NULL);
	if (ret)
		unregister_trace_vermeer_timerfd(timer_event, NULL);
	return ret;
}
late_initcall(vermeer_timer_init);
