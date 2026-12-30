// SPDX-License-Identifier: GPL-2.0-only
#include <linux/init.h>
#include <linux/irq.h>
#include <linux/percpu.h>
#include <clocksource/arm_arch_timer.h>
#include <linux/of.h>
#include <linux/suspend.h>
#include <linux/vermeer_diag.h>
#include <linux/vermeer_thermal.h>
#include "sleep-timeline.h"
#include <trace/events/power.h>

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
	unsigned long flags;

	raw_spin_lock_irqsave(&quiet_lock, flags);
	q = quiet;
	memset(&quiet, 0, sizeof(quiet));
	raw_spin_unlock_irqrestore(&quiet_lock, flags);
	pr_info("K70Time: ms=%lld attempt=1 off=%d zeros=%u first=%llu last=%llu first_ws=%s last_ws=%s\n",
		ktime_to_ms(ktime_get_boottime()), vermeer_screen_off(), q.count,
		q.first, q.last, q.first_name, q.last_name);
}
#endif

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_ARM_PSCI_CPUIDLE) && defined(CONFIG_QCOM_RPMH)
/* SM8550 cluster states in vermeer.dts. Observe the actual PSCI request,
 * including shallow cluster fallback. Never print in the idle callback.
 */
static DEFINE_PER_CPU(u64, cluster_entry);

static void vermeer_cluster_enter(void *unused, unsigned int cpu, unsigned int state,
				  bool s2idle)
{
	if (s2idle && (state == 0x41000044 || state == 0x4100c344))
		this_cpu_write(cluster_entry, arch_timer_read_counter());
}

static void vermeer_cluster_exit(void *unused, unsigned int cpu, unsigned int state,
				 bool s2idle)
{
	u64 start;

	if (!s2idle || (state != 0x41000044 && state != 0x4100c344))
		return;
	start = this_cpu_read(cluster_entry);
	this_cpu_write(cluster_entry, 0);
	if (start)
		vermeer_psci_return(cpu, state, start, arch_timer_read_counter());
}

static void __init vermeer_cluster_init(void)
{
	int ret;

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
#endif

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_IRQ_DOMAIN_HIERARCHY)
/* Report routing only. A wake IRQ on a PDC domain cannot attest to a
 * completed power sequence. Do not acknowledge or reprogram the IRQ.
 */
static void vermeer_wake_route(void)
{
	unsigned int irq = pm_wakeup_irq();
	struct irq_data *d;
	int pin = -1;

	rcu_read_lock();
	for (d = irq ? irq_get_irq_data(irq) : NULL; d; d = d->parent_data) {
		struct irq_chip *chip = irq_data_get_irq_chip(d);

		if (chip && chip->name && !strcmp(chip->name, "PDC")) {
			pin = d->hwirq;
			break;
		}
	}
	rcu_read_unlock();
	pr_info("K70WakeRoute: irq=%u pdc_pin=%d\n", irq, pin);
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
	return 0;
}

static void vermeer_restore_early(void)
{
	vermeer_wake_route();
	vermeer_dsp_s2idle(false);
	vermeer_xo_s2idle(false);
	vermeer_cn0_s2idle(false);
}

static const struct platform_s2idle_ops vermeer_s2idle_ops = {
	.prepare_late = vermeer_prepare_late,
	.restore_early = vermeer_restore_early,
};

static int __init vermeer_suspend_init(void)
{
	int ret;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;

	ret = register_trace_suspend_resume(vermeer_suspend_resume, NULL);
	if (ret)
		return ret;

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	ret = register_trace_wakeup_source_deactivate(vermeer_quiet, NULL);
	if (ret)
		pr_warn("K70Time: wakeup trace unavailable (%d)\n", ret);
#endif
	vermeer_cluster_init();
	s2idle_set_ops(&vermeer_s2idle_ops);
	return 0;
}
subsys_initcall(vermeer_suspend_init);
