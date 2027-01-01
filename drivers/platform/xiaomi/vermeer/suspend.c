// SPDX-License-Identifier: GPL-2.0-only
#include <linux/init.h>
#include <linux/irq.h>
#include <linux/math64.h>
#include <linux/sched.h>
#include <linux/irqdomain.h>
#include <linux/of_irq.h>
#include <linux/percpu.h>
#include <clocksource/arm_arch_timer.h>
#include <linux/of.h>
#include <linux/suspend.h>
#include <linux/vermeer_diag.h>
#include <linux/vermeer_thermal.h>
#include "sleep-timeline.h"
#include <trace/events/power.h>

static bool vermeer_sleep_clock __ro_after_init;

/* Sleep injection advances both offsets equally. A wall clock step does not. */
bool vermeer_timerfd_sleep_only(s64 real_delta, s64 boot_delta)
{
	return vermeer_sleep_clock && boot_delta > 0 && real_delta == boot_delta;
}

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
/* wakeup.c supplies the in-progress count in the low half of state.
 * Record only transitions to zero. Never print or sleep under a ws lock.
 */
struct quiet_period {
	u64 first, last;
	unsigned int count;
	char first_name[40], last_name[40];
};
static DEFINE_RAW_SPINLOCK(quiet_lock);
static struct quiet_period quiet;

/* A failed filesystem sync has no end trace. Report at the next attempt. */
struct early_wake {
	u64 start, first;
	const char *phase;
	char source[40];
	pid_t epoll_tgid;
	unsigned int failures;
	bool closed;
};
static struct early_wake early;

static void vermeer_activate(void *unused, const char *name, unsigned int state)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&quiet_lock, flags);
	if (early.phase && !early.closed && early.failures == READ_ONCE(suspend_stats.fail)) {
		if (!early.first) {
			early.first = ktime_get_boottime_ns();
			strscpy(early.source, name ?: "unknown");
		}
		/* eventpoll takes over the item's wake lock during delivery. */
		if (!early.epoll_tgid && name && !strcmp(name, "eventpoll") &&
		    in_task())
			early.epoll_tgid = current->tgid;
	}
	raw_spin_unlock_irqrestore(&quiet_lock, flags);
}

static void vermeer_early_phase(const char *action, bool start)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&quiet_lock, flags);
	if (early.phase && !early.closed && !early.first)
		early.phase = start ? action : "prepare";
	if (!start && !strcmp(action, "freeze_processes"))
		early.closed = true;
	raw_spin_unlock_irqrestore(&quiet_lock, flags);
}

static void vermeer_quiet(void *unused, const char *name, unsigned int state)
{
	unsigned long flags;
	u64 now;

	if ((state & 0xffff) || !vermeer_screen_off())
		return;
	raw_spin_lock_irqsave(&quiet_lock, flags);
	now = ktime_to_ms(ktime_get_boottime());
	if (!quiet.count++) {
		quiet.first = now;
		strscpy(quiet.first_name, name ?: "unknown");
	}
	quiet.last = now;
	strscpy(quiet.last_name, name ?: "unknown");
	raw_spin_unlock_irqrestore(&quiet_lock, flags);
}

void vermeer_screen_transition(bool on)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&quiet_lock, flags);
	memset(&quiet, 0, sizeof(quiet));
	raw_spin_unlock_irqrestore(&quiet_lock, flags);
	pr_info("K70Time: ms=%lld screen=%d\n", ktime_to_ms(ktime_get_boottime()), on);
}

static void vermeer_attempt(void)
{
	struct quiet_period q;
	struct early_wake prev;
	unsigned long flags;

	raw_spin_lock_irqsave(&quiet_lock, flags);
	prev = early;
	early = (struct early_wake) {
		.start = ktime_get_boottime_ns(),
		.phase = "entry",
		.failures = READ_ONCE(suspend_stats.fail),
	};
	q = quiet;
	memset(&quiet, 0, sizeof(quiet));
	raw_spin_unlock_irqrestore(&quiet_lock, flags);
	if (prev.phase && prev.failures != READ_ONCE(suspend_stats.fail))
		pr_info("K70Early: previous_ns=%llu phase=%s first=%s delta_us=%llu epoll_tgid=%d\n",
			prev.start, prev.phase, prev.first ? prev.source : "unknown",
			prev.first ? div_u64(prev.first - prev.start, 1000) : 0,
			prev.epoll_tgid);
	pr_info("K70Time: ms=%lld attempt=1 off=%d zeros=%u first=%llu last=%llu first_ws=%s last_ws=%s\n",
		ktime_to_ms(ktime_get_boottime()), vermeer_screen_off(), q.count,
		q.first, q.last, q.first_name, q.last_name);
}
#endif

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_ARM_PSCI_CPUIDLE) && defined(CONFIG_QCOM_RPMH)
/* SM8550 cluster states in vermeer.dts. Observe the actual PSCI request,
 * including shallow cluster fallback. Never print in the idle callback.
 */
struct cluster_stats {
	u64 begin;
	atomic64_t error_begin, error_end;
	atomic_t core, shallow, deep, other, runtime;
	atomic_t calls, failed, last_ret, last_error;
};
static DEFINE_PER_CPU(struct cluster_stats, cluster_stats);

static bool cluster_enabled __ro_after_init;

/* Capture the Linux PSCI entry result even if trace delivery or the
 * cache_lock pairing failed. No logging or sleeping on the idle path.
 */
void vermeer_psci_result(u32 state, int ret)
{
	struct cluster_stats *st = this_cpu_ptr(&cluster_stats);

	if (!cluster_enabled || state != 0x4100c344)
		return;
	atomic_set(&st->last_ret, ret);
	if (ret) {
		atomic64_set(&st->error_end, arch_timer_read_counter());
		atomic64_set(&st->error_begin, st->begin);
		atomic_set(&st->last_error, ret);
		atomic_inc(&st->failed);
	}
	atomic_inc(&st->calls);
}

static void vermeer_cluster_enter(void *unused, unsigned int cpu, unsigned int state,
				  bool s2idle)
{
	if (s2idle || pm_suspend_target_state == PM_SUSPEND_TO_IDLE)
		this_cpu_write(cluster_stats.begin, arch_timer_read_counter());
}

static void vermeer_cluster_exit(void *unused, unsigned int cpu, unsigned int state,
				 bool s2idle)
{
	struct cluster_stats *st = this_cpu_ptr(&cluster_stats);
	u64 start = st->begin;

	if (!start)
		return;
	st->begin = 0;
	if (!s2idle) {
		if (state == 0x41000044 || state == 0x4100c344)
			atomic_inc(&st->runtime);
		return;
	}
	if (state == 0x41000044 || state == 0x4100c344) {
		vermeer_psci_return(cpu, state, start, arch_timer_read_counter());
		atomic_inc(state == 0x41000044 ? &st->shallow : &st->deep);
	} else {
		atomic_inc(state == 0x40000004 ? &st->core : &st->other);
	}
}

/* Count returns independently of cache_lock and the final flush pairing.
 * The tracepoint does not supply firmware success or residency.
 */
static void vermeer_cluster_stats(bool report)
{
	unsigned int cpu;

	for_each_possible_cpu(cpu) {
		struct cluster_stats *st = per_cpu_ptr(&cluster_stats, cpu);
		int core = atomic_xchg(&st->core, 0);
		int shallow = atomic_xchg(&st->shallow, 0);
		int deep = atomic_xchg(&st->deep, 0);
		int other = atomic_xchg(&st->other, 0);
		int runtime = atomic_xchg(&st->runtime, 0);
		int calls = atomic_xchg(&st->calls, 0);
		int failed = atomic_xchg(&st->failed, 0);
		int last_error = atomic_xchg(&st->last_error, 0);

		if (report && failed)
			pr_info("K70PSCIError: cpu=%u ret=%d begin=%llu end=%llu\n",
				cpu, last_error, (u64)atomic64_read(&st->error_begin),
				(u64)atomic64_read(&st->error_end));
		if (report && calls)
			pr_info("K70PSCIResult: cpu=%u state=0x4100c344 calls=%d failed=%d last_ret=%d last_error=%d\n",
				cpu, calls, failed, atomic_read(&st->last_ret), last_error);
		if (report && (core || shallow || deep || other || runtime))
			pr_info("K70PSCIStats: cpu=%u core=%d shallow=%d deep=%d other=%d runtime_cluster=%d\n",
				cpu, core, shallow, deep, other, runtime);
	}
}

static void __init vermeer_cluster_init(void)
{
	int ret;

	cluster_enabled = true;
	ret = register_trace_psci_domain_idle_enter(vermeer_cluster_enter, NULL);
	if (!ret) {
		ret = register_trace_psci_domain_idle_exit(vermeer_cluster_exit, NULL);
		if (ret)
			unregister_trace_psci_domain_idle_enter(vermeer_cluster_enter, NULL);
	}
	if (ret)
		pr_warn("K70PSCI: trace unavailable (%d)\n", ret);
}
#else
static inline void vermeer_cluster_init(void) {}
static inline void vermeer_cluster_stats(bool report) {}
#endif

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_IRQ_DOMAIN_HIERARCHY)
/* Report routing only. A wake IRQ on a PDC domain cannot attest to a
 * completed power sequence. Do not acknowledge or reprogram the IRQ.
 */
static void vermeer_wake_route(void)
{
	unsigned int irq = pm_wakeup_irq();
	struct irq_data *d;
	struct device_node *arb = NULL;
	int pin = -1;

	rcu_read_lock();
	for (d = irq ? irq_get_irq_data(irq) : NULL; d; d = d->parent_data) {
		struct irq_chip *chip = irq_data_get_irq_chip(d);

		if (!chip || !chip->name)
			continue;
		if (d->domain && !strcmp(chip->name, "pmic_arb")) {
			arb = of_node_get(irq_domain_get_of_node(d->domain));
			break;
		}
		if (!strcmp(chip->name, "PDC")) {
			pin = d->hwirq;
			break;
		}
	}
	rcu_read_unlock();
	/* SPMI uses a chained handler, not irq_data.parent_data. */
	if (arb) {
		struct of_phandle_args args;
		int idx = of_property_match_string(arb, "interrupt-names", "periph_irq");

		if (idx >= 0 && !of_irq_parse_one(arb, idx, &args)) {
			if (args.args_count == 2 &&
			    of_device_is_compatible(args.np, "qcom,sm8550-pdc"))
				pin = args.args[0];
			of_node_put(args.np);
		}
		of_node_put(arb);
	}
	pr_info("K70WakeRoute: irq=%u pdc_pin=%d spmi=%d\n", irq, pin, !!arb);
}
#else
static inline void vermeer_wake_route(void) {}
#endif

/* machine_suspend brackets each retry, including a pending wakeup. */
static void vermeer_suspend_resume(void *unused, const char *action,
				   int val, bool start)
{
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (start && val == PM_SUSPEND_TO_IDLE && !strcmp(action, "suspend_enter"))
		vermeer_attempt();
	else if (!strcmp(action, "sync_filesystems") || !strcmp(action, "freeze_processes"))
		vermeer_early_phase(action, start);
#endif
	if (val == PM_SUSPEND_TO_IDLE && !strcmp(action, "machine_suspend"))
		vermeer_mc_window(start);
	else if (start && !strcmp(action, "console_resume_all"))
		vermeer_apm_thaw();
}

/* Clock and SMEM snapshots need process context, outside the tracepoint. */
static int vermeer_prepare_late(void)
{
	vermeer_cn0_s2idle(true);
	vermeer_xo_s2idle(true);
	vermeer_dsp_s2idle(true);
	vermeer_pdc_snapshot(true);
	vermeer_cluster_stats(false);
	return 0;
}

static void vermeer_restore_early(void)
{
	vermeer_pdc_snapshot(false);
	vermeer_wake_route();
	vermeer_dsp_s2idle(false);
	vermeer_xo_s2idle(false);
	vermeer_cn0_s2idle(false);
}

/* A sibling may return after restore_early. Drain after device resume. */
static void vermeer_suspend_end(void)
{
	vermeer_cluster_stats(true);
}

static const struct platform_s2idle_ops vermeer_s2idle_ops = {
	.end = vermeer_suspend_end,
	.prepare_late = vermeer_prepare_late,
	.restore_early = vermeer_restore_early,
};

static int __init vermeer_suspend_init(void)
{
	int ret;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;

	vermeer_sleep_clock = true;
	ret = register_trace_suspend_resume(vermeer_suspend_resume, NULL);
	if (ret)
		return ret;

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	ret = register_trace_wakeup_source_activate(vermeer_activate, NULL);
	if (ret)
		pr_warn("K70Time: activation trace unavailable (%d)\n", ret);
	ret = register_trace_wakeup_source_deactivate(vermeer_quiet, NULL);
	if (ret)
		pr_warn("K70Time: wakeup trace unavailable (%d)\n", ret);
#endif
	vermeer_cluster_init();
	s2idle_set_ops(&vermeer_s2idle_ops);
	return 0;
}
subsys_initcall(vermeer_suspend_init);
