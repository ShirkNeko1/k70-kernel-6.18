// SPDX-License-Identifier: GPL-2.0
/*
 *  fs/timerfd.c
 *
 *  Copyright (C) 2007  Davide Libenzi <davidel@xmailserver.org>
 *
 *
 *  Thanks to Thomas Gleixner for code reviews and useful comments.
 *
 */

#include <linux/alarmtimer.h>
#include <linux/file.h>
#include <linux/poll.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/sched.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/time.h>
#include <linux/hrtimer.h>
#include <linux/anon_inodes.h>
#include <linux/timerfd.h>
#include <linux/syscalls.h>
#include <linux/compat.h>
#include <linux/rcupdate.h>
#include <linux/time_namespace.h>

#include <trace/hooks/fs.h>
#ifdef CONFIG_XIAOMI_VERMEER
#include <linux/vermeer_diag.h>
#endif

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
#define CREATE_TRACE_POINTS
#include <trace/events/vermeer_timerfd.h>
#undef CREATE_TRACE_POINTS
#include <linux/suspend.h>

static atomic64_t vermeer_timerfd_seq = ATOMIC64_INIT(0);
#endif

struct timerfd_ctx {
	union {
		struct hrtimer tmr;
		struct alarm alarm;
	} t;
	ktime_t tintv;
	ktime_t moffs;
#ifdef CONFIG_XIAOMI_VERMEER
	ktime_t boot_offset;
#endif
	wait_queue_head_t wqh;
	u64 ticks;
	int clockid;
	short unsigned expired;
	short unsigned settime_flags;	/* to show in fdinfo */
	struct rcu_head rcu;
	struct list_head clist;
	spinlock_t cancel_lock;
	bool might_cancel;
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	/* Keep attribution across fd passing and tracing started after settime. */
	u64 cookie;
	pid_t creator;
	pid_t setter;
	int setter_fd;
	u32 setter_uid;
	u32 arm_seq;
	s64 armed_ms;
	s64 delay_ms;
#endif
};

static LIST_HEAD(cancel_list);
static DEFINE_SPINLOCK(cancel_lock);

static inline bool isalarm(struct timerfd_ctx *ctx)
{
	return ctx->clockid == CLOCK_REALTIME_ALARM ||
		ctx->clockid == CLOCK_BOOTTIME_ALARM;
}

/*
 * This gets called when the timer event triggers. We set the "expired"
 * flag, but we do not re-arm the timer (in case it's necessary,
 * tintv != 0) until the timer is accessed.
 */
static void timerfd_triggered(struct timerfd_ctx *ctx)
{
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	bool sample = pm_suspend_target_state == PM_SUSPEND_TO_IDLE;
	u64 cookie = ctx->cookie;
	s64 armed, delay, interval;
	u32 seq;
	int setter, fd, clock = ctx->clockid, creator = ctx->creator;
	u32 uid;
#endif
	unsigned long flags;

	spin_lock_irqsave(&ctx->wqh.lock, flags);
	ctx->expired = 1;
	ctx->ticks++;
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	armed = ctx->armed_ms;
	delay = ctx->delay_ms;
	interval = ktime_to_ms(ctx->tintv);
	seq = ctx->arm_seq;
	setter = ctx->setter;
	fd = ctx->setter_fd;
	uid = ctx->setter_uid;
	trace_vermeer_timerfd("fire", ctx->cookie, ctx->clockid, ctx->creator,
			      ctx->setter, ctx->setter_fd, ctx->ticks, ctx->tintv);
#endif
	wake_up_locked_poll(&ctx->wqh, EPOLLIN);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	/* Bracket synchronous epoll wakeup_source_activate on this CPU. */
	trace_vermeer_timerfd("notified", ctx->cookie, ctx->clockid, ctx->creator,
			      ctx->setter, ctx->setter_fd, ctx->ticks, ctx->tintv);
#endif
	spin_unlock_irqrestore(&ctx->wqh.lock, flags);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	if (sample)
		pr_info_ratelimited("K70Timer: ms=%lld cookie=%llu clock=%d creator=%d setter=%d uid=%u fd=%d arm=%u armed_ms=%lld delay_ms=%lld interval_ms=%lld\n",
				    ktime_to_ms(ktime_get_boottime()), cookie, clock,
				    creator, setter, uid, fd, seq, armed, delay, interval);
#endif
}

static enum hrtimer_restart timerfd_tmrproc(struct hrtimer *htmr)
{
	struct timerfd_ctx *ctx = container_of(htmr, struct timerfd_ctx,
					       t.tmr);
	timerfd_triggered(ctx);
	return HRTIMER_NORESTART;
}

static void timerfd_alarmproc(struct alarm *alarm, ktime_t now)
{
	struct timerfd_ctx *ctx = container_of(alarm, struct timerfd_ctx,
					       t.alarm);
	timerfd_triggered(ctx);
}

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
/* Caller holds the alarm base lock. Never take the timerfd waitqueue lock. */
u64 vermeer_alarm_owner(struct alarm *alarm, int *setter, u32 *uid)
{
	struct timerfd_ctx *ctx;

	if (alarm->function != timerfd_alarmproc)
		return 0;
	ctx = container_of(alarm, struct timerfd_ctx, t.alarm);
	*setter = READ_ONCE(ctx->setter);
	*uid = READ_ONCE(ctx->setter_uid);
	return ctx->cookie;
}
#endif

#if defined(CONFIG_XIAOMI_VERMEER) && defined(CONFIG_SUSPEND)
/* Called with wqh.lock held. Leave armed timers and pending cancels alone. */
static bool timerfd_rebase_sleep(struct timerfd_ctx *ctx, ktime_t moffs)
{
	ktime_t boot;

	if (ctx->clockid != CLOCK_REALTIME || ctx->moffs == KTIME_MAX ||
	    !(ctx->settime_flags & TFD_TIMER_CANCEL_ON_SET) ||
	    hrtimer_get_expires(&ctx->t.tmr))
		return false;

	boot = ktime_mono_to_any(0, TK_OFFS_BOOT);
	if (!vermeer_timerfd_sleep_only(ktime_sub(moffs, ctx->moffs),
					ktime_sub(boot, ctx->boot_offset)))
		return false;

	ctx->moffs = moffs;
	ctx->boot_offset = boot;
	return true;
}
#endif

/*
 * Called when the clock was set to cancel the timers in the cancel
 * list. This will wake up processes waiting on these timers. The
 * wake-up requires ctx->ticks to be non zero, therefore we increment
 * it before calling wake_up_locked().
 */
static void timerfd_notify_clock_change(bool resume)
{
	ktime_t moffs = ktime_mono_to_real(0);
	struct timerfd_ctx *ctx;
	unsigned long flags;

	rcu_read_lock();
	list_for_each_entry_rcu(ctx, &cancel_list, clist) {
		if (!ctx->might_cancel)
			continue;
		spin_lock_irqsave(&ctx->wqh.lock, flags);
#if defined(CONFIG_XIAOMI_VERMEER) && defined(CONFIG_SUSPEND)
		if (resume && timerfd_rebase_sleep(ctx, moffs)) {
			spin_unlock_irqrestore(&ctx->wqh.lock, flags);
			continue;
		}
#endif
		if (ctx->moffs != moffs) {
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
			ktime_t old = ctx->moffs;
#endif
			ctx->moffs = KTIME_MAX;
			ctx->ticks++;
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
			trace_vermeer_timerfd(resume ? "resume_change" : "clock_change",
					      ctx->cookie, ctx->clockid,
					      ctx->creator, ctx->setter, ctx->setter_fd,
					      ctx->ticks, ctx->tintv);
			/* A pending cancellation uses a sentinel, not an offset. */
			if (resume)
				trace_vermeer_timerfd(old == KTIME_MAX ? "resume_repeat" : "resume_offsets",
						      ctx->cookie, ctx->clockid, ctx->creator,
						      ctx->setter, ctx->setter_fd,
						      old == KTIME_MAX ? 0 : ktime_sub(moffs, old),
						      ktime_sub(ktime_mono_to_any(0, TK_OFFS_BOOT),
								ctx->boot_offset));
#endif
			wake_up_locked_poll(&ctx->wqh, EPOLLIN);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
			trace_vermeer_timerfd("notified", ctx->cookie, ctx->clockid,
					      ctx->creator, ctx->setter, ctx->setter_fd,
					      ctx->ticks, ctx->tintv);
#endif
		}
		spin_unlock_irqrestore(&ctx->wqh.lock, flags);
	}
	rcu_read_unlock();
}

void timerfd_clock_was_set(void)
{
	timerfd_notify_clock_change(false);
}

static void timerfd_resume_work(struct work_struct *work)
{
	timerfd_notify_clock_change(true);
}

static DECLARE_WORK(timerfd_work, timerfd_resume_work);

/*
 * Invoked from timekeeping_resume(). Defer the actual update to work so
 * timerfd_clock_was_set() runs in task context.
 */
void timerfd_resume(void)
{
	schedule_work(&timerfd_work);
}

static void __timerfd_remove_cancel(struct timerfd_ctx *ctx)
{
	if (ctx->might_cancel) {
		ctx->might_cancel = false;
		spin_lock(&cancel_lock);
		list_del_rcu(&ctx->clist);
		spin_unlock(&cancel_lock);
	}
}

static void timerfd_remove_cancel(struct timerfd_ctx *ctx)
{
	spin_lock(&ctx->cancel_lock);
	__timerfd_remove_cancel(ctx);
	spin_unlock(&ctx->cancel_lock);
}

static bool timerfd_canceled(struct timerfd_ctx *ctx)
{
	if (!ctx->might_cancel || ctx->moffs != KTIME_MAX)
		return false;
	ctx->moffs = ktime_mono_to_real(0);
#ifdef CONFIG_XIAOMI_VERMEER
	ctx->boot_offset = ktime_mono_to_any(0, TK_OFFS_BOOT);
#endif
	return true;
}

static void timerfd_setup_cancel(struct timerfd_ctx *ctx, int flags)
{
	spin_lock(&ctx->cancel_lock);
	if ((ctx->clockid == CLOCK_REALTIME ||
	     ctx->clockid == CLOCK_REALTIME_ALARM) &&
	    (flags & TFD_TIMER_ABSTIME) && (flags & TFD_TIMER_CANCEL_ON_SET)) {
		if (!ctx->might_cancel) {
			ctx->might_cancel = true;
			spin_lock(&cancel_lock);
			list_add_rcu(&ctx->clist, &cancel_list);
			spin_unlock(&cancel_lock);
		}
	} else {
		__timerfd_remove_cancel(ctx);
	}
	spin_unlock(&ctx->cancel_lock);
}

static ktime_t timerfd_get_remaining(struct timerfd_ctx *ctx)
{
	ktime_t remaining;

	if (isalarm(ctx))
		remaining = alarm_expires_remaining(&ctx->t.alarm);
	else
		remaining = hrtimer_expires_remaining_adjusted(&ctx->t.tmr);

	return remaining < 0 ? 0: remaining;
}

static int timerfd_setup(struct timerfd_ctx *ctx, int flags,
			 const struct itimerspec64 *ktmr)
{
	enum hrtimer_mode htmode;
	ktime_t texp;
	int clockid = ctx->clockid;

	htmode = (flags & TFD_TIMER_ABSTIME) ?
		HRTIMER_MODE_ABS: HRTIMER_MODE_REL;

	texp = timespec64_to_ktime(ktmr->it_value);
	ctx->expired = 0;
	ctx->ticks = 0;
	ctx->tintv = timespec64_to_ktime(ktmr->it_interval);

	if (isalarm(ctx)) {
		alarm_init(&ctx->t.alarm,
			   ctx->clockid == CLOCK_REALTIME_ALARM ?
			   ALARM_REALTIME : ALARM_BOOTTIME,
			   timerfd_alarmproc);
	} else {
		hrtimer_setup(&ctx->t.tmr, timerfd_tmrproc, clockid, htmode);
		hrtimer_set_expires(&ctx->t.tmr, texp);
	}

	if (texp != 0) {
		if (flags & TFD_TIMER_ABSTIME)
			texp = timens_ktime_to_host(clockid, texp);
		if (isalarm(ctx)) {
			if (flags & TFD_TIMER_ABSTIME)
				alarm_start(&ctx->t.alarm, texp);
			else
				alarm_start_relative(&ctx->t.alarm, texp);
		} else {
			hrtimer_start(&ctx->t.tmr, texp, htmode);
		}

		if (timerfd_canceled(ctx))
			return -ECANCELED;
	}

	ctx->settime_flags = flags & TFD_SETTIME_FLAGS;
	return 0;
}

static int timerfd_release(struct inode *inode, struct file *file)
{
	struct timerfd_ctx *ctx = file->private_data;

	timerfd_remove_cancel(ctx);

	if (isalarm(ctx))
		alarm_cancel(&ctx->t.alarm);
	else
		hrtimer_cancel(&ctx->t.tmr);
	kfree_rcu(ctx, rcu);
	return 0;
}

static __poll_t timerfd_poll(struct file *file, poll_table *wait)
{
	struct timerfd_ctx *ctx = file->private_data;
	__poll_t events = 0;
	unsigned long flags;

	poll_wait(file, &ctx->wqh, wait);

	spin_lock_irqsave(&ctx->wqh.lock, flags);
	if (ctx->ticks)
		events |= EPOLLIN;
	spin_unlock_irqrestore(&ctx->wqh.lock, flags);

	return events;
}

static ssize_t timerfd_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
	struct file *file = iocb->ki_filp;
	struct timerfd_ctx *ctx = file->private_data;
	ssize_t res;
	u64 ticks = 0;

	if (iov_iter_count(to) < sizeof(ticks))
		return -EINVAL;

	spin_lock_irq(&ctx->wqh.lock);
	if (file->f_flags & O_NONBLOCK || iocb->ki_flags & IOCB_NOWAIT)
		res = -EAGAIN;
	else
		res = wait_event_interruptible_locked_irq(ctx->wqh, ctx->ticks);

	/*
	 * If clock has changed, we do not care about the
	 * ticks and we do not rearm the timer. Userspace must
	 * reevaluate anyway.
	 */
	if (timerfd_canceled(ctx)) {
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
		trace_vermeer_timerfd("consume_cancel", ctx->cookie, ctx->clockid,
				      ctx->creator, ctx->setter, ctx->setter_fd,
				      ctx->ticks, ctx->tintv);
#endif
		ctx->ticks = 0;
		ctx->expired = 0;
		res = -ECANCELED;
	}

	if (ctx->ticks) {
		ticks = ctx->ticks;

		if (ctx->expired && ctx->tintv) {
			/*
			 * If tintv != 0, this is a periodic timer that
			 * needs to be re-armed. We avoid doing it in the timer
			 * callback to avoid DoS attacks specifying a very
			 * short timer period.
			 */
			if (isalarm(ctx)) {
				ticks += alarm_forward_now(
					&ctx->t.alarm, ctx->tintv) - 1;
				alarm_restart(&ctx->t.alarm);
			} else {
				ticks += hrtimer_forward_now(&ctx->t.tmr,
							     ctx->tintv) - 1;
				hrtimer_restart(&ctx->t.tmr);
			}
		}
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
		trace_vermeer_timerfd("consume", ctx->cookie, ctx->clockid, ctx->creator,
				      ctx->setter, ctx->setter_fd, ticks, ctx->tintv);
#endif
		ctx->expired = 0;
		ctx->ticks = 0;
	}
	spin_unlock_irq(&ctx->wqh.lock);
	if (ticks) {
		res = copy_to_iter(&ticks, sizeof(ticks), to);
		if (!res)
			res = -EFAULT;
	}
	return res;
}

#ifdef CONFIG_PROC_FS
static void timerfd_show(struct seq_file *m, struct file *file)
{
	struct timerfd_ctx *ctx = file->private_data;
	struct timespec64 value, interval;

	spin_lock_irq(&ctx->wqh.lock);
	value = ktime_to_timespec64(timerfd_get_remaining(ctx));
	interval = ktime_to_timespec64(ctx->tintv);
	spin_unlock_irq(&ctx->wqh.lock);

	seq_printf(m,
		   "clockid: %d\n"
		   "ticks: %llu\n"
		   "settime flags: 0%o\n"
		   "it_value: (%llu, %llu)\n"
		   "it_interval: (%llu, %llu)\n",
		   ctx->clockid,
		   (unsigned long long)ctx->ticks,
		   ctx->settime_flags,
		   (unsigned long long)value.tv_sec,
		   (unsigned long long)value.tv_nsec,
		   (unsigned long long)interval.tv_sec,
		   (unsigned long long)interval.tv_nsec);
}
#else
#define timerfd_show NULL
#endif

#ifdef CONFIG_CHECKPOINT_RESTORE
static long timerfd_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct timerfd_ctx *ctx = file->private_data;
	int ret = 0;

	switch (cmd) {
	case TFD_IOC_SET_TICKS: {
		u64 ticks;

		if (copy_from_user(&ticks, (u64 __user *)arg, sizeof(ticks)))
			return -EFAULT;
		if (!ticks)
			return -EINVAL;

		spin_lock_irq(&ctx->wqh.lock);
		if (!timerfd_canceled(ctx)) {
			ctx->ticks = ticks;
			wake_up_locked_poll(&ctx->wqh, EPOLLIN);
		} else
			ret = -ECANCELED;
		spin_unlock_irq(&ctx->wqh.lock);
		break;
	}
	default:
		ret = -ENOTTY;
		break;
	}

	return ret;
}
#else
#define timerfd_ioctl NULL
#endif

static const struct file_operations timerfd_fops = {
	.release	= timerfd_release,
	.poll		= timerfd_poll,
	.read_iter	= timerfd_read_iter,
	.llseek		= noop_llseek,
	.show_fdinfo	= timerfd_show,
	.unlocked_ioctl	= timerfd_ioctl,
};

SYSCALL_DEFINE2(timerfd_create, int, clockid, int, flags)
{
	int ufd;
	struct timerfd_ctx *ctx;
	struct file *file;
	char file_name_buf[32];

	/* Check the TFD_* constants for consistency.  */
	BUILD_BUG_ON(TFD_CLOEXEC != O_CLOEXEC);
	BUILD_BUG_ON(TFD_NONBLOCK != O_NONBLOCK);

	if ((flags & ~TFD_CREATE_FLAGS) ||
	    (clockid != CLOCK_MONOTONIC &&
	     clockid != CLOCK_REALTIME &&
	     clockid != CLOCK_REALTIME_ALARM &&
	     clockid != CLOCK_BOOTTIME &&
	     clockid != CLOCK_BOOTTIME_ALARM))
		return -EINVAL;

	if ((clockid == CLOCK_REALTIME_ALARM ||
	     clockid == CLOCK_BOOTTIME_ALARM) &&
	    !capable(CAP_WAKE_ALARM))
		return -EPERM;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	init_waitqueue_head(&ctx->wqh);
	spin_lock_init(&ctx->cancel_lock);
	ctx->clockid = clockid;
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	ctx->cookie = atomic64_inc_return(&vermeer_timerfd_seq);
	ctx->creator = current->tgid;
#endif

	if (isalarm(ctx))
		alarm_init(&ctx->t.alarm,
			   ctx->clockid == CLOCK_REALTIME_ALARM ?
			   ALARM_REALTIME : ALARM_BOOTTIME,
			   timerfd_alarmproc);
	else
		hrtimer_setup(&ctx->t.tmr, timerfd_tmrproc, clockid, HRTIMER_MODE_ABS);

	ctx->moffs = ktime_mono_to_real(0);
#ifdef CONFIG_XIAOMI_VERMEER
	ctx->boot_offset = ktime_mono_to_any(0, TK_OFFS_BOOT);
#endif

	ufd = get_unused_fd_flags(flags & TFD_SHARED_FCNTL_FLAGS);
	if (ufd < 0) {
		kfree(ctx);
		return ufd;
	}

	strscpy(file_name_buf, "[timerfd]", sizeof(file_name_buf));
	trace_android_vh_timerfd_create(file_name_buf, sizeof(file_name_buf));
	file = anon_inode_getfile_fmode(file_name_buf, &timerfd_fops, ctx,
			    O_RDWR | (flags & TFD_SHARED_FCNTL_FLAGS),
			    FMODE_NOWAIT);
	if (IS_ERR(file)) {
		put_unused_fd(ufd);
		kfree(ctx);
		return PTR_ERR(file);
	}

	fd_install(ufd, file);
	return ufd;
}

static int do_timerfd_settime(int ufd, int flags, 
		const struct itimerspec64 *new,
		struct itimerspec64 *old)
{
	struct timerfd_ctx *ctx;
	int ret;

	if ((flags & ~TFD_SETTIME_FLAGS) ||
		 !itimerspec64_valid(new))
		return -EINVAL;

	CLASS(fd, f)(ufd);
	if (fd_empty(f))
		return -EBADF;

	if (fd_file(f)->f_op != &timerfd_fops)
		return -EINVAL;

	ctx = fd_file(f)->private_data;

	if (isalarm(ctx) && !capable(CAP_WAKE_ALARM))
		return -EPERM;

	timerfd_setup_cancel(ctx, flags);

	/*
	 * We need to stop the existing timer before reprogramming
	 * it to the new values.
	 */
	for (;;) {
		spin_lock_irq(&ctx->wqh.lock);

		if (isalarm(ctx)) {
			if (alarm_try_to_cancel(&ctx->t.alarm) >= 0)
				break;
		} else {
			if (hrtimer_try_to_cancel(&ctx->t.tmr) >= 0)
				break;
		}
		spin_unlock_irq(&ctx->wqh.lock);

		if (isalarm(ctx))
			hrtimer_cancel_wait_running(&ctx->t.alarm.timer);
		else
			hrtimer_cancel_wait_running(&ctx->t.tmr);
	}

	/*
	 * If the timer is expired and it's periodic, we need to advance it
	 * because the caller may want to know the previous expiration time.
	 * We do not update "ticks" and "expired" since the timer will be
	 * re-programmed again in the following timerfd_setup() call.
	 */
	if (ctx->expired && ctx->tintv) {
		if (isalarm(ctx))
			alarm_forward_now(&ctx->t.alarm, ctx->tintv);
		else
			hrtimer_forward_now(&ctx->t.tmr, ctx->tintv);
	}

	old->it_value = ktime_to_timespec64(timerfd_get_remaining(ctx));
	old->it_interval = ktime_to_timespec64(ctx->tintv);

	/*
	 * Re-program the timer to the new value ...
	 */
	ret = timerfd_setup(ctx, flags, new);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
	WRITE_ONCE(ctx->setter, current->tgid);
	WRITE_ONCE(ctx->setter_uid, __kuid_val(current_uid()));
	ctx->setter_fd = ufd;
	if (!ret) {
		ctx->arm_seq++;
		ctx->armed_ms = ktime_to_ms(ktime_get_boottime());
		ctx->delay_ms = ktime_to_ms(timerfd_get_remaining(ctx));
	}
	trace_vermeer_timerfd(ret ? "cancel" :
			      flags & TFD_TIMER_ABSTIME ? "absolute" : "relative",
			      ctx->cookie, ctx->clockid, ctx->creator, ctx->setter,
			      ufd, timespec64_to_ktime(new->it_value), ctx->tintv);
#endif

	spin_unlock_irq(&ctx->wqh.lock);
	return ret;
}

static int do_timerfd_gettime(int ufd, struct itimerspec64 *t)
{
	struct timerfd_ctx *ctx;
	CLASS(fd, f)(ufd);

	if (fd_empty(f))
		return -EBADF;
	if (fd_file(f)->f_op != &timerfd_fops)
		return -EINVAL;
	ctx = fd_file(f)->private_data;

	spin_lock_irq(&ctx->wqh.lock);
	if (ctx->expired && ctx->tintv) {
		ctx->expired = 0;

		if (isalarm(ctx)) {
			ctx->ticks +=
				alarm_forward_now(
					&ctx->t.alarm, ctx->tintv) - 1;
			alarm_restart(&ctx->t.alarm);
		} else {
			ctx->ticks +=
				hrtimer_forward_now(&ctx->t.tmr, ctx->tintv)
				- 1;
			hrtimer_restart(&ctx->t.tmr);
		}
	}
	t->it_value = ktime_to_timespec64(timerfd_get_remaining(ctx));
	t->it_interval = ktime_to_timespec64(ctx->tintv);
	spin_unlock_irq(&ctx->wqh.lock);
	return 0;
}

SYSCALL_DEFINE4(timerfd_settime, int, ufd, int, flags,
		const struct __kernel_itimerspec __user *, utmr,
		struct __kernel_itimerspec __user *, otmr)
{
	struct itimerspec64 new, old;
	int ret;

	if (get_itimerspec64(&new, utmr))
		return -EFAULT;
	ret = do_timerfd_settime(ufd, flags, &new, &old);
	if (ret)
		return ret;
	if (otmr && put_itimerspec64(&old, otmr))
		return -EFAULT;

	return ret;
}

SYSCALL_DEFINE2(timerfd_gettime, int, ufd, struct __kernel_itimerspec __user *, otmr)
{
	struct itimerspec64 kotmr;
	int ret = do_timerfd_gettime(ufd, &kotmr);
	if (ret)
		return ret;
	return put_itimerspec64(&kotmr, otmr) ? -EFAULT : 0;
}

#ifdef CONFIG_COMPAT_32BIT_TIME
SYSCALL_DEFINE4(timerfd_settime32, int, ufd, int, flags,
		const struct old_itimerspec32 __user *, utmr,
		struct old_itimerspec32 __user *, otmr)
{
	struct itimerspec64 new, old;
	int ret;

	if (get_old_itimerspec32(&new, utmr))
		return -EFAULT;
	ret = do_timerfd_settime(ufd, flags, &new, &old);
	if (ret)
		return ret;
	if (otmr && put_old_itimerspec32(&old, otmr))
		return -EFAULT;
	return ret;
}

SYSCALL_DEFINE2(timerfd_gettime32, int, ufd,
		struct old_itimerspec32 __user *, otmr)
{
	struct itimerspec64 kotmr;
	int ret = do_timerfd_gettime(ufd, &kotmr);
	if (ret)
		return ret;
	return put_old_itimerspec32(&kotmr, otmr) ? -EFAULT : 0;
}
#endif
