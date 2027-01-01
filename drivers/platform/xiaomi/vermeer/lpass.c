// SPDX-License-Identifier: GPL-2.0-only
/* Kalama LPASS vote policy and ADSP sleep monitor. */
#include <clocksource/arm_arch_timer.h>
#include <linux/bitfield.h>
#include <linux/of.h>
#include <linux/soc/qcom/smem.h>
#include <linux/suspend.h>
#include <linux/vermeer_diag.h>
#include <linux/vermeer_lpass.h>

static bool lpass_fault;
static unsigned int lpass_step;

unsigned int vermeer_lpass_step(void)
{
	return pm_suspend_target_state == PM_SUSPEND_TO_IDLE ? READ_ONCE(lpass_step) : 0;
}

void vermeer_lpass_fault(void)
{
	WRITE_ONCE(lpass_fault, true);
	pr_err_ratelimited("K70LP vote failure, disabling automatic release until reboot\n");
}

bool vermeer_lpass_idle(void)
{
	return !READ_ONCE(lpass_fault) && vermeer_apm_quiesce();
}

/* Kalama ADSP sleepmon ABI, SMEM 624 and feature 2 of SMEM 634. */
struct k70_dsppm {
	u32 version, latency_us, timestamp;
	struct {
		u32 pid, active;
	} pd[5];
};

struct k70_sysmon {
	u32 core_clk, ab_lo, ab_hi, ib_lo, ib_hi, latency_us, ts_lo, ts_hi;
};

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
/* Kalama sysmon sleep_stats and sleep_stats_island have the same prefix. */
struct k70_dsp_sleep {
	u32 version, count;
	u64 entered, exited, ticks;
};

static int k70_read_sleep(unsigned int item, struct k70_dsp_sleep *out)
{
	struct k70_dsp_sleep check;
	size_t size;
	const void *p = qcom_smem_get(2, item, &size);

	if (IS_ERR_OR_NULL(p))
		return p ? PTR_ERR(p) : -ENODATA;
	if (size < sizeof(check))
		return -EMSGSIZE;
	memcpy(out, p, sizeof(check));
	/* Order the two reads of the DSP-owned record. */
	rmb();
	memcpy(&check, p, sizeof(check));
	return memcmp(out, &check, sizeof(check)) ? -EAGAIN : 0;
}
#endif

struct k70_dsp_sample {
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	struct k70_dsp_sleep sleep[2];
	int sleep_rc[2];
#endif
	u64 counter;
	struct k70_dsppm pm;
	struct k70_sysmon event;
	u32 event_version;
	int pm_rc, event_rc;
};

/* The s2idle loop and post-suspend notification run on the PM thread. */
static struct k70_dsp_sample k70_dsp[2];

static int k70_read_event(const u32 *p, size_t left, struct k70_dsp_sample *sample)
{
	unsigned int i;

	for (i = 0; i < 32 && left >= sizeof(*p); i++) {
		u32 header = READ_ONCE(*p);
		u32 len = FIELD_GET(GENMASK(27, 16), header);

		if (len < sizeof(*p) || len > left || !IS_ALIGNED(len, sizeof(*p)))
			return -EINVAL;
		if (header >> 28 == 2) {
			struct k70_sysmon check;

			if (len < sizeof(*p) + sizeof(check))
				return -EMSGSIZE;
			memcpy(&sample->event, p + 1, sizeof(check));
			/* Order the two snapshots of the DSP-owned record. */
			rmb();
			memcpy(&check, p + 1, sizeof(check));
			if (READ_ONCE(*p) != header ||
			    memcmp(&check, &sample->event, sizeof(check)))
				return -EAGAIN;
			sample->event_version = header & 0xffff;
			return 0;
		}
		left -= len;
		p += len / sizeof(*p);
	}
	return -ENOENT;
}

void vermeer_dsp_s2idle(bool entering)
{
	struct k70_dsp_sample *sample = &k70_dsp[!entering];
	struct k70_dsppm check;
	const void *p;
	size_t size;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return;

	memset(sample, 0, sizeof(*sample));
	sample->counter = arch_timer_read_counter();
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	sample->sleep_rc[0] = k70_read_sleep(606, &sample->sleep[0]);
	sample->sleep_rc[1] = k70_read_sleep(613, &sample->sleep[1]);
#endif
	p = qcom_smem_get(2, 624, &size);
	if (IS_ERR(p)) {
		sample->pm_rc = PTR_ERR(p);
	} else if (size < sizeof(check)) {
		sample->pm_rc = -EMSGSIZE;
	} else {
		memcpy(&sample->pm, p, sizeof(check));
		/* Order the two snapshots of the DSP-owned record. */
		rmb();
		memcpy(&check, p, sizeof(check));
		if (memcmp(&check, &sample->pm, sizeof(check)))
			sample->pm_rc = -EAGAIN;
	}
	p = qcom_smem_get(2, 634, &size);
	sample->event_rc = IS_ERR(p) ? PTR_ERR(p) : k70_read_event(p, size, sample);
}

/* Require the idle audio PD signature measured on Vermeer. */
static bool k70_lpass_eligible(void)
{
	struct k70_dsppm pm, check;
	const void *p;
	size_t size;
	u64 audio = 0;
	unsigned int i;

	if (READ_ONCE(lpass_fault))
		return false;
	p = qcom_smem_get(2, 624, &size);
	if (IS_ERR(p) || size < sizeof(pm))
		return false;
	memcpy(&pm, p, sizeof(pm));
	/* Reject a record changing under the AP. */
	rmb();
	memcpy(&check, p, sizeof(check));
	if (memcmp(&pm, &check, sizeof(pm)) || pm.version != 1 || pm.latency_us != U32_MAX)
		return false;
	for (i = 0; i < ARRAY_SIZE(pm.pd); i++)
		if ((pm.pd[i].pid & 0x7f) == 2)
			audio += pm.pd[i].active;

	return audio == 2;
}

static void k70_log_dsp(void)
{
	unsigned int i, j;

	for (i = 0; i < ARRAY_SIZE(k70_dsp); i++) {
		struct k70_dsp_sample *s = &k70_dsp[i];
		struct k70_sysmon *e = &s->event;
		u64 audio = 0, other = 0;

		if (!s->counter)
			continue;
		if (s->pm_rc)
			memset(&s->pm, 0, sizeof(s->pm));
		if (s->event_rc)
			memset(e, 0, sizeof(*e));
		for (j = 0; j < ARRAY_SIZE(s->pm.pd); j++) {
			u32 pid = s->pm.pd[j].pid;

			if ((pid & 0x7f) == 2)
				audio += s->pm.pd[j].active;
			else if (pid)
				other += s->pm.pd[j].active;
		}
		pr_info("K70DSP(%s): counter=%llu pm_rc=%d v=%u ts=%u latency=%u audio=%llu other=%llu event_rc=%d ev=%u ts64=%llu core=%u ab=%llu ib=%llu latency_ev=%u\n",
			i ? "exit" : "enter", s->counter, s->pm_rc, s->pm.version,
			s->pm.timestamp, s->pm.latency_us, audio, other, s->event_rc,
			s->event_version, (u64)e->ts_hi << 32 | e->ts_lo, e->core_clk,
			(u64)e->ab_hi << 32 | e->ab_lo, (u64)e->ib_hi << 32 | e->ib_lo,
			e->latency_us);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
		for (j = 0; j < ARRAY_SIZE(s->sleep); j++) {
			const struct k70_dsp_sleep *st = &s->sleep[j];

			if (s->sleep_rc[j]) {
				pr_info("K70DSPState: phase=%s item=%u err=%d\n",
					i ? "exit" : "enter", j ? 613 : 606, s->sleep_rc[j]);
				continue;
			}
			pr_info("K70DSPState: phase=%s item=%u counter=%llu count=%u entered=%llu exited=%llu ticks=%llu\n",
				i ? "exit" : "enter", j ? 613 : 606, s->counter,
				st->count, st->entered, st->exited, st->ticks);
		}
		if (!s->pm_rc && s->pm.version == 1)
			for (j = 0; j < ARRAY_SIZE(s->pm.pd); j++)
				if (s->pm.pd[j].active)
					pr_info("K70DSPClient: phase=%s slot=%u pd=%#x active=%u\n",
						i ? "exit" : "enter", j, s->pm.pd[j].pid & 0x7f,
						s->pm.pd[j].active);
#endif
		s->counter = 0;
	}
}

void vermeer_lpass_prepare(bool enable)
{
	WRITE_ONCE(lpass_step, enable && k70_lpass_eligible() ? 2 : 0);
	memset(k70_dsp, 0, sizeof(k70_dsp));
}

void vermeer_lpass_finish(void)
{
	WRITE_ONCE(lpass_step, 0);
	/* Also cover aborts that bypass the device resume tracepoint. */
	vermeer_apm_thaw();
	k70_log_dsp();
}
