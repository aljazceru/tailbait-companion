#!/bin/bash
# Summarize a completed (or in-progress) soak run. Run anytime:
#   bash tools/e2e/soak/soak_summarize.sh
OUT=/tmp/soak
echo "=== TB soak summary ($(date)) ==="
echo "-- duration: first status $(head -1 $OUT/status.log 2>/dev/null | cut -d' ' -f1-2) -> last $(tail -1 $OUT/status.log 2>/dev/null | cut -d' ' -f1-2)"
echo "-- restarts/stalls:"
grep -c RESTARTED $OUT/status.log 2>/dev/null | sed 's/^/   harness restarts: /'
grep -c STALLED $OUT/status.log 2>/dev/null | sed 's/^/   s3 stalled intervals: /'
echo "-- phone record totals (latest REPORT):"
grep -a REPORT $OUT/phone_summary.log 2>/dev/null | tail -1
echo "-- first/last REPORT delta (records growth over run):"
grep -a REPORT $OUT/phone_summary.log 2>/dev/null | sed -n '1p;$p'
echo "-- heap trend (first vs last STATUS):"
grep -a "heap=" $OUT/phone_summary.log 2>/dev/null | sed -n '1p;$p'
echo "-- drops trend:"
grep -a "drops=" $OUT/phone_summary.log 2>/dev/null | tail -3
echo "-- alerts:"
grep -a ALERT $OUT/phone_summary.log 2>/dev/null | wc -l
echo "-- S3 reboots (unexpected):"
grep -c "boot" $OUT/s3_key_events.log 2>/dev/null
echo "-- crashes:"
grep -aicE "abort|guru|stack" $OUT/s3_key_events.log 2>/dev/null
echo "-- device evictions observed:"
grep -ac dev_evict $OUT/s3_key_events.log 2>/dev/null
echo "-- place events:"
grep -ac place_new $OUT/s3_key_events.log 2>/dev/null | sed 's/^/   new: /'
grep -ac place_merge $OUT/s3_key_events.log 2>/dev/null | sed 's/^/   merged: /'
