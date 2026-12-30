// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2020-2021, The Linux Foundation. All rights reserved.
 */

#include <linux/device.h>
#include <linux/interconnect-provider.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/vermeer_diag.h>

#include "../internal.h"
#include "bcm-voter.h"

/* Parameter changes apply to later aggregations, never rewrite cached votes here. */
static bool vermeer_allow_mc0_idle;
module_param_named(vermeer_allow_mc0_idle, vermeer_allow_mc0_idle, bool, 0644);
MODULE_PARM_DESC(vermeer_allow_mc0_idle,
		 "Allow an idle Vermeer MC0 sleep vote to reach zero");

static bool vermeer_allow_sh0_idle;
module_param_named(vermeer_allow_sh0_idle, vermeer_allow_sh0_idle, bool, 0644);
MODULE_PARM_DESC(vermeer_allow_sh0_idle,
		 "Allow an idle Vermeer SH0 sleep vote to reach zero");

static bool vermeer_allow_cn0_idle;
module_param_named(vermeer_allow_cn0_idle, vermeer_allow_cn0_idle, bool, 0644);
MODULE_PARM_DESC(vermeer_allow_cn0_idle,
		 "Allow an idle Vermeer CN0 sleep vote to reach zero");

static bool vermeer_allow_sn0_idle;
module_param_named(vermeer_allow_sn0_idle, vermeer_allow_sn0_idle, bool, 0644);
MODULE_PARM_DESC(vermeer_allow_sn0_idle,
		 "Allow an idle Vermeer SN0 sleep vote only with MC0 floor");

/*
 * SM8550 has one MC0. Remember its voter across commits that only update
 * other BCMs. Other voters may commit concurrently under their own locks.
 */
static struct bcm_voter *mc_floor_voter;

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_INTERCONNECT_QCOM_BCM_VOTER_VERMEER)
/* Publish one value, without retaining any node pointers past the vote. */
#define CN0_SEEN	BIT_ULL(63)
#define CN0_TRUNCATED	BIT_ULL(62)
#define CN0_DEMAND	BIT_ULL(61)
#define CN0_NODES	GENMASK_ULL(60, 0)
static u64 cn0_latest;
static u64 cn0_entry;

static void vermeer_record_cn0(const struct qcom_icc_bcm *bcm)
{
	const int sleep = QCOM_ICC_BUCKET_SLEEP;
	u64 sample = CN0_SEEN;
	size_t i;

	if (bcm->vote_y[sleep]) {
		sample |= CN0_DEMAND;
		for (i = 0; i < bcm->num_nodes; i++) {
			const struct qcom_icc_node *node = bcm->nodes[i];

			if (!node->sum_avg[sleep] && !node->max_peak[sleep])
				continue;
			if (i >= 61) {
				sample |= CN0_TRUNCATED;
				break;
			}
			sample |= BIT_ULL(i);
		}
	}
	WRITE_ONCE(cn0_latest, sample);
}

/* ICC serializes aggregation with icc_bw_lock. Keep no pointers into paths. */
/* SH0 and SN0 each aggregate a single SM8550 node. Copy device names
 * under icc_bw_lock, never retain a request or dereference it in noirq.
 */
struct fabric_request {
	char device[48];
	u32 tag, avg, peak;
};

struct fabric_sample {
	struct fabric_request requests[4];
	unsigned int count, updates, votes;
	bool initial, init_bw, floor;
	u64 x, y;
};
static struct fabric_sample fabrics[2], prepared[2];
static DEFINE_RAW_SPINLOCK(fabric_lock);

/* The APPS MC0 on SM8550 has one EBI node. Copy the WAKE peak
 * owner under icc_bw_lock and correlate it with the next voter update.
 * A max tie is not evidence of a unique owner.
 */
struct mc_source {
	struct fabric_request owner, largest_avg;
	u64 avg_sum, sample_ns;
	u32 ties, init_peak, updates, voted, votes;
	u32 width, unit, buswidth, channels;
	u64 scale, peak, amc_x, amc_y, wake_x, wake_y, sleep_x, sleep_y;
};
static struct mc_source mc_latest, mc_entry;

static void sample_mc(struct icc_node *node, bool initial)
{
	struct fabric_request owner = {}, largest = {};
	u64 sum = 0;
	unsigned long flags;
	struct icc_req *r;
	u32 ties = 0;

	if (!initial) {
		hlist_for_each_entry(r, &node->req_list, req_node) {
			if (!r->enabled || (r->tag && !(r->tag & QCOM_ICC_TAG_WAKE)))
				continue;
			sum += r->avg_bw;
			if (r->avg_bw > largest.avg) {
				strscpy(largest.device, r->dev ? dev_name(r->dev) : "unknown");
				largest.avg = r->avg_bw;
				largest.peak = r->peak_bw;
				largest.tag = r->tag;
			}
			if (!r->peak_bw || r->peak_bw < owner.peak)
				continue;
			if (r->peak_bw == owner.peak) {
				ties++;
				continue;
			}
			ties = 1;
			strscpy(owner.device, r->dev ? dev_name(r->dev) : "unknown");
			owner.tag = r->tag;
			owner.avg = r->avg_bw;
			owner.peak = r->peak_bw;
		}
	}
	raw_spin_lock_irqsave(&fabric_lock, flags);
	mc_latest.owner = owner;
	mc_latest.largest_avg = largest;
	mc_latest.avg_sum = sum;
	mc_latest.sample_ns = ktime_get_boottime_ns();
	mc_latest.ties = ties;
	mc_latest.init_peak = node->init_peak;
	mc_latest.updates++;
	raw_spin_unlock_irqrestore(&fabric_lock, flags);
}

static void record_mc_vote(const struct qcom_icc_bcm *bcm)
{
	struct mc_source *m = &mc_latest;
	const struct qcom_icc_node *n;
	unsigned long flags;

	if (bcm->num_nodes != 1)
		return;
	n = bcm->nodes[0];
	raw_spin_lock_irqsave(&fabric_lock, flags);
	m->voted = m->updates;
	m->votes++;
	m->width = bcm->aux_data.width;
	m->unit = bcm->aux_data.unit;
	m->buswidth = n->buswidth;
	m->channels = n->channels;
	m->scale = bcm->vote_scale;
	m->peak = n->max_peak[QCOM_ICC_BUCKET_WAKE];
	m->amc_x = bcm->vote_x[QCOM_ICC_BUCKET_AMC];
	m->amc_y = bcm->vote_y[QCOM_ICC_BUCKET_AMC];
	m->wake_x = bcm->vote_x[QCOM_ICC_BUCKET_WAKE];
	m->wake_y = bcm->vote_y[QCOM_ICC_BUCKET_WAKE];
	m->sleep_x = bcm->vote_x[QCOM_ICC_BUCKET_SLEEP];
	m->sleep_y = bcm->vote_y[QCOM_ICC_BUCKET_SLEEP];
	raw_spin_unlock_irqrestore(&fabric_lock, flags);
}

static void sample_fabric(struct icc_node *node, bool initial, int id)
{
	struct fabric_sample *dst = &fabrics[id];
	struct fabric_request entries[4] = {};
	struct icc_req *r;
	unsigned int count = 0;
	unsigned long flags;

	hlist_for_each_entry(r, &node->req_list, req_node) {
		struct fabric_request *entry;

		if (initial || !r->enabled || !(r->avg_bw || r->peak_bw) ||
		    (r->tag && !(r->tag & QCOM_ICC_TAG_SLEEP)))
			continue;
		if (count++ >= ARRAY_SIZE(entries))
			continue;
		entry = &entries[count - 1];
		strscpy(entry->device, r->dev ? dev_name(r->dev) : "unknown");
		entry->tag = r->tag;
		entry->avg = r->avg_bw;
		entry->peak = r->peak_bw;
	}

	raw_spin_lock_irqsave(&fabric_lock, flags);
	memcpy(dst->requests, entries, sizeof(entries));
	dst->count = count;
	dst->initial = initial;
	dst->init_bw = node->init_avg || node->init_peak;
	dst->updates++;
	raw_spin_unlock_irqrestore(&fabric_lock, flags);
}

static void record_fabric_vote(struct qcom_icc_bcm *bcm, bool floor)
{
	struct fabric_sample *dst;
	unsigned long flags;

	if (!strcmp(bcm->name, "SH0"))
		dst = &fabrics[0];
	else if (!strcmp(bcm->name, "SN0"))
		dst = &fabrics[1];
	else
		return;
	raw_spin_lock_irqsave(&fabric_lock, flags);
	dst->x = bcm->vote_x[QCOM_ICC_BUCKET_SLEEP];
	dst->y = bcm->vote_y[QCOM_ICC_BUCKET_SLEEP];
	dst->floor = floor;
	dst->votes++;
	raw_spin_unlock_irqrestore(&fabric_lock, flags);
}

static void fabric_s2idle(bool entering)
{
	unsigned long flags;
	unsigned int i, j;

	if (entering) {
		raw_spin_lock_irqsave(&fabric_lock, flags);
		memcpy(prepared, fabrics, sizeof(prepared));
		mc_entry = mc_latest;
		raw_spin_unlock_irqrestore(&fabric_lock, flags);
		return;
	}
	pr_info("K70MCAvg: sample_ns=%llu updates=%u sum=%llu dev=%s tag=%#x avg=%u peak=%u\n",
		mc_entry.sample_ns, mc_entry.updates, mc_entry.avg_sum,
		mc_entry.avg_sum ? mc_entry.largest_avg.device : "none",
		mc_entry.largest_avg.tag, mc_entry.largest_avg.avg, mc_entry.largest_avg.peak);
	pr_info("K70MCSource: dev=%s tag=%#x avg=%u peak=%u ties=%u init=%u updates=%u voted=%u votes=%u\n",
		mc_entry.ties ? mc_entry.owner.device : "none", mc_entry.owner.tag,
		mc_entry.owner.avg, mc_entry.owner.peak, mc_entry.ties, mc_entry.init_peak,
		mc_entry.updates, mc_entry.voted, mc_entry.votes);
	pr_info("K70MCScale: peak=%llu width=%u bus=%u channels=%u scale=%llu unit=%u amc=%llu/%llu wake=%llu/%llu sleep_raw=%llu/%llu\n",
		mc_entry.peak, mc_entry.width, mc_entry.buswidth, mc_entry.channels,
		mc_entry.scale, mc_entry.unit, mc_entry.amc_x, mc_entry.amc_y,
		mc_entry.wake_x, mc_entry.wake_y, mc_entry.sleep_x, mc_entry.sleep_y);
	for (i = 0; i < ARRAY_SIZE(prepared); i++) {
		const struct fabric_sample *s = &prepared[i];
		const char *name = i ? "SN0" : "SH0";

		pr_info("K70Fabric: bcm=%s updates=%u votes=%u initial=%d init_bw=%d clients=%u x=%llu y=%llu floor=%d\n",
			name, s->updates, s->votes, s->initial, s->init_bw,
			s->count, s->x, s->y, s->floor);
		for (j = 0; j < s->count && j < ARRAY_SIZE(s->requests); j++) {
			const struct fabric_request *r = &s->requests[j];

			pr_info("K70Client: bcm=%s dev=%s tag=%#x avg=%u peak=%u\n",
				name, r->device, r->tag, r->avg, r->peak);
		}
	}
}

struct cn0_sources {
	u64 observed, initial, floor, clients;
};
static struct cn0_sources sources, saved;
static unsigned int cn0_votes, saved_votes;
static bool track_cn0;

#ifdef CONFIG_INTERCONNECT_QCOM_RPMH
void vermeer_icc_sample(struct icc_node *node, bool initial)
{
	struct qcom_icc_node *qn = node->data;
	struct icc_req *r;
	size_t i, j;
	u64 bit;
	bool client = false;

	if (!track_cn0 || node->provider->aggregate != qcom_icc_aggregate || !qn)
		return;
	for (i = 0; i < qn->num_bcms; i++) {
		struct qcom_icc_bcm *bcm = qn->bcms[i];

		if (!strcmp(bcm->name, "MC0")) {
			sample_mc(node, initial);
			continue;
		}
		if (!strcmp(bcm->name, "SH0") || !strcmp(bcm->name, "SN0")) {
			sample_fabric(node, initial, !strcmp(bcm->name, "SN0"));
			continue;
		}
		if (strcmp(bcm->name, "CN0"))
			continue;
		for (j = 0; j < bcm->num_nodes && j < 61; j++)
			if (bcm->nodes[j] == qn)
				goto found;
	}
	return;
found:
	bit = BIT_ULL(j);
	if (!initial) {
		hlist_for_each_entry(r, &node->req_list, req_node) {
			if (r->enabled && (r->avg_bw || r->peak_bw) &&
			    (!r->tag || (r->tag & QCOM_ICC_TAG_SLEEP))) {
				client = true;
				break;
			}
		}
	}
	WRITE_ONCE(sources.initial, (sources.initial & ~bit) | (initial ? bit : 0));
	WRITE_ONCE(sources.floor, (sources.floor & ~bit) |
		   ((node->init_avg || node->init_peak) ? bit : 0));
	WRITE_ONCE(sources.clients, (sources.clients & ~bit) | (client ? bit : 0));
	WRITE_ONCE(sources.observed, sources.observed | bit);
}
#endif

/* Serialized by platform s2idle. Do not acquire a voter lock in noirq. */
void vermeer_cn0_s2idle(bool entering)
{
	fabric_s2idle(entering);
	if (entering) {
		cn0_entry = READ_ONCE(cn0_latest);
		saved_votes = READ_ONCE(cn0_votes);
		saved.observed = READ_ONCE(sources.observed);
		saved.initial = READ_ONCE(sources.initial);
		saved.floor = READ_ONCE(sources.floor);
		saved.clients = READ_ONCE(sources.clients);
		return;
	}

	pr_info("K70ICC: votes=%u/%u observed=%#llx initial=%#llx init_bw=%#llx clients=%#llx\n",
		saved_votes, READ_ONCE(cn0_votes), saved.observed, saved.initial,
		saved.floor, saved.clients);
	pr_info("K70CN0: seen=%d floor=%d demand=%d nodes=%#llx truncated=%d\n",
		!!(cn0_entry & CN0_SEEN), !READ_ONCE(vermeer_allow_cn0_idle),
		!!(cn0_entry & CN0_DEMAND), cn0_entry & CN0_NODES,
		!!(cn0_entry & CN0_TRUNCATED));
}
#endif

static void vermeer_adjust_sleep(struct bcm_voter *voter, struct qcom_icc_bcm *bcm)
{
	const int sleep = QCOM_ICC_BUCKET_SLEEP;
	bool idle, floor;

	if (bcm->enable_mask) {
#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_INTERCONNECT_QCOM_BCM_VOTER_VERMEER)
		if (!strcmp(bcm->name, "CN0")) {
			vermeer_record_cn0(bcm);
			WRITE_ONCE(cn0_votes, cn0_votes + 1);
		}
#endif
		/* Preserve CN0's one-hot sleep request after ICC sync. */
		if (!READ_ONCE(vermeer_allow_cn0_idle) && !strcmp(bcm->name, "CN0"))
			bcm->vote_y[sleep] = bcm->enable_mask;
		return;
	}

	idle = bcm->keepalive && !bcm->vote_x[sleep] && !bcm->vote_y[sleep];
	if (!strcmp(bcm->name, "MC0")) {
		/* A real DDR request must never be tagged as a synthetic floor. */
		bool floor = idle && !READ_ONCE(vermeer_allow_mc0_idle);

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_INTERCONNECT_QCOM_BCM_VOTER_VERMEER)
		record_mc_vote(bcm);
#endif
		WRITE_ONCE(mc_floor_voter, floor ? voter : NULL);
		if (floor)
			bcm->vote_y[sleep] = 1;
		return;
	}

	/* SN0 may idle only while the MC0 floor policy is enabled. */
	floor = idle && ((!READ_ONCE(vermeer_allow_sh0_idle) && !strcmp(bcm->name, "SH0")) ||
			 ((!READ_ONCE(vermeer_allow_sn0_idle) || READ_ONCE(vermeer_allow_mc0_idle)) &&
			  !strcmp(bcm->name, "SN0")));
#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_INTERCONNECT_QCOM_BCM_VOTER_VERMEER)
	record_fabric_vote(bcm, floor);
#endif
	if (floor)
		bcm->vote_y[sleep] = 1;
}

static bool vermeer_use_sleep_cache(struct bcm_voter *voter)
{
	return READ_ONCE(mc_floor_voter) == voter;
}

static const struct bcm_voter_hook_ops vermeer_hooks = {
	.adjust_sleep = vermeer_adjust_sleep,
	.use_sleep_cache = vermeer_use_sleep_cache,
	.cache_sleep = vermeer_cache_mc_floor,
};

static int __init vermeer_bcm_init(void)
{
	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return -ENODEV;

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_INTERCONNECT_QCOM_BCM_VOTER_VERMEER)
	track_cn0 = true;
#endif
	return bcm_voter_register_hooks(&vermeer_hooks);
}
core_initcall(vermeer_bcm_init);

static void __exit vermeer_bcm_exit(void)
{
	bcm_voter_unregister_hooks(&vermeer_hooks);
}
module_exit(vermeer_bcm_exit);

MODULE_DESCRIPTION("Xiaomi Vermeer BCM sleep vote floors");
MODULE_LICENSE("GPL");
