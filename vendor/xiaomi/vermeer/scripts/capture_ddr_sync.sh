#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run once while awake. Reading ACK ddr_stats may issue a QMP freqsync.
set -eu
cd "${1:-/sys/kernel/debug/qcom_stats}"
echo '--- raw before ---'
cat vermeer_sleep
echo '--- ACK ddr_stats ---'
rc=0
cat ddr_stats || rc=$?
echo "--- raw after (ddr_stats rc=$rc) ---"
cat vermeer_sleep
exit "$rc"
