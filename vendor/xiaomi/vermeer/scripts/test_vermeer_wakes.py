# SPDX-License-Identifier: GPL-2.0-only
import unittest
from vermeer_wakes import replay

PS = '2403 1000 system_server'
ALARM = 'ELAPSED_WAKEUP #1: Alarm{a type 2 origWhen 201 whenElapsed 201 example.app}'
LOG = """PM: suspend entry
K70Alarm: ms=100 delta_us=100000 type=1 source=timerfd cookie=24 setter=2403 uid=1000 reject=1
K70Timer: ms=208 cookie=24 clock=9 creator=2403 setter=2403 uid=1000 fd=288 arm=2 armed_ms=150 delay_ms=50 interval_ms=0
K70Touch: ms=210 stage=sync irq=0 contacts=0 fod=0
Abort: Pending Wakeup Sources: event4
PM: suspend exit"""


class Attribution(unittest.TestCase):
    def test_timer_and_input(self):
        rows = ' '.join(replay(LOG, PS, PS, ALARM))
        self.assertIn('deadline_candidate=example.app', rows)
        self.assertIn('boot_delta_ms=8', rows)
        self.assertIn('alarm_delta_ms=8 suspend_reject=1', rows)
        self.assertIn('event4_abort=1 irq=0 irq_sync=0', rows)

    def test_pid_change_and_nonwake(self):
        rows = ' '.join(replay(LOG.replace('clock=9', 'clock=1'), PS, '', ALARM))
        self.assertIn('deadline_candidate=unknown', rows)
        self.assertIn('setter=unstable', rows)
        self.assertNotIn('boot_delta_ms', rows)
