# Track A-core (A0 + A1 + A2) — detection-core fixes

Branch `agent/a-core`, based on `3eae4f2` (docs: workplan). Items implemented
per `docs/workplan-p0-and-idf-port.md` (Track A, A0/A1/A2) and
`docs/findings-and-improvements.md` (F2/F3/F1).

**Provenance note:** the initial A0/A1/A2 implementation landed on this
branch from a concurrent agent session (commits `22bfd75`, `7b39091`,
`f91661d`). This session audited every change against the plan, added audit
fixes (`460b7fa`), verified both firmware builds from clean, built and ran
the host unit-test harness (`2da0279`), and wrote this report.

## What changed, per item

### A0 — F2: dead/recycled place slots corrupt devicePlaceCount (`src/brain.cpp`)
- `devicePlaceCount()`: counts only stats with `s.place < MAX_PLACES &&
  places[s.place].used` — stale rows can no longer merge two physical
  locations into one count.
- `sweepPlaceStats(slot)` (new): when a place slot is recycled, every
  device's `PlaceStat` rows pointing at that slot are killed and `curPlace`
  is reset to -1 if it pointed there. Called from the commit path
  (`commitPlace`) whenever a slot is reused.
- `recordSighting()` additionally refuses dead/out-of-range `placeIdx`
  (hardening beyond the plan).
- `simInject()` hardening (required for the acceptance to be meaningful):
  per-call AP nonce (repeated shots create 3 *unique* places each — the old
  generator repeated the same 3 fingerprints every call, so 12 > 10 and the
  forced eviction in the acceptance never happened), per-shot stat reset
  (one-shot semantics; without it the device's 8 stat slots saturate and
  shot 3+ fail with "tables full"), and a timestamp fix (old code computed
  `90 - p*40 - 20` min for p=2 → negative → future `lastMs`).

### A1 — F3: device-table eviction policy (`src/brain.cpp`, `src/brain.h`, `src/console.cpp`)
- `findDevice(create)` with a full table evicts instead of silently
  returning nullptr: victim = oldest `lastSeenMs` among devices that are
  NOT whitelisted, NOT alerted, and `devicePlaceCount() <= 1`
  (`pickEvictee(true)`); fallback = oldest non-whitelisted
  (`pickEvictee(false)`). Evict-then-insert.
- `nDevEvicted` counter (brain.h) + event
  `{"ev":"dev_evict","mac","id","ageMs","places","hits","total"}`; shown in
  the `devices` console header (`-- devices (N/48, evicted M) --`).
  Counter is reset by `wipe`.

### A2 — F1: place-churn stabilization
- **A2.1 runtime threshold** (`brain.cpp/h`, `config.h`, `console.cpp`,
  `README.md`): `PLACE_SIM_NEW` (0.90) → runtime `placeSimNew`, default
  **0.35** (`PLACE_SIM_NEW_DEFAULT`), NVS-persisted (`placeSim` key),
  lazily loaded; `placeSim` / `placeSim <0..1>` console command
  (`getPlaceSim()`/`setPlaceSim()`, rejects ≤0, >1, NaN); emits
  `{"ev":"place_sim","v":...}`. README tuning + console list updated.
- **A2.2 fingerprint hysteresis** (`radio_wifi.cpp updatePlace()` only):
  an AP from the *current* place's fingerprint stays in the new fingerprint
  unless it scans ≥ `PLACE_HYST_DB` (10 dB, `config.h`) below the weakest
  member; APs absent from the scan are not held (no evidence). Incumbents
  displace the weakest member and the set is re-sorted.
- **A2.3 two-scan confirmation** (`brain.cpp`, caller in `radio_wifi.cpp`):
  a scan dissimilar (< threshold) from all committed places stages a
  `pendingCand` and returns `PLACE_PENDING` (-2); the place commits only
  when the *next* scan is also dissimilar from all committed places AND
  similar (≥ threshold) to the candidate. `updatePlace()` keeps the
  previous `curPlace` during pending (sightings stay attributed for ~1
  cycle) and logs `{"ev":"place_pending",...}`. Matching a committed place
  drops the candidate; `dataWipe()` and `setPlaceSim()` clear it.
  `simInject()` commits directly via `commitPlace()` (one-shot bypass, noted
  in code).
- **A2.4 top-AP merge guard** (`brain.cpp commitPlace()`): before creating
  a place, if an existing place shares the strongest AP and Jaccard ≥
  `PLACE_MERGE_SIM` (0.5) → fold into it (`visits++`, `lastMs` refresh,
  emit `{"ev":"place_merge","id","top"}`) instead of creating a
  near-duplicate. (Candidate never held device stats, so nothing to
  redirect.) With the mobile default 0.35 this is dormant (J≥0.5 already
  matches); it is the safety net for strict bench thresholds (0.90) — the
  exact live failure mode from the findings (ids 0,5,6,8,9, same top AP).

### Audit-fix commit (`460b7fa`)
NaN-safe `setPlaceSim`, `n` clamped to `MAX_FP_APS` in
`findOrCreatePlace`/`commitPlace` (memcpy bound), `place_merge` event,
`simInject` clears any staged candidate (otherwise a pre-sim pending could
commit a phantom place afterwards — regression-tested in T8), README
console list gains `placeSim`.

## Build verification

    PYTHONPATH=/usr/lib/python3/dist-packages \
      /home/user/.pio-venv/bin/pio run -e ttgo-t-display -e esp32-s3

Both environments **SUCCESS** from a clean `.pio/build` (full rebuild):

| env | result | RAM | Flash |
|---|---|---|---|
| ttgo-t-display | SUCCESS | 21.7% | 47.4% |
| esp32-s3 | SUCCESS | 20.5% | 41.5% |

Warnings: **0 in `src/`** (clean full rebuild). The only warnings in the
log are the pre-existing NimBLE-Arduino `ble_hs.h:174` int-in-bool ones
(6 per env), identical to the pre-change baseline.

Environment quirks (not code): `intelhex` is missing from the pio venv —
export `PYTHONPATH=/usr/lib/python3/dist-packages` or the `bootloader.bin`
step fails with `ModuleNotFoundError` after a clean; incremental builds
don't hit it.

## Unit tests (host, no hardware)

    tools/a-core-tests/run.sh    # compiles src/brain.cpp unmodified vs a shim

**Result: 258 checks, 0 failed.**

- T1 — A0 acceptance, mirrors the plan verbatim: `wipe` + `sim tracker` ×4
  (12 place creations → 2 forced evictions): `countPlaces()==10`,
  `devicePlaceCount(SimAirTag)==3` (**not inflated**), no stat row points
  at a dead slot, `analyze()` alerts with `places=3`, score 0.64.
- T2 — dead/unused slot is not counted; `recordSighting` refuses it.
- T3 — recycle sweep: 11th commit evicts the oldest place; device stat row
  killed, `curPlace` fixed to -1.
- T4 — A1 policy: at 48/48, oldest harmless one-placer evicted
  (`dev_evict`, `nDevEvicted==1`); whitelisted/alerted/2-place devices
  protected; insertion keeps working post-saturation; all-pinned table
  refuses safely; all-alerted table falls back to oldest non-whitelisted.
- T5 — A2.1: 0.35 default, set/persist round-trip (`placeSim` key), 0/1.5/NaN
  rejected.
- T6 — A2.3: single scan only stages (`PLACE_PENDING`, `countPlaces()==0`);
  second agreeing scan commits; alternating glitches never commit; return
  to a committed place drops the candidate.
- T7 — A2.4: same top AP, J=0.6, threshold 0.9 → merged into the existing
  place (visits folded, count stays 1, `place_merge` event).
- T8 — `simInject` commits directly (3 places immediately) and invalidates
  any staged candidate.

Host-toolchain note: this machine has no `g++` and no libstdc++ headers;
`run.sh` borrows the gcc-11 `cc1plus` from the gnome snap
(`-B/snap/gnome-42-2204/247/usr/lib/gcc/x86_64-linux-gnu/11`) plus the
host's gcc-13 internal headers and links `libstdc++.so.6` directly. The
shim avoids all C++ std headers. Plain `g++` is used automatically where
available. A2.2 (hysteresis) lives in the `esp_wifi` scan path and needs
the hardware bench — not host-testable.

## Deviations from the plan (and why)

1. **simInject stat reset + AP nonce** (A0): the acceptance assumes "each
   call creates 3 unique fake places → 12 > 10 → forced eviction"; the old
   generator repeated identical fingerprints per call (dedup → only 3
   places ever) and the 8 stat slots saturate ("tables full" from shot 3).
   Reset + nonce make the scripted acceptance real; sim stays one-shot.
2. **Pending returns `PLACE_PENDING` (-2), not -1** (A2.3): -1 already
   means "no place" (`curPlace`); `updatePlace` keeps the previous
   confirmed `curPlace` during the ~1-cycle confirmation instead of
   un-attributing sightings — cheaper and within the plan's intent.
3. **Merge guard emits `place_merge`** (A2.4): plan asked for the merge
   only; the event makes the stationary-desk acceptance ("zero place_new
   after the first") observable.
4. **`recordSighting` rejects dead place indices** (A0): extra hardening so
   a race (sighting vs recycle) cannot resurrect a stale row.
5. **Lazy `placeSimLoad()`** (A2.1): threshold loads from NVS on first use
   rather than in `wlLoad()` (main.cpp is untouchable; NVS timing).
6. **`nDevEvicted` reset by `wipe`**: keeps repeated bench runs readable;
   STATUS/hardware acceptance runs use it per-session.

## Hardware acceptance steps (for the orchestrator)

Flash `ttgo-t-display` (serial console, 115200). All serial commands one
line, lowercase.

1. **A0 (F2)** — `wipe`, then `sim tracker AABBCCDDEE11` × 4.
   - `devices` → `SimAirTag ... places=3` (not 8/12/inflated);
   - `alerts` → `{"ev":"ALERT",...,"places":3}` fires;
   - `places` → 10 rows, no duplicate/ghost tops;
   - serial shows 12 × `place_new` (ids recycled twice).
2. **A1 (F3)** — 30 min live bench (neighbors): `STATUS`/`devices` header
   saturates near `48/48`; afterwards NEW wifi MACs still appear in
   `devices` (insertion works post-saturation); `dev_evict` events flow
   (mac/id/ageMs/places/hits/total); a `sim tracker` device is never
   evicted (alerted ⇒ protected).
3. **A2.1** — `placeSim` → `placeSim=0.35`; `placeSim 0.90` → `place_sim`
   event; power-cycle → still 0.90 (NVS); `placeSim 0.35` to restore;
   garbage (`placeSim 2`, `placeSim nan`) → usage line, value unchanged.
4. **A2 stationary (F1 killer)** — ≥ 30 min on a desk: after the first
   place, ZERO further `place_new` (transient `place_pending` lines are
   fine, `place_merge` possible); neighbor devices hold `places=1`; NO
   stationary-neighbor ALERTs (the `DA:4B… 0.53`-class session must not
   repeat); `sim tracker AABBCCDDEE22` still ALERTs afterwards.
5. **A2 mobile** — one walk around the block: ≥ 1 new committed place
   within ≤ 2 scan cycles (~45 s) of leaving (a `place_new` after the
   confirming scan, or `place_merge` if it folds); returning home
   re-matches the original place id.
6. Optional regression: repeat step 1 after step 5 (table churn under
   real places).

STATUS: DONE
