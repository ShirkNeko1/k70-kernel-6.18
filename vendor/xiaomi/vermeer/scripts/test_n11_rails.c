// SPDX-License-Identifier: GPL-2.0-only
/* Mock time and GPIO/regulator operations, run the driver's power transitions. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

typedef int64_t s64;
struct drm_panel { int unused; };
struct mipi_dsi_device { int mode_flags; };
struct mipi_dsi_multi_context {
	struct mipi_dsi_device *dsi;
	int accum_err;
};
struct drm_dsc_picture_parameter_set { int unused; };
struct n11_low_power {
	unsigned int requested, applied, ambient, applied_dbv;
	bool fod_normal, retry, blanking;
};
struct vermeer_n11 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct n11_low_power lp;
	s64 sleep_start, reset_start;
	unsigned int reset_overlap_us, prepare_us;
	bool quiescing, rails_held, hold_allowed, prepared, dsi_active, initial_bl_ready;
	bool lhbm_on, bl_initialized, em_32pulse, gamma_update_pending;
	bool aod_retained, rate_pending;
	unsigned int aod_session, aod_resumes, refresh_rate;
	unsigned int power_events, pending_lhbm, deferred_off, reused_rails, reuse_fallbacks;
};

static s64 now, reset_at, work_at;
static int votes, attempts, fail_sleep, fail_init, off_commands, rate_commands;
static bool suspending;

#define to_vermeer_n11(panel) ((struct vermeer_n11 *)(panel))
#define SYSTEM_RUNNING 1
#define system_state SYSTEM_RUNNING
#define pm_suspend_in_progress() suspending
#define PM_SUSPEND_TO_IDLE 1
#define pm_suspend_target_state suspending
#define USEC_PER_MSEC 1000
#define ktime_get() now
#define ktime_t s64
#define min_t(type, a, b) ((type)(a) < (type)(b) ? (a) : (b))
#define max_t(type, a, b) ((type)(a) > (type)(b) ? (a) : (b))
#define ktime_us_delta(a, b) ((a) - (b))
#define ktime_ms_delta(a, b) (ktime_us_delta(a, b) / 1000)
#define msleep(ms) (now += (ms) * 1000)
#define usleep_range(lo, hi) (now += (lo))
#define msecs_to_jiffies(ms) (ms)
#define mod_delayed_work(wq, work, delay) (work_at = now + 1000 * (delay))
#define schedule_delayed_work(...) ((void)0)
#define cancel_delayed_work_sync(work) ((void)0)
#define lockdep_assert_held(x) ((void)0)
#define mutex_lock(x) ((void)0)
#define mutex_unlock(x) ((void)0)
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define IS_ENABLED(x) 0
#define dev_info_ratelimited(...) ((void)0)
#define dev_warn(...) ((void)0)
#define dev_warn_ratelimited(...) ((void)0)
#define pr_err(...) ((void)0)
#define vermeer_ice_note(...) ((void)0)
#define gpiod_set_value_cansleep(gpio, val) (reset_at = now)
#define n11_aod_session_locked(ctx, active) ((ctx)->aod_session &= ~1U)
#define vermeer_n11_apply_refresh_rate(ctx) (rate_commands++, 0)
#define n11_apply_doze_locked(ctx) 0
#define n11_fod_locked(ctx, mode) 0
#define vermeer_n11_power_off(ctx) assert(--votes == 0)
#define vermeer_n11_power_on(ctx) (++votes == 1 ? 0 : -EINVAL)
#define vermeer_n11_reset(ctx) assert(votes == 1)
#define vermeer_n11_send_on_table(ctx) (attempts++, 0)
#define MIPI_DSI_MODE_LPM 1
#define mipi_dsi_dcs_set_display_off(dsi) (off_commands++, 0)
#define mipi_dsi_dcs_enter_sleep_mode(dsi) fail_sleep
#define mipi_dsi_dcs_exit_sleep_mode_multi(dsi) do { \
	if (attempts <= fail_init) (dsi)->accum_err = -EIO; \
} while (0)
#define mipi_dsi_usleep_range(dsi, lo, hi) do { \
	if (!(dsi)->accum_err) usleep_range(lo, hi); \
} while (0)
#define mipi_dsi_dcs_set_display_on_multi(dsi) ((void)0)
#define drm_dsc_pps_payload_pack(pps, dsc) ((void)(pps))
#define mipi_dsi_picture_parameter_set(dsi, pps) 0

static bool thermal_screen = true;
static void vermeer_thermal_screen(bool on) { thermal_screen = on; }

static bool aod_visible;
static void vermeer_panel_set_aod(bool visible) { aod_visible = visible; }

/* DRIVER */

static struct mipi_dsi_device host;

static struct vermeer_n11 lit(void)
{
	now = work_at = reset_at = attempts = fail_sleep = fail_init = 0;
	off_commands = rate_commands = 0;
	votes = 1;
	suspending = false;
	return (struct vermeer_n11) {
		.dsi = &host, .prepared = true, .dsi_active = true,
		.initial_bl_ready = true, .power_events = 1,
	};
}

static void blank(struct vermeer_n11 *ctx)
{
	thermal_screen = true;
	assert(!vermeer_n11_disable(&ctx->panel));
	assert(!thermal_screen);
	assert(!vermeer_n11_unprepare(&ctx->panel));
	assert(!ctx->dsi_active && !ctx->prepared);
}

int main(void)
{
	struct vermeer_n11 ctx = lit();

	blank(&ctx);
	assert(now == 20000 && votes == 1 && work_at == 120000);
	assert(ctx.rails_held && ctx.deferred_off == 1);
	now = work_at;
	n11_hold_timer_locked(&ctx);
	assert(reset_at == 120000 && work_at == 370000 && votes == 1);
	now += 50000;
	assert(!vermeer_n11_prepare(&ctx.panel));
	assert(reset_at == 120000 && ctx.reused_rails == 1 && votes == 1);
	assert(ctx.reset_overlap_us == 12000 && ctx.prepare_us == 168000);
	assert(!n11_finish_hold_locked(&ctx, false) && votes == 1);

	/* A second blank must not inherit credit from the previous reset. */
	ctx.dsi_active = true;
	blank(&ctx);
	assert(!ctx.reset_start);
	assert(!vermeer_n11_prepare(&ctx.panel));
	assert(!ctx.reset_overlap_us && ctx.prepare_us == 280000 && votes == 1);

	ctx = lit();
	blank(&ctx);
	assert(!vermeer_n11_prepare(&ctx.panel));
	assert(reset_at == 120000 && ctx.reused_rails == 1);
	assert(!ctx.reset_overlap_us && ctx.prepare_us == 280000);

	/* The timer ran early. Sleep In and the remaining reset time still apply. */
	ctx = lit();
	blank(&ctx);
	now = work_at - 2000;
	n11_hold_timer_locked(&ctx);
	assert(reset_at == 120000 && work_at == 370000);
	now += 5000;
	assert(!vermeer_n11_prepare(&ctx.panel));
	assert(ctx.reset_overlap_us == 5000 && ctx.prepare_us == 175000);

	/* A late worker cannot claim credit for the time before GPIO assertion. */
	ctx = lit();
	blank(&ctx);
	now += 150000;
	assert(!vermeer_n11_prepare(&ctx.panel));
	assert(reset_at == 170000 && !ctx.reset_overlap_us && ctx.prepare_us == 180000);

	ctx = lit();
	blank(&ctx);
	now = work_at;
	n11_hold_timer_locked(&ctx);
	ctx.quiescing = true;
	n11_hold_timer_locked(&ctx);
	assert(!votes && !ctx.rails_held && reset_at == 120000);

	ctx = lit();
	blank(&ctx);
	now = work_at;
	n11_hold_timer_locked(&ctx);
	now = work_at;
	n11_hold_timer_locked(&ctx);
	assert(!votes && !ctx.rails_held && reset_at == 120000);
	assert(!vermeer_n11_prepare(&ctx.panel) && votes == 1 && !ctx.reused_rails);

	ctx = lit();
	blank(&ctx);
	now = 370001; /* Timer expired but worker has not run yet. */
	assert(!vermeer_n11_prepare(&ctx.panel) && votes == 1 && !ctx.reused_rails);

	ctx = lit();
	blank(&ctx);
	ctx.quiescing = true;
	assert(!n11_finish_hold_locked(&ctx, false) && reset_at == 120000 && !votes);

	/* Sleep must preserve the displayed clock or the covered state.
	 * The next real OFF must still release all supplies.
	 */
	for (unsigned int mode = 1; mode <= 3; mode++) {
		ctx = lit();
		ctx.lp.requested = 2;
		ctx.lp.applied = mode;
		ctx.lp.ambient = mode == 3 ? 3 : mode == 2 ? 2073 : 3100;
		ctx.lp.applied_dbv = mode == 3 ? 0 : ctx.lp.ambient;
		aod_visible = mode != 3;
		ctx.aod_session = 23;
		ctx.refresh_rate = 90;
		ctx.rate_pending = true;
		suspending = true;
		thermal_screen = false;
		for (unsigned int i = 1; i <= 3; i++) {
			assert(!vermeer_n11_disable(&ctx.panel));
			assert(!vermeer_n11_unprepare(&ctx.panel));
			assert(ctx.aod_retained && !ctx.prepared && !ctx.dsi_active);
			assert(!vermeer_n11_prepare(&ctx.panel));
			assert(!ctx.aod_retained && ctx.prepared && !ctx.dsi_active);
			assert(!vermeer_n11_enable(&ctx.panel));
			assert(ctx.dsi_active && ctx.aod_resumes == i);
			assert(aod_visible == (mode != 3));
			assert(ctx.aod_session == 23 && ctx.lp.applied == mode);
			assert(ctx.lp.applied_dbv == (mode == 3 ? 0 : ctx.lp.ambient));
			assert(ctx.rate_pending && !rate_commands && !thermal_screen);
			assert(votes == 1 && !attempts && !off_commands && !work_at && !now);
		}
		suspending = false;
		blank(&ctx);
		assert(!votes && off_commands == 1 && !(ctx.aod_session & 1) && !aod_visible);
	}

	/* Unstable panels, ended sessions and FOD transitions must power off. */
	for (int i = 0; i < 7; i++) {
		ctx = lit();
		ctx.aod_session = i == 0 ? 2 : 1;
		ctx.lp.requested = 2;
		ctx.lp.applied = i == 1 ? 0 : 2;
		ctx.lp.retry = i == 2;
		ctx.lp.fod_normal = i == 3;
		ctx.lp.blanking = i == 4;
		ctx.lhbm_on = i == 5;
		ctx.pending_lhbm = i == 6;
		suspending = true;
		blank(&ctx);
		assert(!votes && !ctx.aod_retained && off_commands == 1);
	}

	/* A failed DRM resume must not leak or double-enable the supplies. */
	for (int i = 0; i < 2; i++) {
		ctx = lit();
		ctx.aod_session = 1;
		ctx.lp.requested = ctx.lp.applied = 2;
		aod_visible = true;
		suspending = true;
		assert(!vermeer_n11_disable(&ctx.panel));
		assert(!vermeer_n11_unprepare(&ctx.panel));
		assert(ctx.aod_retained && votes == 1);
		suspending = false;
		if (i == 0) {
			n11_drop_retained_locked(&ctx);
			n11_drop_retained_locked(&ctx);
			assert(!votes);
		} else {
			assert(!vermeer_n11_prepare(&ctx.panel));
			assert(votes == 1 && attempts == 1);
		}
		assert(!ctx.aod_retained && !ctx.lp.applied && !(ctx.aod_session & 1));
		assert(!aod_visible);
	}

	for (int i = 0; i < 6; ++i) {
		ctx = lit();
		ctx.lp.applied = i == 0;
		ctx.lhbm_on = i == 1;
		ctx.power_events = i != 2;
		suspending = i == 3;
		fail_sleep = i == 4 ? -EIO : 0;
		ctx.lp.retry = i == 5;
		blank(&ctx);
		assert(!work_at && !votes && reset_at == 120000);
	}

	for (int i = 1; i <= 2; ++i) {
		ctx = lit();
		blank(&ctx);
		now = work_at;
		n11_hold_timer_locked(&ctx);
		now += 20000;
		fail_init = i;
		assert(vermeer_n11_prepare(&ctx.panel) == (i == 1 ? 0 : -EIO));
		assert(ctx.reuse_fallbacks == 1 && attempts == 2 && !ctx.rails_held);
		assert(votes == (i == 1) && ctx.prepared == (i == 1));
		assert(!ctx.reset_overlap_us && !!ctx.prepare_us == (i == 1));
	}
	return 0;
}
