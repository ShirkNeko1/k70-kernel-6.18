// SPDX-License-Identifier: GPL-2.0-only
/* Host-only low power transition for Vermeer Kiwi. No MHICTRL writes. */
#include <linux/device.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/soc/qcom/vermeer_mhi.h>
#include <linux/soc/qcom/vermeer_pcie.h>
#include "internal.h"

static int fast_check(struct mhi_controller *ctrl, struct vermeer_mhi_snapshot *saved)
{
	struct mhi_event *event;

	if (!saved || !ctrl || !vermeer_pcie_is_kiwi_cnss(ctrl->cntrl_dev))
		return -ENODEV;
	if (irqs_disabled() || in_interrupt())
		return -EWOULDBLOCK;
	if (vermeer_pcie_rc0_blocked() || !vermeer_pcie_clocks_restored())
		return -ENOLINK;
	event = ctrl->mhi_event;
	if (!ctrl->mhi_ctxt || !ctrl->bhi || !event || !ctrl->total_ev_rings ||
	    event->data_type != MHI_ER_CTRL || event->offload_ev || event->cl_manage)
		return -EOPNOTSUPP;
	return 0;
}

static void fast_notify(struct mhi_controller *ctrl, enum mhi_callback reason)
{
	struct mhi_chan *chan;

	list_for_each_entry(chan, &ctrl->lpm_chans, node) {
		mutex_lock(&chan->mutex);
		if (chan->mhi_dev)
			mhi_notify(chan->mhi_dev, reason);
		mutex_unlock(&chan->mutex);
	}
}

static bool fast_busy(struct mhi_controller *ctrl)
{
	return atomic_read(&ctrl->pending_pkts) || atomic_read(&ctrl->dev_wake);
}

int vermeer_mhi_fast_suspend(struct mhi_controller *ctrl,
			     struct vermeer_mhi_snapshot *saved)
{
	enum mhi_pm_state pm;
	enum mhi_state original;
	int pending, wake;
	int ret = fast_check(ctrl, saved);

	if (ret)
		return ret;
	if (saved->controller || fast_busy(ctrl)) {
		pr_info("KiwiFast MHI early busy saved=%d pending=%d wake=%d\n",
			!!saved->controller, atomic_read(&ctrl->pending_pkts),
			atomic_read(&ctrl->dev_wake));
		return -EBUSY;
	}

	/* Allow an opportunistic M2 transition, but never force the device. */
	wait_event_timeout(ctrl->state_event,
			   READ_ONCE(ctrl->dev_state) == MHI_STATE_M2 ||
			   MHI_PM_IN_ERROR_STATE(READ_ONCE(ctrl->pm_state)),
			   msecs_to_jiffies(5));

	tasklet_disable(&ctrl->mhi_event->task);
	write_lock_irq(&ctrl->pm_lock);
	pm = ctrl->pm_state;
	original = ctrl->dev_state;
	pending = atomic_read(&ctrl->pending_pkts);
	wake = atomic_read(&ctrl->dev_wake);
	if (MHI_PM_IN_ERROR_STATE(pm) || ctrl->ee != MHI_EE_AMSS) {
		ret = -EIO;
		goto unlock;
	}
	/* Only accept unambiguous pairs. The device state encodes both. */
	if (fast_busy(ctrl) ||
	    !((pm == MHI_PM_M0 && ctrl->dev_state == MHI_STATE_M0) ||
	      (pm == MHI_PM_M2 && ctrl->dev_state == MHI_STATE_M2))) {
		ret = -EBUSY;
		goto unlock;
	}
	if ((pm == MHI_PM_M2 && mhi_tryset_pm_state(ctrl, MHI_PM_M0) != MHI_PM_M0) ||
	    mhi_tryset_pm_state(ctrl, MHI_PM_M3_ENTER) != MHI_PM_M3_ENTER ||
	    mhi_tryset_pm_state(ctrl, MHI_PM_M3) != MHI_PM_M3) {
		/* Still under the same write lock. No device transition occurred. */
		ctrl->pm_state = pm;
		ret = -EIO;
		goto unlock;
	}
	saved->state = ctrl->dev_state;
	saved->controller = ctrl;
	ctrl->dev_state = MHI_STATE_M3_FAST;
unlock:
	write_unlock_irq(&ctrl->pm_lock);
	tasklet_enable(&ctrl->mhi_event->task);
	mhi_irq_handler(0, ctrl->mhi_event);
	pr_info("KiwiFast MHI pm=%#x state=%u pending=%d wake=%d ret=%d\n",
		pm, original, pending, wake, ret);
	if (!ret)
		fast_notify(ctrl, MHI_CB_LPM_ENTER);
	return ret;
}
EXPORT_SYMBOL_GPL(vermeer_mhi_fast_suspend);

int vermeer_mhi_fast_resume(struct mhi_controller *ctrl,
			    struct vermeer_mhi_snapshot *saved)
{
	enum mhi_ee_type ee;
	int ret = fast_check(ctrl, saved);

	if (ret)
		return ret;
	if (saved->controller != ctrl || saved->failed ||
	    (saved->state != MHI_STATE_M0 && saved->state != MHI_STATE_M2))
		return -EINVAL;

	/* A reset or RDDM invalidates the snapshot. Never replay doorbells. */
	saved->failed = true;
	tasklet_disable(&ctrl->mhi_event->task);
	write_lock_irq(&ctrl->pm_lock);
	if (ctrl->pm_state != MHI_PM_M3 || ctrl->dev_state != MHI_STATE_M3_FAST ||
	    ctrl->ee != MHI_EE_AMSS) {
		ret = -EIO;
		goto unlock;
	}
	ee = mhi_get_exec_env(ctrl);
	if (ee != MHI_EE_AMSS) {
		ret = ee == MHI_EE_RDDM ? -EHOSTDOWN : -EIO;
		goto unlock;
	}

	/* Undo only our own host-side transition. Ordinary M3 needs M3_EXIT. */
	ctrl->dev_state = saved->state;
	ctrl->pm_state = saved->state == MHI_STATE_M0 ? MHI_PM_M0 : MHI_PM_M2;
	write_unlock_irq(&ctrl->pm_lock);

	if (saved->state == MHI_STATE_M0) {
		ret = mhi_pm_m0_transition(ctrl);
	} else {
		read_lock_bh(&ctrl->pm_lock);
		if (ctrl->pm_state == MHI_PM_M2) {
			ctrl->wake_get(ctrl, true);
			ctrl->wake_put(ctrl, true);
		} else {
			ret = -EIO;
		}
		read_unlock_bh(&ctrl->pm_lock);
	}
	goto out;

unlock:
	write_unlock_irq(&ctrl->pm_lock);
out:
	tasklet_enable(&ctrl->mhi_event->task);
	if (ret)
		return ret;
	mhi_irq_handler(0, ctrl->mhi_event);
	fast_notify(ctrl, MHI_CB_LPM_EXIT);
	*saved = (struct vermeer_mhi_snapshot){};
	return 0;
}
EXPORT_SYMBOL_GPL(vermeer_mhi_fast_resume);
