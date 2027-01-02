# SPDX-License-Identifier: GPL-2.0-only
"""Run the N11 driver transitions against a recording DSI host."""
import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
PANEL = HERE.parents[3] / "drivers/gpu/drm/panel"
# OS4.0.2.0.XNKCNXM DTBO 53 and 54, identical on all three N11 timings.
# Hash (LP flag, dtype, delay in ms, payload length, payload) for each sequence.
# NOLP and HLPM use DBV 252, HLPM alpha is patched to 0x1e2b as on 5.15.
EXPECTED = {
    "doze-lbm-nolp": "d16743f4555b135ad65681f8794e89b066679c5d247d9d4b63267afcb1caf973",
    "doze-hbm-nolp": "97454d4af29779d6a53b6cd1738cbb289477b273a1e8a0c2da99c2f6f6e0ef5a",
    "doze-lbm": "86b56beafd5711d0f14bb0039a77988b6f984112954fb02b5b2980200aa8c2f4",
    "doze-hbm": "e0f9162d8b3c2d0a8d057a0ef22affb2b6f7c2ab7788b57f5987692851cce51a",
    "local-hbm-off-to-llpm": "6ef795e572137fba4ef09c6d2732408868d1785f4fdec655eb90b153fbeb53f8",
    "local-hbm-off-to-hlpm": "30ed730930ec652087a339ff69a138b997195b7d7ba504b2f6c35011d5a0a4b2",
    "local-hbm-hlpm-white-110nit": "93387292eca81bdd4681bc067f2c0c3b5412ae83623afab6ca385a87fcd6ce44",
    "local-hbm-hlpm-white-1000nit": "081c0b904aa6a6e3fdb9ef600f7da18b250406361a9c2f5a97e232badad14829",
    "nolp": "2e73dba777e11afa6fd8bc691553cc23f48189410fedc24dd0448fe40a92db63",
}


class N11DozeTest(unittest.TestCase):
    def test_sensor_wake_transport(self):
        tree = HERE.parents[3] / "vermeer-assets/vermeer.dtb"
        for edge in ("adsp", "cdsp", "modem"):
            props = subprocess.check_output(
                ["fdtget", "-p", tree, "/smp2p-" + edge], text=True).splitlines()
            self.assertEqual("wakeup-source" in props, edge == "adsp")
        self.assertEqual(subprocess.check_output(
            ["fdtget", "-t", "s", tree, "/smp2p-adsp/sleepstate-in", "qcom,entry-name"],
            text=True).strip(), "sleepstate_see")

    def test_ambient_overlay(self):
        import overlay

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            hal = root / "displayfeature-service"
            hal.write_bytes(b"display")
            hal.chmod(0o755)
            client = root / "client"
            client.write_bytes(b"sensor")
            overlay.install_aod(root, client)
            target = root / "vermeer-aod"
            self.assertEqual(target.read_bytes(), client.read_bytes())
            self.assertEqual(target.stat().st_mode, hal.stat().st_mode)
            self.assertEqual(hal.read_bytes(), b"display")
            rc = (root / "init.qcom.rc").read_text()
            self.assertIn("service vendor.vermeer-aod /vendor/vm-system/vermeer-aod", rc)
            self.assertIn("property:ro.build.version.incremental=OS4.0.2.0.XNKCNXM", rc)
            self.assertIn("    user system", rc)

    def test_unknown_sensor_hal(self):
        import overlay

        with self.assertRaisesRegex(ValueError, "Unexpected OS4 sensors"):
            overlay.fix_aod_sensor(bytes(1059104))

    def test_wakeup_light(self):
        source = (HERE.parent / "hal/display/aod.c").read_text()
        code = r"""
#include <assert.h>
#include <stddef.h>
#include <string.h>
enum { LIGHT = 5, LIGHT_PERIOD_US = 20000 };
static const char normal[] = "TCS3720ALSPRX Ambient Light Sensor Non-wakeup";
static const char wake[] = "TCS3720ALSPRX Ambient Light Sensor Wakeup";
static const void *const sensors[] = { normal, "other", wake };
static int count, fail, calls;
static int ASensorManager_getSensorList(void *manager, const void *const **list)
{
    *list = sensors;
    return count;
}
static int ASensor_getType(const void *s) { return s == sensors[1] ? 8 : LIGHT; }
static const char *ASensor_getName(const void *s) { return s == sensors[1] ? wake : s; }
static const void *ASensorManager_getDefaultSensor(void *manager, int type)
{
    assert(type == LIGHT);
    return normal;
}
static int ASensorEventQueue_registerSensor(void *q, const void *s, int period, int latency)
{
    assert(q && period == 20000 && !latency);
    calls++;
    return fail == 2 || (fail == 1 && s == wake);
}
""" + source[source.index("static const void *wakeup_light("):
             source.index("/* Prefer non-wakeup ALS")] + r"""
int main(void)
{
    count = 3;
    assert(subscribe_light(NULL, &calls) == wake && calls == 1);
    fail = 1;
    assert(subscribe_light(NULL, &calls) == normal && calls == 3);
    count = 2;
    assert(subscribe_light(NULL, &calls) == normal && calls == 4);
    count = -1;
    assert(subscribe_light(NULL, &calls) == normal && calls == 5);
    fail = 2;
    count = 3;
    assert(!subscribe_light(NULL, &calls) && calls == 7);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "light"
            subprocess.run(["cc", "-Wall", "-Werror", "-O2", "-x", "c", "-",
                            "-o", str(binary)], input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_aod_light_preference(self):
        source = (HERE.parent / "hal/display/aod.c").read_text()
        code = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
enum { LIGHT = 5, LIGHT_PERIOD_US = 20000 };
static const char nonwake[] = "TCS3720ALSPRX Ambient Light Sensor Non-wakeup";
static const char wake[] = "TCS3720ALSPRX Ambient Light Sensor Wakeup";
static const void *const sensors[] = { wake, nonwake };
static void *light_queue;
static int dummy_q, dummy_wake_q;
static int count, nonwake_fail, wake_fail, default_is_wake;
static int nonwake_reg, wake_reg;
static int ASensorManager_getSensorList(void *manager, const void *const **list)
{
    *list = sensors;
    return count;
}
static int ASensor_getType(const void *s) { return LIGHT; }
static const char *ASensor_getName(const void *s) { return s; }
static const void *ASensorManager_getDefaultSensor(void *manager, int type)
{
    assert(type == LIGHT);
    return default_is_wake ? wake : nonwake;
}
static void *ASensorManager_createEventQueue(void *m, void *l, int id, void *cb, void *d)
{
    return &dummy_q;
}
static int ASensorManager_destroyEventQueue(void *m, void *q) { return 0; }
static int ASensorEventQueue_registerSensor(void *q, const void *s, int period, int latency)
{
    assert(period == 20000 && !latency);
    if (q == &dummy_q) {
        nonwake_reg++;
        return nonwake_fail;
    }
    wake_reg++;
    return wake_fail;
}
static int samples(int fd, int events, void *data) { return 1; }
""" + source[source.index("static const void *find_light_by_name("):
             source.index("static void *control(")] + r"""
int main(void)
{
    const void *light = NULL, *nw = NULL;

    count = 2;
    assert(subscribe_aod_lights(NULL, NULL, &dummy_wake_q, &light, &nw));
    assert(nw == nonwake && !light && nonwake_reg == 1 && wake_reg == 0);
    assert(light_queue == &dummy_q);

    light_queue = NULL; nonwake_reg = 0; wake_reg = 0; nonwake_fail = 1;
    assert(subscribe_aod_lights(NULL, NULL, &dummy_wake_q, &light, &nw));
    assert(!nw && light == wake && nonwake_reg == 1 && wake_reg == 1);
    assert(!light_queue);

    light_queue = NULL; nonwake_reg = 0; wake_reg = 0; nonwake_fail = 0;
    count = 1; default_is_wake = 1;
    assert(subscribe_aod_lights(NULL, NULL, &dummy_wake_q, &light, &nw));
    assert(!nw && light == wake && nonwake_reg == 0 && wake_reg == 1);

    light_queue = NULL; nonwake_reg = 0; wake_reg = 0; wake_fail = 1;
    assert(!subscribe_aod_lights(NULL, NULL, &dummy_wake_q, &light, &nw));
    assert(!nw && !light && wake_reg == 1);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "pref"
            subprocess.run(["cc", "-Wall", "-Werror", "-O2", "-x", "c", "-",
                            "-o", str(binary)], input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_nonwake_light(self):
        source = (HERE.parent / "hal/display/aod.c").read_text()
        code = r"""
#include <assert.h>
#include <stddef.h>
#include <string.h>
enum { LIGHT = 5, LIGHT_PERIOD_US = 20000 };
static const char nonwake[] = "TCS3720ALSPRX Ambient Light Sensor Non-wakeup";
static const char wake[] = "TCS3720ALSPRX Ambient Light Sensor Wakeup";
static const void *const sensors[] = { wake, "other", nonwake };
static void *light_queue;
static int count, reg_fail, queue_fail, destroy_calls, reg_calls;
static int dummy_q;
static int ASensorManager_getSensorList(void *manager, const void *const **list)
{
    *list = sensors;
    return count;
}
static int ASensor_getType(const void *s) { return s == sensors[1] ? 8 : LIGHT; }
static const char *ASensor_getName(const void *s) { return s == sensors[1] ? nonwake : s; }
static const void *ASensorManager_getDefaultSensor(void *manager, int type)
{
    assert(type == LIGHT);
    return count == 1 ? wake : nonwake;
}
static void *ASensorManager_createEventQueue(void *m, void *l, int id, void *cb, void *d)
{
    return queue_fail ? NULL : &dummy_q;
}
static int ASensorManager_destroyEventQueue(void *m, void *q)
{
    assert(q == &dummy_q);
    destroy_calls++;
    return 0;
}
static int ASensorEventQueue_registerSensor(void *q, const void *s, int period, int latency)
{
    assert(q == &dummy_q && period == 20000 && !latency);
    reg_calls++;
    return reg_fail;
}
static int samples(int fd, int events, void *data) { return 1; }
""" + source[source.index("static const void *find_light_by_name("):
             source.index("/* The OS4 vendor bridge lacks")] + r"""
int main(void)
{
    count = 3;
    assert(subscribe_nonwake_light(NULL, NULL, wake) == nonwake);
    assert(light_queue == &dummy_q && reg_calls == 1 && !destroy_calls);
    light_queue = NULL;
    count = 1;
    assert(!subscribe_nonwake_light(NULL, NULL, wake));
    assert(!light_queue && reg_calls == 1);
    count = 3;
    assert(!subscribe_nonwake_light(NULL, NULL, nonwake));
    assert(!light_queue && reg_calls == 1);
    reg_fail = 1;
    assert(!subscribe_nonwake_light(NULL, NULL, wake));
    assert(!light_queue && reg_calls == 2 && destroy_calls == 1);
    reg_fail = 0;
    queue_fail = 1;
    assert(!subscribe_nonwake_light(NULL, NULL, wake));
    assert(!light_queue && reg_calls == 2 && destroy_calls == 1);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "nonwake"
            subprocess.run(["cc", "-Wall", "-Werror", "-O2", "-x", "c", "-",
                            "-o", str(binary)], input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_ambient_policy(self):
        code = r"""
#define HOST_TEST
#include "aod.c"
#include <assert.h>
int main(void)
{
    struct ambient a = {0};

    assert(!update(&a, LIGHT, -1, 0));
    assert(update(&a, PROXIMITY, 5, 0) == MIN_DBV);
    assert(light_dbv(0) == 341 && light_dbv(5) == 900);
    assert(light_dbv(20) == 1800 && light_dbv(70) == 3000);
    assert(light_dbv(150) == 3700 && light_dbv(300) == MAX_DBV);
    assert(light_dbv(4500) == MAX_DBV);
    for (unsigned int lux = 1; lux <= 300; ++lux)
        assert(light_dbv(lux) > light_dbv(lux - 1));
    assert(update(&a, LIGHT, 68, 0) == 2952);
    a.sent = 2952;
    /* Recorded indoor range, well above the old 596 code. */
    for (int i = 1; i <= 100; i++)
        assert(!update(&a, LIGHT, i % 2 ? 65 : 71, 20 * i));
    assert(!flush_light(&a, 2300));
    assert(!update(&a, LIGHT, 4500, 2400));
    assert(!flush_light(&a, 2649));
    assert(flush_light(&a, 2650) == MAX_DBV);
    a.sent = MAX_DBV;
    assert(!update(&a, LIGHT, 60, 2800));
    assert(!update(&a, PROXIMITY, 0, 2810));
    assert(next_timeout(&a, 2810) == 240);
    assert(expire(&a, 3050) == light_dbv(60));
    a.sent = a.dbv;
    assert(next_timeout(&a, 3050) == 260);
    /* A brief near/far pair must never send Display Off. */
    assert(!update(&a, PROXIMITY, 5, 3130));
    assert(next_timeout(&a, 3130) == -1 && !expire(&a, 3310));
    assert(!update(&a, PROXIMITY, 0, 3400));
    assert(!update(&a, PROXIMITY, 0, 3600));
    assert(!expire(&a, 3899));
    assert(expire(&a, 3900) == COVERED);
    write_result(&a, COVERED, true, 3900);
    assert(!update(&a, LIGHT, 20, 3920));
    assert(update(&a, PROXIMITY, 5, 3930) == 1800);
    write_result(&a, 1800, false, 3930);
    assert(next_timeout(&a, 3930) == 250);
    assert(!expire(&a, 4179));
    assert(expire(&a, 4180) == 1800);
    write_result(&a, 1800, true, 4180);
    assert(next_timeout(&a, 4180) == -1);
    assert(update(&a, LIGHT, 0, 4200) == MIN_DBV);
    write_result(&a, MIN_DBV, false, 4200);
    for (int i = 1; i <= 3; ++i) {
        int now = 4200 + i * 250;
        assert(expire(&a, now) == MIN_DBV);
        write_result(&a, MIN_DBV, false, now);
    }
    assert(next_timeout(&a, 5200) == -1);
    assert(!expire(&a, 6000));
    /* New session discards a pending cover and a failed restore. */
    write_result(&a, MIN_DBV, true, 6010);
    assert(!update(&a, PROXIMITY, 0, 6020));
    write_result(&a, MIN_DBV, false, 6030);
    a = (struct ambient){ .session = 3 };
    assert(next_timeout(&a, 6030) == -1 && !expire(&a, 7000));

    /* A late hand cover: ALS still works, but the on-change distance
     * sensor reports near partway through the fall.
     */
    a.sent = update(&a, LIGHT, 62, 0);
    assert(!update(&a, PROXIMITY, 5, 1));
    assert(!update(&a, LIGHT, 60, 15000));
    assert(!update(&a, LIGHT, 26, 15100));
    assert(!update(&a, PROXIMITY, 0, 15200));
    update(&a, LIGHT, 10, 15300);
    assert(expire(&a, 15700) == COVERED);
    write_result(&a, COVERED, true, 15700);
    /* Neither a noisy sample nor a partial rebound exposes the clock. */
    assert(!update(&a, LIGHT, 25, 15800));
    assert(!a.uncover_at);
    assert(!update(&a, LIGHT, 62, 16000));
    assert(!update(&a, LIGHT, 12, 16100));
    assert(!expire(&a, 16400) && a.near);
    /* Missing far: recover without another event, then retry failed I/O. */
    assert(!update(&a, LIGHT, 61, 18000));
    assert(next_timeout(&a, 18000) == 350);
    assert(!expire(&a, 18349));
    assert(expire(&a, 18350) == light_dbv(61) && !a.near);
    write_result(&a, a.dbv, false, 18350);
    assert(expire(&a, 18600) == light_dbv(61));
    write_result(&a, a.dbv, true, 18600);
    assert(next_timeout(&a, 18600) == -1);

    /* Turning the room lights off alone never hides AOD. */
    assert(!update(&a, LIGHT, 62, 19000));
    assert(update(&a, LIGHT, 0, 19100) == MIN_DBV);
    write_result(&a, MIN_DBV, true, 19100);
    update(&a, LIGHT, 0, 19400);
    assert(!a.near && !a.cover_at);
    assert(!expire(&a, 319400));
    /* A near before the first light reading has no rebound baseline yet. */
    a = (struct ambient){ .session = 5 };
    assert(!update(&a, PROXIMITY, 0, 0));
    a.sent = update(&a, LIGHT, 12, 40);
    assert(!a.uncover_at && expire(&a, 500) == COVERED);
    write_result(&a, COVERED, true, 500);
    update(&a, LIGHT, 60, 550);
    assert(a.uncover_at && update(&a, PROXIMITY, 5, 560) == light_dbv(60));
    assert(!a.uncover_at && !expire(&a, 1000));

    /* An uncovered phone can see a large light drop. With only a far
     * sample, a drop at 9.2 s used to send Display Off at 10 s.
     */
    a = (struct ambient){ .session = 7 };
    a.sent = update(&a, LIGHT, 60, 0);
    assert(fresh_proximity(&a, 1000000));
    assert(!update(&a, PROXIMITY, 5, 1));
    assert(!update(&a, LIGHT, 10, 9200));
    assert(!fresh_proximity(&a, 1000000));
    assert(expire(&a, 9450) == light_dbv(10));
    write_result(&a, a.dbv, true, 9450);
    assert(!expire(&a, 10000) && !a.near && !a.cover_at);
    assert(next_timeout(&a, 10000) == -1);
    struct ambient dim = a;
    assert(!expire(&a, 3611200) && !a.near);

    /* A dip and rebound in one batch need no subscription change. */
    a = (struct ambient){ .session = 9 };
    a.sent = update(&a, LIGHT, 60, 0);
    update(&a, LIGHT, 10, 15000);
    update(&a, LIGHT, 60, 15010);
    assert(!a.cover_at);
    assert(expire(&a, 15250) != COVERED && next_timeout(&a, 15250) == -1);

    /* A late near after the drop works without another ALS
     * sample. Time alone never uncovers a confirmed cover.
     */
    a = dim;
    assert(fresh_proximity(&a, 11300000000LL));
    assert(!update(&a, PROXIMITY, 0, 11300));
    assert(!expire(&a, 11799));
    assert(expire(&a, 11800) == COVERED);
    write_result(&a, COVERED, true, 11800);
    assert(next_timeout(&a, 11800) == -1);
    assert(!expire(&a, 41800) && a.near);
    assert(!expire(&a, 3611800) && a.near);
    struct ambient hidden = a;
    assert(update(&a, PROXIMITY, 5, 3611900) == light_dbv(10) && !a.near);
    a = hidden;
    assert(!update(&a, LIGHT, 60, 3612000));
    assert(!expire(&a, 3612349) && a.near);
    assert(expire(&a, 3612350) == light_dbv(60) && !a.near);

    /* Two OS4 palm covers, rounded relative times and representative
     * lux values. The proximity sensor never reported near. */
    const struct { int ms; float lux; } ramps[][9] = {
        {{0, 45}, {65, 41}, {105, 39}, {154, 37}, {194, 27},
         {219, 19}, {244, 10}, {259, 3.75}, {373, 1.12}},
        {{0, 46}, {25, 42}, {50, 39}, {75, 31}, {90, 21},
         {115, 15}, {180, 10}, {204, 6}, {245, 1}},
    };
    for (int i = 0; i < 2; ++i) {
        a = (struct ambient){ .session = 11 };
        a.sent = update(&a, LIGHT, 45, 0);
        assert(!update(&a, PROXIMITY, 5, 1));
        for (int j = 0; j < 9; ++j) {
            int t = 60000 + ramps[i][j].ms;
            unsigned int v = update(&a, LIGHT, ramps[i][j].lux, t);
            assert(v != COVERED);
            if (v) write_result(&a, v, true, t);
        }
        int dark = 60000 + ramps[i][8].ms;
        assert(a.optical && a.cover_at == dark + 800);
        struct ambient brief = a;
        update(&brief, LIGHT, 44, dark + 400);
        assert(expire(&brief, dark + 1000) != COVERED && !brief.near);
        /* The whole gesture may have arrived after resume. */
        struct ambient batch = a;
        update(&batch, LIGHT, 0.5, dark + 1000);
        update(&batch, LIGHT, 44, dark + 5000);
        assert(expire(&batch, dark + 8000) != COVERED && !batch.near);
        /* A real near takes over, a fresh far always releases. */
        struct ambient prox = a;
        update(&prox, PROXIMITY, 0, dark + 5);
        assert(!prox.optical && expire(&prox, dark + 505) == COVERED);
        write_result(&prox, COVERED, true, dark + 505);
        assert(update(&prox, PROXIMITY, 5, dark + 510) >= MIN_DBV);
        update(&a, LIGHT, 0.38, dark + 40);
        update(&a, LIGHT, i ? 0.38 : 3.62, dark + 760);
        assert(expire(&a, dark + 799) != COVERED);
        assert(expire(&a, dark + 800) == COVERED);
        write_result(&a, COVERED, false, dark + 800);
        assert(expire(&a, dark + 1050) == COVERED);
        write_result(&a, COVERED, true, dark + 1050);
        assert(!expire(&a, dark + 31000) && a.near);
        assert(!expire(&a, dark + 3600000) && a.near);
        update(&a, LIGHT, 45, dark + 3600001);
        assert(!expire(&a, dark + 3600350));
        assert(expire(&a, dark + 3600351) == light_dbv(45) && !a.near);
    }
    /* Rapid cover on OS4: only one middle sample, then a steep
     * crossing and several small steps. No distance transition. */
    const struct { int ms; float lux; } rapid[] = {
        {0, 97.25}, {282, 90.5}, {301, 57.75}, {329, 5.88},
        {348, 3.88}, {368, 2.5}, {397, 1.5}, {434, 0.88}, {528, 0.25},
    };
    a = (struct ambient){ .session = 15 };
    for (unsigned i = 0; i < sizeof(rapid) / sizeof(rapid[0]); i++) {
        int t = 20000 + rapid[i].ms;
        unsigned int level = update(&a, LIGHT, rapid[i].lux, t);
        assert(level != COVERED);
        if (level) write_result(&a, level, true, t);
    }
    assert(a.cover_at == 21197 && a.optical);
    struct ambient early = a;
    update(&early, LIGHT, 96, 21190);
    assert(expire(&early, 23000) != COVERED && !early.near);
    assert(expire(&a, 21196) != COVERED && expire(&a, 21197) == COVERED);
    write_result(&a, COVERED, true, 21197);
    for (int i = 1; i <= 120; i++) {
        int t = 21197 + 1000 * i;
        assert(!update(&a, LIGHT, i % 2 ? 0.25 : 0.38, t));
        assert(!expire(&a, t) && a.near);
    }
    assert(!update(&a, LIGHT, 96, 145000));
    assert(!expire(&a, 145349));
    assert(expire(&a, 145350) == light_dbv(96) && !a.near);

    /* A single low reading on resume must dim immediately, never
     * hide. The only returning light sample must restore full DBV. */
    a = (struct ambient){ .session = 17 };
    a.sent = update(&a, LIGHT, 98, 1);
    update(&a, LIGHT, 97, 2600);
    assert(update(&a, LIGHT, 0.5, 2900) == light_dbv(0.5));
    write_result(&a, a.dbv, true, 2900);
    assert(!a.cover_at && !expire(&a, 30000));
    update(&a, LIGHT, 0.38, 30500);
    assert(update(&a, LIGHT, 96, 33500) == light_dbv(96));
    write_result(&a, a.dbv, true, 33500);
    assert(!update(&a, LIGHT, 0.25, 31000));
    assert(!expire(&a, 45000) && a.dbv == light_dbv(96) && !a.near);
    /* Old high readings in a window must not swamp the final low
     * sample, and vice versa if there is no further change. */
    for (int i = 0; i < 10; i++)
        update(&a, LIGHT, 95, 50000 + 20 * i);
    update(&a, LIGHT, 5, 50210);
    assert(expire(&a, 50250) == light_dbv(5));
    write_result(&a, a.dbv, true, 50250);
    for (int i = 0; i < 10; i++)
        update(&a, LIGHT, 5, 51000 + 20 * i);
    update(&a, LIGHT, 95, 51210);
    assert(expire(&a, 51250) == light_dbv(95));

    /* A half-lux upward fluctuation near the floor does not restart
     * the ramp or count as an extra falling sample. */
    a = (struct ambient){ .session = 13 };
    const float noisy[] = {38, 34, 30, 24, 17, 11, 6, 4, 2.12, 2.62, 2.12, 1.12};
    for (int i = 0; i < 12; ++i)
        update(&a, LIGHT, noisy[i], 15000 + i * 40);
    assert(a.optical && expire(&a, 16240) == COVERED);
    /* OS4 can report far with light leaking around the hand. Model
     * three sweeps, including a pause and a rebound while still covered. */
    const float palms[][12] = {
        {57.5, 49, 46, 42, 38, 34, 28, 24, 21, 18, 15, 11.5},
        {57, 49, 46, 41, 43, 39, 34, 28, 22, 17, 14, 11},
        {57, 52, 46, 38, 30, 24, 17.5, 12.75, 9.88, 8, 7.5, 16.75},
    };
    for (unsigned i = 0; i < 3; i++) {
        a = (struct ambient){ .session = 19 };
        a.sent = update(&a, LIGHT, palms[i][0], 0);
        update(&a, PROXIMITY, 5, 1);
        for (int j = 1; j < 12; j++) {
            int delta = i == 1 && j > 5 ? (j - 5) * 100 : 0;
            update(&a, LIGHT, palms[i][j], 20000 + 25 * j + delta);
        }
        assert(a.optical == PALM && a.cover_at);
        int due = a.cover_at;
        struct ambient brief_palm = a;
        update(&brief_palm, LIGHT, 24, due - 1);
        assert(!brief_palm.cover_at && expire(&brief_palm, due) != COVERED);
        assert(expire(&a, due - 1) != COVERED && expire(&a, due) == COVERED);
        write_result(&a, COVERED, true, due);
        update(&a, LIGHT, 9, due + 100);
        assert(!expire(&a, due + 3600000) && a.near);
        update(&a, LIGHT, 57, due + 3600001);
        assert(!expire(&a, due + 3600350));
        assert(expire(&a, due + 3600351) == light_dbv(57) && !a.near);
    }
    /* A missed on-change reading must not split an otherwise dense
     * sweep. End just above one fifth of the starting light level. */
    const float sweep[] = {57, 47, 43, 39, 35, 31, 27, 24, 21, 18, 14, 11.62, 11.5};
    for (int skip = 1; skip <= 12; skip++) {
        a = (struct ambient){ .session = 21 };
        for (int j = 0; j <= 12; j++) {
            if (j != skip)
                update(&a, LIGHT, sweep[j], 10000 + j * 30 + (j > 10 ? 150 : 0));
        }
        assert(a.optical == PALM && expire(&a, 12000) == COVERED);
    }
    /* Sparse or gradual dimming, a shallow shadow, a missing band,
     * repeated levels and a large rebound do not qualify. */
    const float shadows[][10] = {
        {60, 50, 45, 40, 35, 30, 25, 20, 15, 10},
        {60, 50, 45, 40, 35, 30, 25, 20, 15, 10},
        {60, 50, 45, 40, 35, 30, 25, 20, 15, 13},
        {60, 50, 45, 40, 35, 30, 27, 25, 11, 10},
        {60, 50, 40, 30, 30, 30, 15, 15, 10, 10},
        {60, 50, 45, 40, 35, 44, 25, 20, 15, 10},
    };
    for (unsigned i = 0; i < sizeof(shadows) / sizeof(shadows[0]); i++) {
        a = (struct ambient){ .session = 21 };
        for (int j = 0; j < 10; j++)
            update(&a, LIGHT, shadows[i][j], 9000 + j * (i == 1 ? 100 : 25) +
                   (i == 0 && j > 5 ? 300 : 0));
        assert(!a.cover_at && expire(&a, 3600000) != COVERED);
    }
    /* Hold wake lock across pending cover/uncover/retry/large-jump timers,
     * never for steady indoor flicker averaging.
     */
    a = (struct ambient){ .session = 1 };
    a.sent = update(&a, LIGHT, 74, 0);
    assert(!hold_ms(&a, 0));
    assert(!update(&a, LIGHT, 78, 20));
    assert(a.count && !hold_ms(&a, 20));
    a = (struct ambient){ .session = 1 };
    a.sent = update(&a, LIGHT, 74, 0);
    assert(!update(&a, PROXIMITY, 0, 100));
    assert(hold_ms(&a, 100) == 650);
    assert(hold_ms(&a, 650) == 150);
    assert(expire(&a, 600) == COVERED);
    write_result(&a, COVERED, false, 600);
    assert(hold_ms(&a, 600) == 400);
    write_result(&a, COVERED, true, 850);
    assert(!hold_ms(&a, 850));
    assert(!update(&a, LIGHT, 0.5, 900));
    assert(!update(&a, LIGHT, 74, 2000));
    assert(hold_ms(&a, 2000) == 500);
    assert(expire(&a, 2350) == light_dbv(74));
    write_result(&a, a.dbv, true, 2350);
    assert(!hold_ms(&a, 2350));
    /* Pending dim->bright DBV jump across 256+ codes also holds wake lock. */
    assert(!update(&a, LIGHT, 6, 3000));
    a.sent = expire(&a, 3250);
    assert(a.sent == light_dbv(6));
    assert(!update(&a, LIGHT, 72, 3270));
    assert(hold_ms(&a, 3270) == 400);
    assert(expire(&a, 3520) == light_dbv(72));
    write_result(&a, a.dbv, true, 3520);
    assert(!hold_ms(&a, 3520));
    /* Clamp long margin cleanly to 1500 ms. */
    a.cover_at = 10000;
    assert(hold_ms(&a, 8000) == 1500);

    /* Three OS4 n11line2 indoor covers recorded from Non-wakeup ALS while
     * Wakeup ALS dropped the intermediate samples in s2idle.
     */
    struct nw_sample { int ms; float lux; };
    const struct nw_sample nw_c1[] = {
        {0, 74.5}, {250, 78.5}, {488, 71.0}, {513, 58.38}, {538, 19.75},
        {563, 6.25}, {578, 4.88}, {602, 3.12}, {627, 0.75}, {652, 0.25},
        {692, 1.12}, {733, 0.50},
    };
    const struct nw_sample nw_c2[] = {
        {0, 78.5}, {561, 76.12}, {576, 57.25}, {602, 9.75}, {626, 8.25},
        {691, 7.00}, {716, 5.38}, {741, 3.75}, {756, 1.00}, {781, 0.25},
    };
    const struct nw_sample nw_c3[] = {
        {0, 77.75}, {180, 73.00}, {220, 61.38}, {245, 8.75}, {260, 5.12},
        {284, 3.38}, {312, 1.25}, {331, 0.50},
    };
    const struct { const struct nw_sample *pts; int n; } nw_all[] = {
        {nw_c1, sizeof(nw_c1)/sizeof(nw_c1[0])},
        {nw_c2, sizeof(nw_c2)/sizeof(nw_c2[0])},
        {nw_c3, sizeof(nw_c3)/sizeof(nw_c3[0])},
    };
    for (unsigned i = 0; i < 3; i++) {
        a = (struct ambient){ .session = 30 + i };
        for (int j = 0; j < nw_all[i].n; j++) {
            int64_t t = 10000 + nw_all[i].pts[j].ms;
            unsigned v = update(&a, LIGHT, nw_all[i].pts[j].lux, t);
            assert(v != COVERED);
            if (v) write_result(&a, v, true, t);
        }
        assert(a.optical == DARK && a.cover_at);
        int64_t due = a.cover_at;
        assert(expire(&a, due - 1) != COVERED && expire(&a, due) == COVERED);
        write_result(&a, COVERED, true, due);
        update(&a, LIGHT, 73.38, due + 30000);
        assert(a.uncover_at == due + 30350 && hold_ms(&a, due + 30000) == 500);
        assert(expire(&a, due + 30350) == light_dbv(73.38) && !a.near);
    }

    /* Partial shadows, slow fades, instant lights out, a dark room,
     * sparse samples and a burst with no elapsed time cannot blank. */
    const float fades[][6] = {
        {60, 50, 38, 26, 15, 10}, {60, 50, 38, 26, 15, 0},
        {60, 0, 0, 0, 0, 0}, {5, 4, 3, 2, 1, 0},
        {60, 26, 10, 0, 0, 0}, {60, 50, 38, 26, 15, 0},
        {60, 56, 55, 54, 30, 0}, {60, 50, 38, 26, 15, 0},
        {96, 58, 5, 5, 5, 0}, {96, 55, 5, 4, 3, 2},
    };
    for (unsigned i = 0; i < sizeof(fades) / sizeof(fades[0]); i++) {
        a = (struct ambient){ .session = 13 };
        for (int j = 0; j < 6; j++) {
            int t = 10000 + j * (i == 1 ? 500 : i == 5 ? 0 : 40);
            assert(update(&a, LIGHT, fades[i][j], t) != COVERED);
        }
        assert(expire(&a, 3600000) != COVERED && !a.near && !a.cover_at);
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "ambient"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-O2",
                            "-I", str(HERE.parent / "hal/display"), "-x", "c",
                            "-", "-o", str(binary)], input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_tearcheck_fallback(self):
        board = (HERE.parents[3] / "drivers/platform/xiaomi/vermeer/display.c").read_text()
        cmd = (PANEL.parent / "msm/disp/dpu1/dpu_encoder_phys_cmd.c").read_text()
        cmd = cmd[cmd.index("static void dpu_encoder_phys_cmd_tearcheck_config("):]
        # Run the board callbacks and the DPU's line calculation with a mock clock.
        code = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef uint32_t u32;
typedef uint64_t u64;
#define __init
#define __ro_after_init
#define EXPORT_SYMBOL_GPL(x)
#define guard(x) (void)
static int tearcheck_lock;
#define WRITE_ONCE(a, b) ((a) = (b))
#define MSEC_PER_SEC 1000
#define DIV_ROUND_UP_ULL(x, y) (((x) + (y) - 1) / (y))
#define max(x, y) ((x) > (y) ? (x) : (y))
struct dpu_encoder_phys { int unused; };
struct device { bool active; };
struct device_node { bool available; };
static struct device_node panel_node;
static bool vermeer;
#define of_machine_is_compatible(x) vermeer
#define of_find_compatible_node(a, b, c) (&panel_node)
#define of_device_is_available(p) ((p)->available)
#define of_node_put(p) ((void)(p))
#define alloc_workqueue(...) NULL
#define pm_runtime_get_if_active(d) ((d)->active)
#define pm_runtime_put(d) ((void)(d))
typedef void (*vermeer_tearcheck_fn)(struct dpu_encoder_phys *, u32, u32);
static struct { u32 vtotal, vdisplay; } timing = { 3236, 3200 }, *mode = &timing;
#define drm_mode_vrefresh(m) 120
static const u32 vsync_hz = 19200000;
static struct { u32 vsync_count, hw_vsync_mode, sync_cfg_height; } tc_cfg;
static void configure(struct dpu_encoder_phys *enc, u32 fps, u32 min_te_fallback_ms)
{
""" + cmd[cmd.index("if (!fps)"):cmd.index("tc_cfg.vsync_init_val =")] + r"""
}
""" + board[board.index("static struct workqueue_struct *commit_wq"):
            board.index("subsys_initcall(vermeer_commit_init)")] + board[
                board.index("static struct dpu_encoder_phys *dsi0;"):
                board.index("static bool aod_visible;")] + board[
                    board.index("bool vermeer_tearcheck_enable("):
                    board.index("EXPORT_SYMBOL_GPL(vermeer_panel_set_rate)")] + r"""
int main(void)
{
    struct device dev = { true };
    struct dpu_encoder_phys enc;
    vermeer_commit_init();
    assert(!vermeer_tearcheck_enable(&enc, &dev, configure));
    vermeer = true;
    vermeer_commit_init();
    assert(vermeer_tearcheck_enable(&enc, &dev, configure));
    assert(tc_cfg.sync_cfg_height == 6472 && tc_cfg.vsync_count == 49);
    assert(tc_cfg.sync_cfg_height * tc_cfg.vsync_count * 60 < vsync_hz);
    vermeer_tearcheck_disable(&enc);
    panel_node.available = true;
    vermeer_commit_init();
    assert(vermeer_tearcheck_enable(&enc, &dev, configure));
    assert(tc_cfg.sync_cfg_height == 9796 && tc_cfg.hw_vsync_mode);
    /* A 60 Hz TE arrives before fallback. On loss allow another native
     * period for TX before the 41 ms frame-done watchdog.
     */
    u32 ticks = tc_cfg.sync_cfg_height * tc_cfg.vsync_count;
    assert(ticks * 60 > vsync_hz);
    assert(ticks + vsync_hz / 120 < vsync_hz / 1000 * 41);
    vermeer_panel_set_rate(90);
    assert(tc_cfg.vsync_count == 65 && tc_cfg.sync_cfg_height == 7385);
    vermeer_panel_set_rate(60);
    assert(tc_cfg.vsync_count == 98 && tc_cfg.sync_cfg_height == 6472);
    dev.active = false;
    vermeer_panel_set_rate(120);
    assert(tc_cfg.vsync_count == 98);
    dev.active = true;
    assert(vermeer_tearcheck_enable(&enc, &dev, configure));
    assert(tc_cfg.vsync_count == 49 && tc_cfg.sync_cfg_height == 9796);
    vermeer_tearcheck_disable(&enc);
    vermeer_panel_set_rate(60);
    assert(tc_cfg.vsync_count == 49);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "tearcheck"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-O2",
                            "-x", "c", "-", "-o", str(binary)], input=code,
                           text=True, check=True)
            subprocess.run([binary], check=True)

    def test_aod_commit_completion(self):
        board = (HERE.parents[3] / "drivers/platform/xiaomi/vermeer/display.c").read_text()
        cmd = (PANEL.parent / "msm/disp/dpu1/dpu_encoder_phys_cmd.c").read_text()
        code = r"""
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef int atomic_t;
#define ATOMIC_INIT(v) (v)
#define atomic_read(p) (*(p))
#define atomic_inc(p) (++*(p))
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define EXPORT_SYMBOL_GPL(sym)
#define IS_ENABLED(x) 1
enum { INTR_IDX_CTL_START };
struct ctl { struct { bool (*is_started)(struct ctl *); } ops; };
struct dpu_encoder_phys {
    struct ctl *hw_ctl;
    int irq[1], pending_kickoff_cnt;
    bool master;
};
static struct dpu_encoder_phys *dsi0;
static bool started;
static bool is_started(struct ctl *ctl) { return started; }
#define dpu_encoder_phys_cmd_is_master(p) ((p)->master)
#define _dpu_encoder_phys_cmd_wait_for_ctl_start(p) 1
static bool timeout;
static int dpu_encoder_phys_cmd_wait_for_tx_complete(struct dpu_encoder_phys *enc)
{
    if (timeout)
        return -ETIMEDOUT;
    enc->pending_kickoff_cnt = 0;
    return 0;
}
""" + board[board.index("static bool aod_visible;"):
            board.index("EXPORT_SYMBOL_GPL(vermeer_aod_tx_waits);")] + "\n" + cmd[
                cmd.index("static int dpu_encoder_phys_cmd_wait_for_commit_done("):
                cmd.index("static void dpu_encoder_phys_cmd_handle_post_kickoff(")] + r"""
int main(void)
{
    struct ctl ctl = { .ops = { is_started } };
    struct dpu_encoder_phys enc = { &ctl, { 1 }, 1, true };
    struct dpu_encoder_phys other = enc;
    dsi0 = &enc;
    assert(dpu_encoder_phys_cmd_wait_for_commit_done(&enc) == 1);
    vermeer_panel_set_aod(true);
    assert(dpu_encoder_phys_cmd_wait_for_commit_done(&other) == 1);
    /* CTL_START has fired, but the one AOD frame is still in flight. */
    assert(!dpu_encoder_phys_cmd_wait_for_commit_done(&enc));
    assert(!enc.pending_kickoff_cnt);
    assert(dpu_encoder_phys_cmd_wait_for_commit_done(&enc) == 1);
    enc.pending_kickoff_cnt = 1;
    timeout = true;
    assert(dpu_encoder_phys_cmd_wait_for_commit_done(&enc) == -ETIMEDOUT);
    started = true;
    assert(dpu_encoder_phys_cmd_wait_for_commit_done(&enc) == -ETIMEDOUT);
    started = false;
    enc.master = false;
    assert(!dpu_encoder_phys_cmd_wait_for_commit_done(&enc));
    enc.master = true;
    dsi0 = NULL;
    assert(dpu_encoder_phys_cmd_wait_for_commit_done(&enc) == 1);
    dsi0 = &enc;
    vermeer_panel_set_aod(false);
    assert(dpu_encoder_phys_cmd_wait_for_commit_done(&enc) == 1);
    assert(vermeer_aod_tx_waits() == 2);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "commit"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-O2",
                            "-x", "c", "-", "-o", str(binary)], input=code,
                           text=True, check=True)
            subprocess.run([binary], check=True)

    def test_transitions_and_packets(self):
        driver = (PANEL / "panel-xiaomi-vermeer-n11.c").read_text()

        def function(name, result="int"):
            start = driver.rindex(f"static {result} {name}(")
            return driver[start:driver.index("\n}", start) + 2]

        # Compile the actual transition and shared fingerprint tail with mock I/O.
        code = (HERE / "test_n11_doze.c").read_text().replace(
            "/* DRIVER */",
            driver[driver.index("#define MI_LHBM_OFF_FINGER_UP"):
                   driver.index("struct mi_disp_client {")]
            + function("n11_set_applied_locked", "void")
            + driver[driver.index("static const u16 vermeer_n11_aa_alpha["):
                     driver.index("static int vermeer_n11_send_lhbm_locked(")]
            + function("vermeer_n11_send_lhbm_locked")
            + "\n" + function("n11_apply_doze_locked")
            + "\n" + function("n11_fod_locked")
            + "\n" + driver[driver.index("enum n11_request {"):
                            driver.index("static int n11_fod_locked(")]
            + function("n11_aod_session_locked", "void")
            + function("n11_hold_locked")
            + function("n11_ambient_locked")
            + function("n11_request"))
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "n11"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-O2",
                            "-I", str(PANEL), "-x", "c", "-", "-o", str(binary)],
                           input=code, text=True, check=True)
            lines = subprocess.check_output([binary], text=True).splitlines()
        packets = dict(line.split() for line in lines)
        self.assertEqual(packets.keys(), EXPECTED.keys())
        for name, data in packets.items():
            with self.subTest(name=name):
                self.assertEqual(hashlib.sha256(bytes.fromhex(data)).hexdigest(),
                                 EXPECTED[name])

    def test_rail_handoff(self):
        driver = (PANEL / "panel-xiaomi-vermeer-n11.c").read_text()
        sections = [
            ("#define N11_SLEEP_IN_MS", "struct vermeer_n11_cmd {"),
            ("static bool n11_can_hold(", "static void n11_rail_off_work("),
            ("static void n11_drop_retained_locked(", "static void n11_fod_ready("),
            ("static int vermeer_n11_enable(", "static const struct drm_display_mode"),
        ]
        functions = "\n".join(driver[driver.index(start):driver.index(end)]
                              for start, end in sections)
        code = (HERE / "test_n11_rails.c").read_text().replace("/* DRIVER */", functions)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "rails"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-O2",
                            "-x", "c", "-", "-o", str(binary)], input=code,
                           text=True, check=True)
            subprocess.run([binary], check=True)
