#!/usr/bin/env python3
"""S3 serial capture with hourly rotation + key-event master log."""
import serial, time, gzip, os, sys

OUT = "/tmp/soak"
os.makedirs(OUT, exist_ok=True)
KEY = ("STATUS", "ALERT", "link_", "boot", "place_", "mode", "dwell",
       "tsync", "dev_evict", "place_merge", "reboot", "abort", "Guru")

s = serial.Serial("/dev/ttyUSB0", 115200, timeout=0.2)
master = open(f"{OUT}/s3_key_events.log", "a", buffering=1)
start = time.time()
while True:
    hour = time.strftime("%Y%m%d_%H")
    path = f"{OUT}/s3_serial_{hour}.log"
    f = open(path, "a", buffering=1)
    while time.strftime("%Y%m%d_%H") == hour:
        b = s.read(16384)
        if not b:
            continue
        txt = b.decode(errors="replace")
        f.write(txt)
        for line in txt.splitlines():
            if any(k in line for k in KEY):
                ts = time.strftime("%H:%M:%S")
                master.write(f"{ts} {line}\n")
    f.close()
    # gzip the completed hour
    try:
        with open(path, "rb") as i, gzip.open(path + ".gz", "wb") as o:
            o.writelines(i)
        os.remove(path)
    except FileNotFoundError:
        pass
