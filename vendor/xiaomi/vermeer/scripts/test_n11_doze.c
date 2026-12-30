// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

#define max(a, b) ((a) > (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define lockdep_assert_held(x) ((void)0)
#define mutex_lock(x) ((void)0)
#define mutex_unlock(x) ((void)0)
#define sysfs_notify(...) ((void)0)
#define schedule_work(x) (queued++)
#define cancel_delayed_work(x) ((void)0)
#define mi_disp_notify_clients(...) ((void)0)
#define pr_info(...) ((void)0)
#define pr_emerg(...) ((void)0)
#define dev_dbg(...) ((void)0)
#define dev_err_ratelimited(...) ((void)0)
#define MIPI_DSI_MODE_LPM 1
#define N11_AOD_HOLD_MAX_MS 1500
#define mod_delayed_work(...) (restores++)
#define vermeer_n11_flush_gamma_update_locked(ctx) 0
#define vermeer_n11_apply_refresh_rate(ctx) 0
#define vermeer_n11_send_em_cycle_no51_locked(ctx, em) 0
#define mipi_dsi_dcs_set_display_brightness_large(dsi, bl) 0

static int sent, fail, restores, queued;
static int ws_active, ws_last_ms, ws_relax_calls;
struct wakeup_source { int unused; };
static struct wakeup_source mock_ws;
static void __pm_wakeup_event(struct wakeup_source *ws, unsigned int ms)
{
	assert(ws == &mock_ws && ms > 0 && ms <= N11_AOD_HOLD_MAX_MS);
	ws_active = 1;
	ws_last_ms = (int)ms;
}
static void __pm_relax(struct wakeup_source *ws)
{
	assert(ws == &mock_ws);
	ws_active = 0;
	ws_relax_calls++;
}
static unsigned char stream[1024];
static unsigned int length, last;

static void msleep(unsigned int delay)
{
	stream[last + 2] = delay;
}

#include "panel-xiaomi-vermeer-n11-doze.h"

struct mipi_dsi_device {
	unsigned long mode_flags;
};

struct vermeer_n11 {
	struct mipi_dsi_device *dsi;
	struct n11_low_power lp;
	bool dsi_active, lhbm_on, bl_initialized, gamma_update_pending, rate_pending;
	void *mi_dsi0_dev;
	struct wakeup_source *aod_ws;
	u16 aod_peak_dbv;
	u32 aod_session, last_bl, lhbm_mode, doze_changes, doze_errors, pending_lhbm, power_events;
};

static int record(bool lp, u8 dt, const u8 *data, size_t len)
{
	if (++sent == fail)
		return -EIO;
	assert(length + 4 + len <= sizeof(stream));
	last = length;
	stream[length++] = lp;
	stream[length++] = dt;
	stream[length++] = 0;
	stream[length++] = len;
	while (len--)
		stream[length++] = *data++;
	return 0;
}

static int n11_tx(struct vermeer_n11 *ctx, const struct n11_packet *seq,
		  size_t count, bool lp)
{
	for (size_t i = 0; i < count; i++)
		if (record(lp, seq[i].type, seq[i].data, seq[i].len))
			return -EIO;
	return 0;
}

static int vermeer_n11_dsi_write_hs(struct mipi_dsi_device *dsi, u8 dt,
				    const u8 *buf, size_t len)
{
	return record(false, dt, buf, len);
}

static bool thermal_screen = true;
static void vermeer_thermal_screen(bool on) { thermal_screen = on; }

static bool aod_visible;
static void vermeer_panel_set_aod(bool visible) { aod_visible = visible; }

/* DRIVER */

static void dump(const char *name)
{
	printf("%s ", name);
	for (unsigned int i = 0; i < length; i++)
		printf("%02x", stream[i]);
	puts("");
	length = 0;
}

int main(void)
{
	struct mipi_dsi_device dsi = { .mode_flags = MIPI_DSI_MODE_LPM };
	struct vermeer_n11 ctx = { .dsi = &dsi, .aod_ws = &mock_ws };

	assert(n11_request(&ctx, N11_POWER, 4, false) == -EINVAL);
	assert(n11_request(&ctx, N11_BRIGHTNESS, 3, false) == -EINVAL);
	assert(n11_request(&ctx, N11_FOD_NORMAL, 2, false) == -EINVAL);
	assert(!n11_fod_locked(&ctx, MI_LHBM_ON_WHITE_1000NIT));
	assert(ctx.pending_lhbm == MI_LHBM_ON_WHITE_1000NIT && !sent);
	assert(!n11_fod_locked(&ctx, MI_LHBM_OFF_FINGER_UP));
	assert(!ctx.pending_lhbm && !sent);
	assert(!n11_request(&ctx, N11_POWER, N11_LP1, false));
	assert(ctx.power_events == 1);
	assert(!n11_apply_doze_locked(&ctx) && !sent && !aod_visible);
	ctx.dsi_active = true;
	assert(!n11_apply_doze_locked(&ctx));
	assert(!thermal_screen && aod_visible);
	dump("doze-lbm");
	assert(ctx.aod_session == 1);
	assert(n11_hold_locked(&ctx, 0, 500) == -EAGAIN);
	assert(n11_hold_locked(&ctx, 2, 500) == -EAGAIN);
	assert(n11_hold_locked(&ctx, 3, 500) == -EAGAIN);
	assert(n11_hold_locked(&ctx, 1, 1501) == -EINVAL);
	assert(!ws_active);
	assert(!n11_hold_locked(&ctx, 1, 838) && ws_active && ws_last_ms == 838);
	assert(!n11_hold_locked(&ctx, 1, 0) && !ws_active);
	assert(!n11_hold_locked(&ctx, 1, 600) && ws_active);
	assert(!n11_request(&ctx, N11_POWER, N11_OFF, false) && !ws_active);
	assert(n11_hold_locked(&ctx, 1, 500) == -EAGAIN);
	assert(!n11_request(&ctx, N11_POWER, N11_LP1, false));
	ctx.aod_session = 1;
	ctx.lp.blanking = false;
	ctx.lp.requested = N11_DOZE_LBM;
	assert(n11_ambient_locked(&ctx, 1, 4) == -EINVAL);
	assert(n11_ambient_locked(&ctx, 1, 340) == -EINVAL);
	assert(n11_ambient_locked(&ctx, 1, 4096) == -EINVAL);
	assert(n11_ambient_locked(&ctx, 1, 0x10000) == -EINVAL);
	assert(!n11_ambient_locked(&ctx, 1, 341) && !length);
	/* All visible codes, including changes inside one FOD profile. */
	for (u32 dbv = 342; dbv <= 4095; ++dbv) {
		int before = sent;

		assert(!n11_ambient_locked(&ctx, 1, dbv));
		assert(sent == before + 1 && ctx.lp.applied_dbv == dbv);
		assert(length == 11 && stream[0] == 1 && stream[1] == 0x39);
		assert(!stream[2] && stream[3] == 7 && stream[4] == 0x51);
		assert(!stream[5] && !stream[6] && !stream[7] && !stream[8]);
		assert((stream[9] << 8 | stream[10]) == dbv);
		length = 0;
		assert(!n11_ambient_locked(&ctx, 1, dbv) && !length);
	}
	fail = sent + 1;
	assert(n11_ambient_locked(&ctx, 1, 2218) == -EIO);
	assert(ctx.lp.retry && ctx.lp.applied_dbv == 4095 && aod_visible);
	fail = 0;
	assert(!n11_ambient_locked(&ctx, 1, 2218));
	assert(!ctx.lp.retry && ctx.lp.applied_dbv == 2218);
	assert(stream[length - 8] == 0x39 && stream[length - 2] == 0x65);
	length = 0;
	assert(!n11_request(&ctx, N11_BRIGHTNESS, N11_DOZE_LBM, false));
	assert(!n11_request(&ctx, N11_POWER, N11_LP1, false));
	assert(!n11_request(&ctx, N11_POWER, N11_LP2, false));
	assert(!length && ctx.lp.applied_dbv == 2218 && aod_visible);
	assert(!n11_ambient_locked(&ctx, 1, 1));
	assert(ctx.lp.applied == N11_DOZE_HBM);
	length = 0;
	assert(!n11_ambient_locked(&ctx, 1, 3));
	assert(ctx.lp.applied == N11_DOZE_COVERED && !aod_visible);
	/* Exiting AOD with normal DBV=0 precedes LP Display Off (0x39 0x28 0x00). */
	assert(length == 91 && last == 85);
	assert(stream[0] == 1 && stream[1] == 0x39 && stream[3] == 6 && stream[4] == 0xf0);
	assert(stream[16] == 1 && stream[17] == 0x39 && stream[19] == 3 &&
	       stream[20] == 0x51 && stream[21] == 0 && stream[22] == 0);
	assert(stream[23] == 1 && stream[24] == 0x15 && stream[26] == 2 &&
	       stream[27] == 0x65 && stream[28] == 0);
	assert(stream[29] == 1 && stream[30] == 0x15 && stream[32] == 2 &&
	       stream[33] == 0x38 && stream[34] == 0);
	assert(stream[79] == 1 && stream[80] == 0x39 && stream[81] == 20 &&
	       stream[82] == 2 && stream[83] == 0xbe && stream[84] == 0x45);
	assert(stream[last] == 1 && stream[last + 1] == 0x39 &&
	       stream[last + 2] == 20 && stream[last + 3] == 2 &&
	       stream[last + 4] == 0x28 && stream[last + 5] == 0);
	length = 0;
	assert(!n11_request(&ctx, N11_POWER, N11_LP1, false));
	assert(!n11_request(&ctx, N11_POWER, N11_LP2, false));
	assert(!length && ctx.lp.applied == N11_DOZE_COVERED);
	assert(!n11_ambient_locked(&ctx, 1, 2));
	/* Uncover restores emission in LP + 20ms before any new AOD packets. */
	assert(length > 5 && stream[0] == 1 && stream[1] == 0x05 &&
	       stream[2] == 20 && stream[3] == 1 && stream[4] == 0x29);
	assert(ctx.lp.applied == N11_DOZE_LBM && aod_visible);
	length = 0;
	n11_power_request(&ctx.lp, N11_LP2);
	assert(!n11_apply_doze_locked(&ctx) && !length);
	assert(!n11_request(&ctx, N11_FOD_NORMAL, 1, false) && !restores);
	assert(thermal_screen && !aod_visible);
	dump("doze-lbm-nolp");
	assert(!n11_request(&ctx, N11_BRIGHTNESS, N11_DOZE_HBM, false));
	assert(!length);
	assert(!n11_request(&ctx, N11_FOD_NORMAL, 0, true));
	assert(queued == 1 && !length);
	assert(!n11_apply_doze_locked(&ctx));
	dump("doze-hbm");
	ctx.lp.fod_normal = true;
	assert(!n11_apply_doze_locked(&ctx));
	dump("doze-hbm-nolp");
	n11_power_request(&ctx.lp, N11_ON);
	assert(!n11_apply_doze_locked(&ctx) && !length && restores == 1);
	for (int i = 1; i <= 8; i++) {
		ctx.lp.requested = N11_DOZE_HBM;
		fail = sent + i;
		assert(n11_apply_doze_locked(&ctx) == -EIO && sent == fail);
		assert(ctx.lp.retry && !ctx.lp.applied && !aod_visible);
		fail = 0;
		length = 0;
	}
	assert(!n11_apply_doze_locked(&ctx) && !ctx.lp.retry);
	length = 0;
	n11_power_request(&ctx.lp, N11_ON);
	assert(!n11_apply_doze_locked(&ctx));
	dump("nolp");
	for (int i = 0; i < 2; i++) {
		ctx.lp.requested = N11_DOZE_HBM;
		assert(!n11_apply_doze_locked(&ctx));
		length = 0;
		assert(!vermeer_n11_send_lhbm_locked(&ctx, i ? MI_LHBM_ON_WHITE_110NIT :
						    MI_LHBM_ON_WHITE_1000NIT, false));
		assert(ctx.lhbm_on && !aod_visible && dsi.mode_flags == MIPI_DSI_MODE_LPM);
		dump(i ? "local-hbm-hlpm-white-110nit" : "local-hbm-hlpm-white-1000nit");
		ctx.lp.requested = i ? N11_DOZE_LBM : N11_DOZE_HBM;
		assert(!n11_apply_doze_locked(&ctx) && !length);
		assert(!vermeer_n11_send_lhbm_locked(&ctx, MI_LHBM_OFF_FINGER_UP, true));
		dump(i ? "local-hbm-off-to-llpm" : "local-hbm-off-to-hlpm");
		assert(!ctx.lhbm_on && aod_visible && ctx.lp.applied == ctx.lp.requested);
	}
	assert(!n11_fod_locked(&ctx, MI_LHBM_ON_WHITE_110NIT));
	assert(ctx.lhbm_on);
	assert(!n11_fod_locked(&ctx, MI_LHBM_OFF_FINGER_UP));
	assert(!ctx.lhbm_on && ctx.lp.fod_normal);
	assert(!n11_request(&ctx, N11_POWER, N11_LP2, false));
	assert(ctx.lp.applied == N11_DOZE_LBM && !ctx.lp.fod_normal);
	assert(!n11_fod_locked(&ctx, MI_LHBM_ON_WHITE_1000NIT));
	assert(!n11_request(&ctx, N11_POWER, N11_ON, false));
	assert(!n11_fod_locked(&ctx, MI_LHBM_OFF_AUTH_STOP));
	assert(!ctx.lp.applied && !ctx.lp.requested && !ctx.lhbm_on);
	length = 0;
	n11_power_request(&ctx.lp, N11_OFF);
	assert(!n11_apply_doze_locked(&ctx) && !length);
	assert(!n11_request(&ctx, N11_POWER, N11_OFF, false));
	assert(n11_ambient_locked(&ctx, 1, 3) == -EAGAIN);
	assert(!n11_request(&ctx, N11_POWER, N11_LP1, false));
	assert(n11_ambient_locked(&ctx, 1, 1) == -EAGAIN);
	assert(ctx.lp.applied == N11_DOZE_LBM && aod_visible);
	assert(!n11_ambient_locked(&ctx, ctx.aod_session, 3));
	assert(!n11_request(&ctx, N11_FOD_NORMAL, 1, false));
	assert(ctx.lp.applied == N11_NORMAL);
	assert(!n11_request(&ctx, N11_FOD_NORMAL, 0, false));
	assert(ctx.lp.applied == N11_DOZE_COVERED && !ctx.lp.applied_dbv);
	/* Both HLPM and non-HLPM FOD entries restore Display On from covered. */
	length = 0;
	assert(!vermeer_n11_send_lhbm_locked(&ctx, MI_LHBM_ON_WHITE_110NIT, false));
	assert(stream[0] == 1 && stream[1] == 0x05 && stream[2] == 20 &&
	       stream[3] == 1 && stream[4] == 0x29);
	assert(!vermeer_n11_send_lhbm_locked(&ctx, MI_LHBM_OFF_FINGER_UP, true));
	assert(ctx.lp.applied == N11_DOZE_COVERED && !ctx.lp.applied_dbv);
	assert(stream[last] == 1 && stream[last + 1] == 0x39 &&
	       stream[last + 2] == 20 && stream[last + 4] == 0x28);
	length = 0;
	assert(!vermeer_n11_send_lhbm_locked(&ctx, MI_LHBM_ON_GREEN_500NIT, false));
	assert(stream[0] == 1 && stream[1] == 0x05 && stream[2] == 20 &&
	       stream[3] == 1 && stream[4] == 0x29);
	/* Fail Display Off after the eight finger-up and eleven exit packets. */
	fail = sent + 20;
	assert(vermeer_n11_send_lhbm_locked(&ctx, MI_LHBM_OFF_FINGER_UP, true) == -EIO);
	assert(ctx.lp.retry && ctx.lp.applied != N11_DOZE_COVERED);
	fail = 0;
	assert(!vermeer_n11_send_lhbm_locked(&ctx, MI_LHBM_OFF_FINGER_UP, true));
	assert(!ctx.lp.retry && ctx.lp.applied == N11_DOZE_COVERED && !ctx.lp.applied_dbv);
	assert(stream[last] == 1 && stream[last + 1] == 0x39 &&
	       stream[last + 2] == 20 && stream[last + 4] == 0x28);
	assert(!n11_ambient_locked(&ctx, ctx.aod_session, 1092));
	assert(ctx.lp.applied_dbv == 1092);
	assert(!n11_fod_locked(&ctx, MI_LHBM_ON_WHITE_110NIT));
	length = 0;
	assert(!n11_ambient_locked(&ctx, ctx.aod_session, 3100) && !length);
	assert(!vermeer_n11_send_lhbm_locked(&ctx, MI_LHBM_OFF_FINGER_UP, true));
	assert(ctx.lp.applied_dbv == 3100);
	assert(!n11_request(&ctx, N11_POWER, N11_ON, false));
	assert(!ctx.lp.applied_dbv && !aod_visible && ctx.aod_peak_dbv == 3100);
	assert(!ctx.lp.applied && !ctx.lp.ambient);
	assert(!n11_request(&ctx, N11_POWER, N11_LP1, false));
	assert(ctx.aod_peak_dbv == 341);
	fail = sent + 1;
	assert(n11_ambient_locked(&ctx, ctx.aod_session, 4095) == -EIO);
	assert(ctx.aod_peak_dbv == 341);
	fail = 0;

	/*
	 * Verify normal-mode LHBM matches stock DF/87 register updates across
	 * low brightness (0x01..0x147), threshold (0x148), and high brightness.
	 */
	assert(!n11_request(&ctx, N11_POWER, N11_ON, false));
	ctx.lp.applied = N11_NORMAL;
	ctx.lp.requested = N11_NORMAL;
	ctx.lp.fod_normal = false;
	ctx.lp.retry = false;
	ctx.lp.blanking = false;
	ctx.lhbm_on = false;
	for (u32 mode = MI_LHBM_ON_WHITE_1000NIT; mode <= MI_LHBM_ON_GREEN_500NIT; mode++) {
		static const struct { u32 bl; u16 df, alpha87; } cases[] = {
			{ 1, 0x051c, 0x1112 },
			{ 0x19, 0x051c, 0x14ed },
			{ 0x62, 0x051c, 0x193e },
			{ 0xfc, 0x051c, 0x1e2b },
			{ 0x147, 0x051c, 0x1fff },
			{ 0x148, 0x0520, 0x1fff },
			{ 2048, 0x2000, 0x1fff },
			{ 4095, 0x3ffc, 0x1fff },
		};

		for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
			bool found_df = false, found_87 = false;
			u8 prev_off = 0;
			unsigned int pos = 0;

			ctx.last_bl = cases[i].bl;
			ctx.lhbm_on = false;
			length = 0;
			assert(!vermeer_n11_send_lhbm_locked(&ctx, mode, false));
			while (pos < length) {
				u8 len = stream[pos + 3];
				const u8 *d = &stream[pos + 4];

				if (len == 2 && d[0] == 0x6f) {
					prev_off = d[1];
				} else if (len == 3 && d[0] == 0xdf && prev_off == 0x4c) {
					assert((u16)(d[1] << 8 | d[2]) == cases[i].df);
					found_df = true;
				} else if (len == 3 && d[0] == 0x87 && prev_off == 0x01) {
					assert((u16)(d[1] << 8 | d[2]) == cases[i].alpha87);
					found_87 = true;
				}
				pos += 4 + len;
			}
			assert(found_df && found_87);
		}
	}
	for (u32 bl = 1; bl < ARRAY_SIZE(vermeer_n11_aa_alpha); bl++) {
		bool found_87 = false;
		u8 prev_off = 0;
		unsigned int pos = 0;

		ctx.last_bl = bl;
		ctx.lhbm_on = false;
		length = 0;
		assert(!vermeer_n11_send_lhbm_locked(&ctx, MI_LHBM_ON_WHITE_110NIT, false));
		while (pos < length) {
			u8 len = stream[pos + 3];
			const u8 *d = &stream[pos + 4];

			if (len == 2 && d[0] == 0x6f) {
				prev_off = d[1];
			} else if (len == 3 && d[0] == 0x87 && prev_off == 0x01) {
				assert((d[1] & 0xf0) == 0x10);
				assert((u16)(d[1] << 8 | d[2]) ==
				       (u16)(vermeer_n11_aa_alpha[bl] | 0x1000));
				found_87 = true;
			}
			pos += 4 + len;
		}
		assert(found_87);
	}
	length = 0;
	return 0;
}
