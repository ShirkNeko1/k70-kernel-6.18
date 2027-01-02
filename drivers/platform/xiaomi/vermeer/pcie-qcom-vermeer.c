// SPDX-License-Identifier: GPL-2.0-only
/* Xiaomi Vermeer RC0: LPASS PCIe DRV v1 over the ADSP GLINK edge. */
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/pci.h>
#include <linux/pm_runtime.h>
#include <linux/soc/qcom/vermeer_pcie.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/rpmsg.h>
#include <linux/suspend.h>
#include <linux/vermeer_alt_pstore.h>
#include <linux/vermeer_diag.h>

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
#define CREATE_TRACE_POINTS
#include <trace/events/vermeer_lpass.h>
#undef CREATE_TRACE_POINTS
#endif

#define PARF_LTSSM		0x1b0
#define LTSSM_EN		BIT(8)
#define PARF_PM_CTRL		0x20
#define PARF_REQ_NOT_ENTR_L1	BIT(5)
#define PARF_PM_STTS		0x24
#define PARF_IN_L1SS		BIT(8)
#define PARF_CLKREQ_OVERRIDE	0x2b0
#define CLKREQ_ENABLE		BIT(1)
#define CLKREQ_VALUE		BIT(3)

#define DRV_ENABLE		0xc0000000
#define DRV_DISABLE		0xc0000001
#define DRV_SLEEP		0xc0000005
#define DRV_WAKE		0xc0000006
#define DRV_ACK			0xa
#define DRV_CMD			0xc
#define DRV_TIMEOUT_MS		250

struct drv_header {
	__le16 major, minor, id, seq, reply, size;
	__le32 rc;
	u8 reserved[8];
};

struct drv_request {
	struct drv_header hdr;
	__le32 payload[4];
};

struct drv_reply {
	struct drv_header hdr;
	__le32 status;
};

static_assert(sizeof(struct drv_request) == 40);
static_assert(sizeof(struct drv_reply) == 28);

static bool auto_handoff = true;
module_param(auto_handoff, bool, 0600);
MODULE_PARM_DESC(auto_handoff, "Verify LPASS once per channel, then hand off eligible RC0 sleeps");

static unsigned int once;
module_param(once, uint, 0600);
MODULE_PARM_DESC(once, "Next Vermeer RC0 s2idle: 0 use automatic policy, 1 handshake, 2 handoff after handshake");

/* Serialize channel removal with requests. RX runs under the GLINK RX lock. */
static DEFINE_MUTEX(drv_lock);
static DEFINE_SPINLOCK(ack_lock);
static DECLARE_COMPLETION(ack);
static struct rpmsg_device *channel;
static u16 sequence;
static u16 expected;
static int result;
static bool pending;
static bool verified;
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
static u32 generation, session, serial, ticket;
static bool acknowledged, armed, wake_seen;
static bool fast_asleep;
static bool enable_first, probe_only;
static bool keep_clocks;
/* The fast PM package keeps only PIPE across LPASS handoff. */
static unsigned int keep_mask = IS_ENABLED(VERMEER_KIWI_FAST_PM) ? BIT(3) : 0;
static unsigned int keep_requested;

static int set_keep_mask(const char *val, const struct kernel_param *kp)
{
	unsigned int mask;
	int ret = kstrtouint(val, 0, &mask);

	if (ret)
		return ret;
	if (mask > 0xf)
		return -EINVAL;
	WRITE_ONCE(*(unsigned int *)kp->arg, mask);
	return 0;
}

static const struct kernel_param_ops keep_mask_ops = {
	.set = set_keep_mask,
	.get = param_get_uint,
};
module_param_cb(keep_mask, &keep_mask_ops, &keep_mask, 0600);
MODULE_PARM_DESC(keep_mask, "Fast WoW votes: RC AUX=1 PHY AUX=2 RCHNG=4 PIPE=8");
static struct phy *fast_phy;
module_param(keep_clocks, bool, 0600);
MODULE_PARM_DESC(keep_clocks, "Keep four local clock votes during Fast WoW");
module_param(enable_first, bool, 0600);
MODULE_PARM_DESC(enable_first, "Fast WoW only: ENABLE/DISABLE probe, always abort suspend");
#endif
static bool fault;
static struct device *owner;
static struct clk *votes[4];
static unsigned int votes_kept;

static int drv_rx(struct rpmsg_device *rpdev, void *data, int len, void *priv, u32 src)
{
	struct drv_reply reply;
	unsigned long flags;

	if (len != sizeof(reply))
		return -EMSGSIZE;
	memcpy(&reply, data, sizeof(reply));
	if (reply.hdr.major != cpu_to_le16(1) || reply.hdr.minor ||
	    reply.hdr.id != cpu_to_le16(DRV_ACK) || reply.hdr.rc ||
	    reply.hdr.size != cpu_to_le16(sizeof(reply.status)))
		return -EPROTO;

	spin_lock_irqsave(&ack_lock, flags);
	if (pending && rpdev == channel && le16_to_cpu(reply.hdr.reply) == expected) {
		result = reply.status ? -EREMOTEIO : 0;
		pending = false;
		complete(&ack);
	}
	spin_unlock_irqrestore(&ack_lock, flags);
	return 0;
}

/* RC0 only. The Kalama DT specifies the L1SS timeout in us, DRV uses ms. */
static int drv_send(u32 cmd, bool *submitted)
{
	struct drv_request msg = {
		.hdr.major = cpu_to_le16(1),
		.hdr.id = cpu_to_le16(DRV_CMD),
		.hdr.size = cpu_to_le16(sizeof(msg.payload)),
		.payload[0] = cpu_to_le32(cmd),
		.payload[2] = cpu_to_le32(cmd == DRV_SLEEP ? 5 : 0),
	};
	unsigned long flags;
	int ret, retry;
	bool sent;
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	u64 begin_ns = ktime_get_boottime_ns();
#endif

	lockdep_assert_held(&drv_lock);
	if (!channel)
		return -ENOTCONN;

	spin_lock_irqsave(&ack_lock, flags);
	reinit_completion(&ack);
	expected = sequence++;
	if (sequence == U16_MAX)
		sequence = 0;
	msg.hdr.seq = cpu_to_le16(expected);
	pending = true;
	result = -ETIMEDOUT;
	spin_unlock_irqrestore(&ack_lock, flags);

	for (retry = 0; ; retry++) {
		ret = rpmsg_trysend(channel->ept, &msg, sizeof(msg));
		if (ret != -EBUSY || retry == 5)
			break;
		usleep_range(5000, 5500);
	}
	sent = !ret;
	if (submitted)
		*submitted = sent;
	if (!ret)
		wait_for_completion_timeout(&ack, msecs_to_jiffies(DRV_TIMEOUT_MS));

	spin_lock_irqsave(&ack_lock, flags);
	pending = false;
	if (!ret)
		ret = result;
	spin_unlock_irqrestore(&ack_lock, flags);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (ticket) {
		trace_vermeer_lpass(ticket, cmd, ret);
		pr_info("KiwiFast %u LPASS cmd=%#x seq=%u sent=%d retry=%d ret=%d begin_ns=%llu end_ns=%llu\n",
			ticket, cmd, expected, sent, retry, ret, begin_ns, ktime_get_boottime_ns());
	}
#endif
	if (ret)
		dev_err(&channel->dev, "DRV cmd=%#x seq=%u failed: %d\n",
			cmd, expected, ret);
	return ret;
}

static int drv_probe(struct rpmsg_device *rpdev)
{
	struct device *edge = rpdev->dev.parent;
	const char *label;

	if (!edge || of_property_read_string(edge->of_node, "label", &label) ||
	    strcmp(label, "lpass"))
		return -ENODEV;

	guard(mutex)(&drv_lock);
	if (channel)
		return -EBUSY;
	channel = rpdev;
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	generation++;
#endif
	dev_info(&rpdev->dev, "Vermeer RC0 DRV channel ready\n");
	return 0;
}

static void drv_remove(struct rpmsg_device *rpdev)
{
	guard(mutex)(&drv_lock);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	WRITE_ONCE(fast_asleep, false);
#endif
	if (owner)
		fault = true;
	verified = false;
	channel = NULL;
}

static const struct rpmsg_device_id drv_ids[] = {
	{ .name = "pcie_drv" },
	{}
};

static struct rpmsg_driver vermeer_drv = {
	.drv.name = "vermeer-pcie-drv",
	.id_table = drv_ids,
	.probe = drv_probe,
	.remove = drv_remove,
	.callback = drv_rx,
};

static int __init vermeer_drv_init(void)
{
	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;
	return register_rpmsg_driver(&vermeer_drv);
}
late_initcall(vermeer_drv_init);

/*
 * Only the host's system PM callbacks touch the borrowed votes. Keep the
 * original OPP, config path, regulators and suppressible CLKREF vote.
 * GCC's PIPE mux returns to its PHY source when PIPE is enabled again.
 */
/*
 * Independent of owner (which tracks clock balancing) and fault (which
 * forbids another handoff). A missing remote ACK survives PM abort even
 * when all AP clocks and the link are back. Never retry votes blindly.
 */
static bool access_blocked;

/* IPCR is also used by modems. Only CNSS on the board's RC0 retains
 * these channels across its M3 transition in the regular suspend phase.
 */
bool vermeer_pcie_is_kiwi_cnss(struct device *dev)
{
	struct pci_dev *ep;

	if (!dev || !dev_is_pci(dev) || !of_machine_is_compatible("xiaomi,vermeer"))
		return false;
	ep = to_pci_dev(dev);
	return ep->vendor == PCI_VENDOR_ID_QCOM && ep->device == 0x1107 &&
	       !pci_domain_nr(ep->bus) && !strcmp(dev_driver_string(dev), "cnss_pci");
}
EXPORT_SYMBOL_GPL(vermeer_pcie_is_kiwi_cnss);

/*
 * WCN7850 patch/NVM download shares the radio with Kiwi. Keep a bound,
 * running WLAN out of runtime M3 through BT setup only. Do not bring up
 * WLAN on behalf of BT or hold a PCI lock across firmware loading.
 */
struct pci_dev *vermeer_bt_setup_begin(void)
{
	struct pci_dev *ep;
	unsigned long flags;
	bool running;
	int ret;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return NULL;
	ep = pci_get_domain_bus_and_slot(0, 1, PCI_DEVFN(0, 0));
	if (!ep)
		return NULL;
	if (!device_trylock(&ep->dev))
		goto put;
	if (!vermeer_pcie_is_kiwi_cnss(&ep->dev) || !device_is_bound(&ep->dev) ||
	    !pci_is_enabled(ep) || pci_channel_offline(ep) || vermeer_pcie_rc0_blocked())
		goto unlock;
	spin_lock_irqsave(&ep->dev.power.lock, flags);
	running = pm_runtime_enabled(&ep->dev) && ep->dev.power.runtime_auto;
	spin_unlock_irqrestore(&ep->dev.power.lock, flags);
	if (!running)
		goto unlock;
	ret = pm_runtime_resume_and_get(&ep->dev);
	dev_info(&ep->dev, "KiwiCoex BT setup runtime get=%d\n", ret);
	if (ret >= 0) {
		device_unlock(&ep->dev);
		return ep;
	}
unlock:
	device_unlock(&ep->dev);
put:
	pci_dev_put(ep);
	return NULL;
}
EXPORT_SYMBOL_GPL(vermeer_bt_setup_begin);

void vermeer_bt_setup_end(struct pci_dev *ep)
{
	if (!ep)
		return;
	pm_runtime_mark_last_busy(&ep->dev);
	pm_runtime_put_autosuspend(&ep->dev);
	dev_info(&ep->dev, "KiwiCoex BT setup runtime put\n");
	pci_dev_put(ep);
}
EXPORT_SYMBOL_GPL(vermeer_bt_setup_end);

bool vermeer_pcie_clocks_restored(void)
{
	return !smp_load_acquire(&access_blocked);
}

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
/* One RC0. No rpmsg device pointer escapes drv_lock. Keep armed set on
 * disconnect so the parent must abort rather than silently skipping DRV.
 */
static bool drv_current(u32 id)
{
	if (!id || id != ticket || session != generation || !channel ||
	    fault || owner || once || !auto_handoff)
		return false;

	/* The PM event check can disable itself on the first hit. */
	if (!wake_seen && pm_wakeup_pending())
		wake_seen = true;
	return !wake_seen;
}

/* Only gate an active RC0 transaction. HDD owns the PMO unwind. */
int vermeer_drv_wow_gate(bool after_ack)
{
	guard(mutex)(&drv_lock);
	if (ticket && (!drv_current(ticket) || acknowledged != after_ack))
		return -EAGAIN;
	return 0;
}
EXPORT_SYMBOL_GPL(vermeer_drv_wow_gate);

int vermeer_drv_prepare(u32 *id)
{
	guard(mutex)(&drv_lock);
	if (ticket || fault || owner || pm_wakeup_pending() ||
	    !vermeer_pcie_clocks_restored())
		return -EAGAIN;
	/* Only a clean, unowned RC may continue ordinary WoW without DRV. */
	if (!channel || once || !auto_handoff)
		return -EOPNOTSUPP;
	probe_only = READ_ONCE(enable_first);
	keep_requested = READ_ONCE(keep_mask);
	if (READ_ONCE(keep_clocks)) {
		if (keep_requested)
			return -EINVAL;
		keep_requested = 0xf;
	}
	if (probe_only && keep_requested)
		return -EINVAL;
	session = generation;
	ticket = ++serial ?: ++serial;
	*id = ticket;
	wake_seen = false;
	acknowledged = false;
	return 0;
}
EXPORT_SYMBOL_GPL(vermeer_drv_prepare);

u32 vermeer_drv_request(void)
{
	guard(mutex)(&drv_lock);
	return drv_current(ticket) && !acknowledged ? ticket : 0;
}
EXPORT_SYMBOL_GPL(vermeer_drv_request);

void vermeer_drv_ack(u32 id, u32 flags)
{
	bool valid;

	guard(mutex)(&drv_lock);
	/* PMO already checked the firmware reply. Report local acceptance. */
	valid = drv_current(id);
	if (valid)
		acknowledged = (flags & 0x30) == 0x30;
	pr_info("KiwiFast %u WoW flags=%#x ack=%d valid=%d wake_seen=%d\n",
		id, flags, valid && acknowledged, valid, id == ticket && wake_seen);
}
EXPORT_SYMBOL_GPL(vermeer_drv_ack);

int vermeer_drv_validate(u32 id, bool arm)
{
	guard(mutex)(&drv_lock);
	if (!drv_current(id) || !acknowledged)
		return -EAGAIN;
	if (arm)
		WRITE_ONCE(armed, true);
	return 0;
}
EXPORT_SYMBOL_GPL(vermeer_drv_validate);

void vermeer_drv_finish(u32 id)
{
	guard(mutex)(&drv_lock);
	if (ticket == id) {
		WRITE_ONCE(fast_asleep, false);
		WRITE_ONCE(armed, false);
		ticket = 0;
		acknowledged = false;
	}
}
EXPORT_SYMBOL_GPL(vermeer_drv_finish);

/* Lockless RPMh reader. Armed alone never proves LPASS accepted SLEEP. */
bool vermeer_fast_handoff(void)
{
	return READ_ONCE(fast_asleep);
}

bool vermeer_drv_armed(void)
{
	return READ_ONCE(armed);
}
#endif

static int drv_reclaim(struct device *dev, void __iomem *parf)
{
	int i, ret, err, clock_err = 0;
	u32 val;

	lockdep_assert_held(&drv_lock);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	WRITE_ONCE(fast_asleep, false);
#endif
	vermeer_pm_mark(VERMEER_PM_RC_WAKE);
	err = fault ? -ENOTCONN : drv_send(DRV_WAKE, NULL);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (fast_phy)
		vermeer_phy_votes(fast_phy, "wake");
#endif
	for (i = 0; i < ARRAY_SIZE(votes); i++) {
		if (votes_kept & BIT(i))
			continue;
		ret = clk_prepare_enable(votes[i]);
		if (ret) {
			dev_err(dev, "DRV clock %d restore failed: %d\n", i, ret);
			usleep_range(100, 200);
			ret = clk_prepare_enable(votes[i]);
			if (ret)
				clock_err = ret;
		}
	}

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (fast_phy) {
		vermeer_phy_votes(fast_phy, "reclaim");
		fast_phy = NULL;
	}
#endif
	/* Do not relinquish remote votes with local clocks still missing. */
	if (clock_err) {
		owner = NULL;
		return clock_err;
	}

	/* Do not turn an inaccessible PARF into a write of reserved bits.
	 * Verify the override is gone before releasing the remote votes.
	 */
	val = readl(parf + PARF_CLKREQ_OVERRIDE);
	if (val != U32_MAX && (val & CLKREQ_ENABLE)) {
		writel(val & ~CLKREQ_ENABLE, parf + PARF_CLKREQ_OVERRIDE);
		writel(val & ~(CLKREQ_ENABLE | CLKREQ_VALUE), parf + PARF_CLKREQ_OVERRIDE);
		val = readl(parf + PARF_CLKREQ_OVERRIDE);
	}
	if (val == U32_MAX || (val & CLKREQ_ENABLE)) {
		dev_err(dev, "RC0 CLKREQ override not restored: %#x\n", val);
		owner = NULL;
		return -EIO;
	}
	/* Keep the LPASS vote overlapping local clock startup. Only sample
	 * local PARF before DISABLE. 0x20 was stable in successful handoffs,
	 * not an architectural link-ready indication. Never gate DISABLE on it.
	 */
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (!err && vermeer_drv_armed()) {
		u32 first = val;
		int stable = 0;

		for (i = 0; i < 25; i++) {
			usleep_range(150, 200);
			val = readl(parf + PARF_CLKREQ_OVERRIDE);
			if (val == U32_MAX || (val & CLKREQ_ENABLE)) {
				owner = NULL;
				return -EIO;
			}
			stable = val == 0x20 ? stable + 1 : 0;
			if (stable == 2)
				break;
		}
		dev_info(dev, "KiwiRestore first=%#x last=%#x stts=%#x samples=%d votes=%u/%u/%u/%u\n",
			 first, val, readl(parf + PARF_PM_STTS), i < 25 ? i + 1 : 25,
			 __clk_get_enable_count(votes[0]), __clk_get_enable_count(votes[1]),
			 __clk_get_enable_count(votes[2]), __clk_get_enable_count(votes[3]));
	}
#endif
	if (vermeer_drv_armed())
		dev_info(dev, "KiwiFast clocks restored clkreq=%#x wake=%d\n", val, err);
	ret = fault ? -ENOTCONN : drv_send(DRV_DISABLE, NULL);
	owner = NULL;
	if (!err && !ret)
		smp_store_release(&access_blocked, false);
	return err ?: ret;
}

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
/* AP votes are still held. Never sample DBI or the endpoint here: a
 * config transaction can itself cause L1 exit. The local observation
 * budget is independent of the 5 ms sent to LPASS in DRV_SLEEP.
 */
static bool drv_fast_ready(void __iomem *parf, const char *stage, bool wait,
			   bool allow_active)
{
	ktime_t start = ktime_get();
	u32 ctrl = U32_MAX, stts = U32_MAX, req = U32_MAX, first = U32_MAX;
	const char *reason = "wake";
	unsigned int samples = 0;
	bool ready = false;
	u64 begin_ns = ktime_get_boottime_ns();
	u32 changed = 0, prev = 0;

	while (!pm_wakeup_pending()) {
		ctrl = readl(parf + PARF_PM_CTRL);
		stts = readl(parf + PARF_PM_STTS);
		req = readl(parf + PARF_CLKREQ_OVERRIDE);
		if (!samples++)
			first = stts;
		else
			changed |= prev ^ stts;
		prev = stts;
		if (ctrl == U32_MAX || stts == U32_MAX || req == U32_MAX) {
			reason = "invalid";
			break;
		}
		if (req & CLKREQ_ENABLE) {
			reason = "override";
			break;
		}
		if (ctrl & PARF_REQ_NOT_ENTR_L1) {
			reason = "l1-inhibit";
			break;
		}
		if (stts & PARF_IN_L1SS) {
			ready = !pm_wakeup_pending();
			if (ready)
				reason = "ready";
			break;
		}
		if (allow_active) {
			ready = !pm_wakeup_pending();
			reason = ready ? "probe-active" : "wake";
			break;
		}
		if (!wait || ktime_us_delta(ktime_get(), start) >= 1000) {
			reason = "no-l1ss";
			break;
		}
		usleep_range(50, 100);
	}
	pr_info("K70LinkEdge: ticket=%u stage=%s begin=%llu end=%llu changes=%#x samples=%u reason=%s ack=%d session=%u gen=%u\n",
		ticket, stage, begin_ns, ktime_get_boottime_ns(), changed, samples,
		reason, acknowledged, session, generation);
	pr_info("KiwiFast %u gate=%s reason=%s ctrl=%#x first=%#x stts=%#x clkreq=%#x samples=%u us=%lld\n",
		ticket, stage, reason, ctrl, first, stts, req, samples,
		ktime_us_delta(ktime_get(), start));
	if (!ready)
		pr_info("K70LinkFail: ticket=%u stage=%s wait=%d allow_active=%d sampled=%d l1ss=%d inhibit=%d override=%d\n",
			ticket, stage, wait, allow_active, !!samples,
			stts == U32_MAX ? -1 : !!(stts & PARF_IN_L1SS),
			ctrl == U32_MAX ? -1 : !!(ctrl & PARF_REQ_NOT_ENTR_L1),
			req == U32_MAX ? -1 : !!(req & CLKREQ_ENABLE));
	return ready;
}

/* No register access, vote changes or SLEEP while LPASS might own RC0.
 * Even a successful probe must unwind through the parent's abort path.
 */
static int drv_enable_probe(void __iomem *parf)
{
	bool submitted = false;
	int ret, undo = 0;

	if (!drv_current(ticket) || !acknowledged)
		return -EAGAIN;
	smp_store_release(&access_blocked, true);
	ret = drv_send(DRV_ENABLE, &submitted);
	if (submitted)
		undo = drv_send(DRV_DISABLE, NULL);
	verified = false;
	fault = ret || undo;
	if (!undo) {
		smp_store_release(&access_blocked, false);
		if (submitted)
			drv_fast_ready(parf, "returned", false, false);
	}
	pr_info("KiwiFast %u probe-only enable=%d submitted=%d disable=%d blocked=%d\n",
		ticket, ret, submitted, undo, !!undo);
	return undo ?: ret ?: -EAGAIN;
}
#endif

static bool drv_link_ready(void __iomem *parf, bool fast, const char *stage, bool wait)
{
	u32 val;

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (fast)
		return drv_fast_ready(parf, stage, wait, false);
#endif
	if (!vermeer_mc_in_m3() || pm_wakeup_pending())
		return false;
	val = readl(parf + PARF_PM_STTS);
	return val != U32_MAX && (val & PARF_IN_L1SS) &&
	       !(readl(parf + PARF_CLKREQ_OVERRIDE) & CLKREQ_ENABLE);
}

int vermeer_pcie_suspend(struct device *dev, void __iomem *parf,
			 struct phy *phy, struct clk *aux)
{
	unsigned int mode;
	bool submitted = false;
	bool fast = vermeer_drv_armed();
	int i, ret, undo;

	if (irqs_disabled() || (!READ_ONCE(once) && !READ_ONCE(auto_handoff))) {
		if (fast)
			dev_info(dev, "KiwiFast skip irq_off=%d auto=%d\n",
				 irqs_disabled(), READ_ONCE(auto_handoff));
		return 0;
	}

	guard(mutex)(&drv_lock);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (fast) {
		bool valid = drv_current(ticket);

		pr_info("KiwiFast %u check valid=%d ack=%d gen=%u/%u channel=%d fault=%d owner=%d once=%u auto=%d verified=%d aux=%d\n",
			ticket, valid, acknowledged, session, generation, !!channel,
			fault, !!owner, READ_ONCE(once), READ_ONCE(auto_handoff),
			verified, !!aux);
		if (!valid || !acknowledged)
			return -EAGAIN;
	}
#endif
	mode = xchg(&once, 0);
	if (!mode && READ_ONCE(auto_handoff))
		mode = verified ? 2 : 1;
	if (!mode || mode > 2 || fault || owner || !channel || !aux ||
	    (mode == 2 && !verified)) {
		if (fast)
			dev_info(dev, "KiwiFast skip policy mode=%u\n", mode);
		return 0;
	}
	if (!fast && !drv_link_ready(parf, false, "pre", true))
		return 0;

	votes[0] = aux;
	ret = vermeer_pcie_phy_clks(phy, &votes[1], &votes[2], &votes[3]);
	if (ret) {
		dev_warn(dev, "DRV PHY not ready: %d\n", ret);
		return 0;
	}

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (fast) {
		/* RC and QMP own separate handles to the same GCC AUX gate.
		 * Refuse the handoff if a different tree or an incomplete
		 * power-up would make the paired disable/enable unbalanced.
		 */
		if (votes[0] == votes[1] || !clk_is_match(votes[0], votes[1]) ||
		    __clk_get_enable_count(votes[0]) < 2 ||
		    !__clk_get_enable_count(votes[2]) || !__clk_get_enable_count(votes[3]))
			return -EAGAIN;
		pr_info("KiwiFast %u clock-count aux=%u phy_aux=%u rchng=%u pipe=%u probe=%d\n",
			ticket, __clk_get_enable_count(votes[0]),
			__clk_get_enable_count(votes[1]), __clk_get_enable_count(votes[2]),
			__clk_get_enable_count(votes[3]), probe_only);
		if (probe_only) {
			if (!drv_fast_ready(parf, "pre", false, true))
				return -EAGAIN;
			return drv_enable_probe(parf);
		}
	}
#endif
	if (fast && !drv_link_ready(parf, true, "pre", true))
		return 0;

enable:
	/* All child noirq config traffic has finished. GLINK uses IRQF_NO_SUSPEND. */
	smp_store_release(&access_blocked, true);
	ret = drv_send(DRV_ENABLE, &submitted);
	if (ret || mode == 1 || !drv_link_ready(parf, fast, "enabled", fast)) {
		/* An ACK timeout does not prove the request was not received. */
		undo = 0;
		if (submitted)
			undo = drv_send(DRV_DISABLE, NULL);
		/* A transport rejection sent nothing. Otherwise require an
		 * acknowledged DISABLE before the host can probe the link.
		 */
		if (!undo)
			smp_store_release(&access_blocked, false);
		fault = ret || undo;
		verified = !fault;
		dev_info(dev, "DRV handshake mode=%u enable=%d disable=%d\n",
			 mode, ret, undo);
		/* Prove both directions on a fresh channel before dropping
		 * votes. Repeat ENABLE only once, after the probe completed.
		 */
		if (fast && verified && mode == 1 &&
		    drv_link_ready(parf, fast, "probe", false)) {
			mode = 2;
			goto enable;
		}
		return ret ?: undo;
	}

	verified = true;
	owner = dev;
	vermeer_pm_mark(VERMEER_PM_RC_SLEEP);
	votes_kept = 0;
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	fast_phy = fast ? phy : NULL;
	votes_kept = fast ? keep_requested : 0;
	if (fast_phy)
		vermeer_phy_votes(fast_phy, "enabled");
#endif
	for (i = ARRAY_SIZE(votes) - 1; i >= 0; i--)
		if (!(votes_kept & BIT(i)))
			clk_disable_unprepare(votes[i]);
	if (fast)
		dev_info(dev, "KiwiFast clocks %s mask=0x%x\n",
			 votes_kept ? "retained" : "dropped", votes_kept);
	ret = drv_send(DRV_SLEEP, NULL);
	if (ret) {
		/* A failed suspend callback does not get a resume callback. */
		undo = drv_reclaim(dev, parf);
		fault = true;
		dev_err(dev, "DRV sleep failed: %d, rollback: %d\n", ret, undo);
		return ret;
	}
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	/* Child noirq checked MHI idle. Both L1SS gates and LPASS ACKs passed. */
	if (fast && ticket && acknowledged && session == generation &&
	    !pm_wakeup_pending())
		WRITE_ONCE(fast_asleep, true);
#endif
	dev_dbg(dev, "DRV RC0 handed to LPASS\n");
	return 0;
}

int vermeer_pcie_resume(struct device *dev, void __iomem *parf)
{
	int ret;

	guard(mutex)(&drv_lock);
	if (owner != dev)
		return 0;

	ret = drv_reclaim(dev, parf);
	if (ret)
		fault = true;
	dev_dbg(dev, "DRV RC0 reclaim: %d\n", ret);
	return ret;
}

/* DLLLA can remain asserted during retraining. It does not prove L0. */
static bool vermeer_link_ready(u16 status)
{
	return status != U16_MAX &&
	       (status & (PCI_EXP_LNKSTA_DLLLA | PCI_EXP_LNKSTA_LT)) ==
	       PCI_EXP_LNKSTA_DLLLA;
}

/* RC0 clocks are back, but QRTR must not see a half-trained link. */
int vermeer_pcie_check_link(struct device *dev, void __iomem *parf, void __iomem *status)
{
	u32 ctl;
	u16 val;
	int ret;

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (vermeer_drv_armed())
		dev_info(dev, "KiwiRestore post-disable lnk=%#x ltssm=%#x clkreq=%#x stts=%#x\n",
			 readw(status), readl(parf + PARF_LTSSM),
			 readl(parf + PARF_CLKREQ_OVERRIDE), readl(parf + PARF_PM_STTS));
#endif
	ret = readw_poll_timeout(status, val, vermeer_link_ready(val),
				 1000, 20000);
	if (!ret)
		return 0;

	/* Keep local clock votes on subsequent sleeps after a link fault. */
	guard(mutex)(&drv_lock);
	fault = true;
	val = readw(status);
	if (val == U16_MAX)
		return -ENODEV;

	if (vermeer_link_ready(val))
		return 0;

	/* Give ongoing training time to finish. Restart a stalled LTSSM
	 * once without asserting PERST or removing the radio's supplies.
	 */
	dev_warn_ratelimited(dev, "RC0 link slow lnk=%#x restart_ltssm=%d\n",
			     val, !(val & PCI_EXP_LNKSTA_LT));
	if (!(val & PCI_EXP_LNKSTA_LT)) {
		ctl = readl(parf + PARF_LTSSM);
		if (ctl == U32_MAX)
			return -ENODEV;
		writel(ctl & ~LTSSM_EN, parf + PARF_LTSSM);
		readl(parf + PARF_LTSSM);
		usleep_range(100, 200);
		writel(ctl | LTSSM_EN, parf + PARF_LTSSM);
	}
	ret = readw_poll_timeout(status, val, vermeer_link_ready(val),
				 1000, 100000);
	if (ret)
		dev_err_ratelimited(dev, "WLAN link still down after M3 (status %#x)\n", val);
	else
		dev_warn_ratelimited(dev, "WLAN link recovered after M3, disabling DRV handoff\n");
	return ret;
}
