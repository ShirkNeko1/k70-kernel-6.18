# SPDX-License-Identifier: GPL-2.0-only
"""Exercise Kiwi PNO lifetime and Android scheduled scan plans."""
import unittest

from test_kiwi import WLAN, run_c

CMN = WLAN / 'qca-wifi-host-cmn'


class PnoTest(unittest.TestCase):
    def test_scan_lifetime(self):
        src = (CMN / 'umac/scan/dispatcher/src/wlan_scan_ucfg_api.c').read_text()
        start = src.index('QDF_STATUS ucfg_scan_pno_start(')
        stop = src.index('QDF_STATUS ucfg_scan_pno_stop(')
        run_c(r"""
#include <assert.h>
#include <stdbool.h>
typedef int QDF_STATUS;
enum { QDF_STATUS_SUCCESS, QDF_STATUS_E_INVAL, QDF_STATUS_E_ALREADY };
struct scan_vdev_obj { bool pno_in_progress; };
struct wlan_objmgr_vdev { struct scan_vdev_obj *scan; };
struct pno_scan_req_params { int id; };
#define wlan_get_vdev_scan_obj(v) ((v)->scan)
#define scm_err(...) ((void)0)
#define scm_debug(...) ((void)0)
#define QDF_IS_STATUS_ERROR(s) ((s) != QDF_STATUS_SUCCESS)
static int starts, stops, err;
#define tgt_scan_pno_start(v, req) (starts++, err)
#define tgt_scan_pno_stop(v, id) (stops++, err)
""" + src[start:src.index('\n}', start)+2] + '\n' + src[stop:src.index('\n}', stop)+2] + r"""
int main(void)
{
    struct scan_vdev_obj scan = {};
    struct wlan_objmgr_vdev v = {};
    struct pno_scan_req_params req = {};
    assert(ucfg_scan_pno_start(&v, &req) == QDF_STATUS_E_INVAL);
    assert(ucfg_scan_pno_stop(&v) == QDF_STATUS_E_INVAL);
    v.scan = &scan;
    err = 7;
    assert(ucfg_scan_pno_start(&v, &req) == err && !scan.pno_in_progress);
    err = 0;
    assert(!ucfg_scan_pno_start(&v, &req) && scan.pno_in_progress);
    assert(ucfg_scan_pno_start(&v, &req) == QDF_STATUS_E_ALREADY && starts == 2);
    err = 7;
    assert(ucfg_scan_pno_stop(&v) == err && scan.pno_in_progress);
    err = 0;
    assert(!ucfg_scan_pno_stop(&v) && !scan.pno_in_progress);
    assert(!ucfg_scan_pno_stop(&v) && stops == 2);
}
""")

    def test_android_scan_plans(self):
        src = (CMN / 'os_if/linux/scan/src/wlan_cfg80211_scan.c').read_text()
        start = src.index('static void\nwlan_config_sched_scan_plan(')
        header = (CMN / 'umac/scan/dispatcher/inc/wlan_scan_public_structs.h').read_text()
        limit = next(line for line in header.splitlines()
                     if line.startswith('#define SCAN_PNO_MAX_PLAN_REQUEST '))
        run_c(limit + r"""
#include <assert.h>
#define MSEC_PER_SEC 1000
struct wlan_objmgr_psoc { int enabled; };
struct pno_scan_req_params { int fast_scan_period, slow_scan_period, fast_scan_max_cycles; };
struct cfg80211_sched_scan_request {
    int n_scan_plans;
    struct { int interval, iterations; } scan_plans[3];
};
#define ucfg_scan_get_user_config_sched_scan_plan(p) ((p)->enabled)
static int errors;
#define osif_err(...) (errors++)
""" + src[start:src.index('\n}', start)+2] + r"""
int main(void)
{
    struct wlan_objmgr_psoc p = {};
    struct cfg80211_sched_scan_request r = { 1, {{20, 5}, {120, 0}} };
    for (p.enabled = 0; p.enabled <= 1; p.enabled++) {
        for (r.n_scan_plans = 1; r.n_scan_plans <= 2; r.n_scan_plans++) {
            struct pno_scan_req_params out = {};
            int dual = p.enabled && r.n_scan_plans == 2;
            wlan_config_sched_scan_plan(&p, &out, &r);
            assert(!errors && out.fast_scan_period == 20000);
            assert(out.fast_scan_max_cycles == (dual ? 5 : 1));
            assert(out.slow_scan_period == (dual ? 120000 : 20000));
        }
    }
    p.enabled = 1;
    r.n_scan_plans = 3;
    struct pno_scan_req_params out = {};
    wlan_config_sched_scan_plan(&p, &out, &r);
    assert(errors == 1 && !out.fast_scan_period && !out.slow_scan_period);
}
""")
