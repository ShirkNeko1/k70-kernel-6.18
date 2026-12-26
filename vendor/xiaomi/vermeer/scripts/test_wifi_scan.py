# SPDX-License-Identifier: GPL-2.0-only
"""Exercise terminal scan events in the Kiwi scan dispatcher."""
import unittest

from test_kiwi import WLAN, run_c


class WifiScanTest(unittest.TestCase):
    def test_terminal_event_before_started(self):
        src = (WLAN / 'qca-wifi-host-cmn/umac/scan/dispatcher/src/wlan_scan_utils_api.c').read_text()
        start = src.index('bool util_is_scan_completed(')
        run_c(r"""
#include <assert.h>
#include <stdbool.h>
enum { SCAN_EVENT_TYPE_STARTED, SCAN_EVENT_TYPE_DEQUEUED,
       SCAN_EVENT_TYPE_START_FAILED, SCAN_EVENT_TYPE_COMPLETED };
enum { SCAN_REASON_COMPLETED, SCAN_REASON_CANCELLED };
struct scan_event { int type, reason; };
""" + src[start:src.index('\n}', start)+2] + r"""
int main(void)
{
    struct scan_event e = {SCAN_EVENT_TYPE_START_FAILED, SCAN_REASON_CANCELLED};
    bool ok = true;
    assert(util_is_scan_completed(&e, &ok) && !ok);
    e.type = SCAN_EVENT_TYPE_DEQUEUED;
    e.reason = SCAN_REASON_COMPLETED;
    assert(util_is_scan_completed(&e, &ok) && !ok);
    e.type = SCAN_EVENT_TYPE_STARTED;
    assert(!util_is_scan_completed(&e, &ok) && !ok);
    e.type = SCAN_EVENT_TYPE_COMPLETED;
    assert(util_is_scan_completed(&e, &ok) && ok);
    e.reason = SCAN_REASON_CANCELLED;
    assert(util_is_scan_completed(&e, &ok) && !ok);
}
""")
