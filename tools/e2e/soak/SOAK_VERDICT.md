# 24h Soak — Final Verdict

**Run:** 2026-08-17 22:33 → 2026-08-18 21:22 (~22.8 h) · S3FN8 persistent-link
carry mode · P30 harness · TTGO fake-AirTag advertising · dwell 300 ms
**Firmware:** post-N1–N6 fixes (`455cce0`) — record packing, pump-during-
sniff, assoc capture, DS-IE channel, UART buffer.

## Verdict: PASS — all B5 criteria met

| Criterion | Target | Result |
|---|---|---|
| Uptime / crashes | no abort, no reboot | ✅ 3,502 radio cycles, 0 aborts, 0 reboots |
| Heap | flat | ✅ **144,956 B start → 144,956 B end** (±100 B oscillation) |
| Link continuity | persistent | ✅ 2 sessions in 22.8 h: one HCI blip (status 22) at +18.2 h, auto-recovered in 12 s, session #2 held 4.6 h+ since |
| Record loss | minimal | ✅ **14 drops / 89,375 records = 0.016%** (0 growth trend; cluster at the reconnect window) |
| Detection quality | no stationary churn | ✅ **2 places in 23 h stationary** (pre-fix: 5 places/30 min), 9 pending-rejected candidates, 0 false alerts |
| Assoc capture (F12) | works in wild | ✅ **46 real association events** captured organically overnight |
| Throughput | sustained | ✅ ~65 records/min: 41.5k BLE_ADV, 5.5k probes, 14.2k STA, 28.1k beacons |

The F13 fix held at 40× the original test scale. The F1 place-stabilization
fix held for 45× the original failure window. Persistent link (B0) is
production-viable on this hardware.

## New findings

### F15 — Device-table thrash in Find My-dense environments (P1)
**24,165 evictions in 23 h** (~1,050/h, accelerating to ~1,375/h in dense
hours). This environment has multiple real Find My devices rotating MACs
every ~15 min; every rotation = new FM-fingerprint row = instant eviction
pressure on the 48-slot table (rows seen being evicted 2 s–2 min after
creation; the fake-AirTag row was evicted 22× and survived only because it
advertises continuously). Consequences:
- **Carry mode: low impact** — the phone DB is the record store; all raw
  records streamed regardless of local table state. Local place
  attribution for sparse devices degrades.
- **Sentinel mode: HIGH impact** — sparse devices (seen hourly) lose
  history between sightings → under-detection. The standalone brain can't
  track rotating FM identities in dense environments at MAX_DEVICES=48.

**Fix (cheap, big win):** raise MAX_DEVICES on S3 builds (Device ≈ 130 B;
48→256 costs ~27 KB against 175 KB free — RAM is at 20%) + protect
fingerprinted/FM rows from eviction (they are exactly the
rotation-tracking class the detector exists for) + log protected-skip
counters. Also consider: coalesce FM rows by fingerprint age-out (rows
whose fingerprint hasn't rotated in >24 h can be aged harder).

### F16 — One BLE supervision disconnect at +18.2 h (P3, informational)
`DISCONNECTED (status=22)` → immediate reconnect raced a 133 → clean
reconnect 12 s later. Self-recovered without monitor intervention.
Frequency: 1/23 h — acceptable; note for the app's reconnect UX (expect
occasional blips; the rescan+direct-connect strategy already handles it).

### F13 residual (P3)
14 drops total, 8 clustered at the reconnect flush (backlog burst on
resubscribe outrunning notifications briefly). Optional: pace the initial
flush (drain at fixed notify rate for the first second after subscribe).

## Evidence
`tools/e2e/soak/` — rotated gzipped serial hours, key-event log, phone
summary log, status log (10-min monitor samples).
