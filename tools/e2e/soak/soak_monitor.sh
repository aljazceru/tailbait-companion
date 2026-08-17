#!/bin/bash
# Soak monitor: health checks every 10 min, harness auto-restart, status log.
ADB=/usr/lib/android-sdk/platform-tools/adb
OUT=/tmp/soak
mkdir -p $OUT
while true; do
    ts=$(date '+%F %T')
    # S3 serial fresh? (last hourly file mtime)
    last=$(ls -t $OUT/s3_serial_*.log 2>/dev/null | head -1)
    if [ -n "$last" ]; then
        age=$(( $(date +%s) - $(stat -c %Y "$last") ))
    else
        age=999999
    fi
    s3="OK"
    [ $age -gt 300 ] && s3="STALLED(${age}s)"
    # harness alive?
    pid=$($ADB shell pidof com.tailbait.e2e 2>/dev/null | tr -d '\r')
    if [ -z "$pid" ]; then
        $ADB shell am start -n com.tailbait.e2e/.MainActivity >/dev/null 2>&1
        har="RESTARTED"
    else
        har="alive($pid)"
    fi
    # battery + last phone stats
    bat=$($ADB shell dumpsys battery 2>/dev/null | grep -m1 level | tr -d ' \r')
    rep=$(grep -a REPORT $OUT/phone_summary.log 2>/dev/null | tail -1 | grep -oE "records=[0-9]+ \(.*ctrlWrites=[0-9]+" | head -c 120)
    echo "$ts s3=$s3 harness=$har $bat | $rep" >> $OUT/status.log
    sleep 600
done
