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

/* Boot-only: never change a cached BCM vote mid-transition. */
static bool vermeer_allow_mc0_idle;
module_param_named(vermeer_allow_mc0_idle, vermeer_allow_mc0_idle, bool, 0655);
MODULE_PARM_DESC(vermeer_allow_mc0_idle,
		 "Allow an idle Vermeer MC0 sleep vote to reach zero");

static bool vermeer_allow_sh0_idle;
module_param_named(vermeer_allow_sh0_idle, vermeer_allow_sh0_idle, bool, 0655);
MODULE_PARM_DESC(vermeer_allow_sh0_idle,
		 "Allow an idle Vermeer SH0 sleep vote to reach zero");

static bool vermeer_allow_cn0_idle;
module_param_named(vermeer_allow_cn0_idle, vermeer_allow_cn0_idle, bool, 0655);
MODULE_PARM_DESC(vermeer_allow_cn0_idle,
		 "Allow an idle Vermeer CN0 sleep vote to reach zero");

static bool vermeer_allow_sn0_idle;
module_param_named(vermeer_allow_sn0_idle, vermeer_allow_sn0_idle, bool, 0655);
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
		raw_spin_unlock_irqrestore(&fabric_lock, flags);
		return;
	}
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
		!!(cn0_entry & CN0_SEEN), !vermeer_allow_cn0_idle,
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
		if (!vermeer_allow_cn0_idle && !strcmp(bcm->name, "CN0"))
			bcm->vote_y[sleep] = bcm->enable_mask;
		return;
	}

	idle = bcm->keepalive && !bcm->vote_x[sleep] && !bcm->vote_y[sleep];
	if (!strcmp(bcm->name, "MC0")) {
		/* A real DDR request must never be tagged as a synthetic floor. */
		bool floor = idle && !vermeer_allow_mc0_idle;

		WRITE_ONCE(mc_floor_voter, floor ? voter : NULL);
		if (floor)
			bcm->vote_y[sleep] = 1;
		return;
	}

	/* SN0 may idle only while the MC0 floor policy is enabled. */
	floor = idle && ((!vermeer_allow_sh0_idle && !strcmp(bcm->name, "SH0")) ||
			 ((!vermeer_allow_sn0_idle || vermeer_allow_mc0_idle) &&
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
