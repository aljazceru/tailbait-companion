#!/usr/bin/env python3
"""Host-side unit test of ble::parseAppleMd (A3.1).

Extracts the exact function text from src/radio_ble.cpp into a standalone
host TU, compiles it, and asserts behavior for the Find My layout:
  md = 4C 00 | 12 | 19 | status | pubkey[22] | pad[2]
"""
import re
import subprocess
import sys
import tempfile
import os

SRC = os.path.join(os.path.dirname(__file__), "..", "..", "..", "src", "radio_ble.cpp")

with open(SRC) as f:
    text = f.read()

m = re.search(
    r"(bool parseAppleMd\(const uint8_t\* md, size_t len, AppleParse& out\) \{.*?\n\})",
    text,
    re.S,
)
assert m, "parseAppleMd not found in radio_ble.cpp"
fn = m.group(1)

# Adapt C++ reference to a C pointer so the exact body can run under the C
# frontend (no host g++ in this environment; the real C++ build is covered by
# `pio run`). Logic is unchanged — only `out.` becomes `out->`.
fn = fn.replace("AppleParse& out", "AppleParse* out").replace("out.", "out->")

struct_code = """
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
typedef struct AppleParse {
    bool        isTracker;
    bool        separated;
    bool        useFmKey;
    uint8_t     fmKey[5];
    const char* typeLabel;
} AppleParse;
"""

cases = r"""
static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } } while (0)

int main() {
    // valid Find My frame, separated
    uint8_t md1[29] = {0x4C,0x00,0x12,0x19,0x04, 0xAA,0xBB,0xCC,0xDD,0xEE,
                       1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19};
    { AppleParse ap; memset(&ap, 0, sizeof ap); bool ok = parseAppleMd(md1, sizeof md1, &ap);
      CHECK(ok, "FM frame recognized");
      CHECK(ap.isTracker, "FM isTracker");
      CHECK(ap.separated, "FM separated (0x04)");
      CHECK(!strcmp(ap.typeLabel, "AirTag/FM"), "FM label");
      CHECK(ap.useFmKey, "FM useFmKey");
      CHECK(ap.fmKey[0]==0xAA && ap.fmKey[4]==0xEE, "FM key = md[5..9]");
    }
    // same but not separated (status 0x00) — key must be unchanged (md[5] offset)
    uint8_t md2[29]; memcpy(md2, md1, sizeof md1); md2[4] = 0x00;
    { AppleParse ap; memset(&ap, 0, sizeof ap); bool ok = parseAppleMd(md2, sizeof md2, &ap);
      CHECK(ok && ap.isTracker && !ap.separated, "FM not separated");
      CHECK(ap.useFmKey && ap.fmKey[0]==0xAA && ap.fmKey[4]==0xEE,
            "key stable across status flip (md[5..9], not md[4..8])");
    }
    // status byte with only bit2 clear but other bits set (0x1B=11011: no bit2)
    uint8_t md3[29]; memcpy(md3, md1, sizeof md1); md3[4] = 0x1B;
    { AppleParse ap; memset(&ap, 0, sizeof ap); parseAppleMd(md3, sizeof md3, &ap);
      CHECK(!ap.separated, "status 0x1B has no bit2 -> not separated");
    }
    // status 0x07: other bits set AND bit2 set -> separated
    memcpy(md3, md1, sizeof md1); md3[4] = 0x07;
    { AppleParse ap; memset(&ap, 0, sizeof ap); parseAppleMd(md3, sizeof md3, &ap);
      CHECK(ap.separated, "status 0x07 has bit2 -> separated");
    }
    // Find My with exactly 10 bytes (cid+type+len+status+5 key bytes)
    { AppleParse ap; memset(&ap, 0, sizeof ap); uint8_t md[10] = {0x4C,0x00,0x12,0x19,0x04, 1,2,3,4,5};
      bool ok = parseAppleMd(md, 10, &ap);
      CHECK(ok && ap.useFmKey && ap.fmKey[4]==5, "minimal 10B FM frame");
    }
    // Find My truncated: 9 bytes -> tracker+separated but no key
    { AppleParse ap; memset(&ap, 0, sizeof ap); uint8_t md[9] = {0x4C,0x00,0x12,0x19,0x04, 1,2,3,4};
      bool ok = parseAppleMd(md, 9, &ap);
      CHECK(ok && ap.isTracker && ap.separated && !ap.useFmKey, "9B FM: no key");
    }
    // 8 bytes: type present but no status byte -> unrecognized
    { AppleParse ap; memset(&ap, 0, sizeof ap); uint8_t md[8] = {0x4C,0x00,0x12,0x19,0x04,1,2,3};
      // len>=5 here; this is actually recognized with no key:
      bool ok = parseAppleMd(md, 8, &ap);
      CHECK(ok && ap.isTracker && !ap.useFmKey, "8B FM: tracker, no key");
    }
    // 4 bytes: type+len only -> not recognized (no status)
    { AppleParse ap; memset(&ap, 0, sizeof ap); uint8_t md[4] = {0x4C,0x00,0x12,0x19};
      CHECK(!parseAppleMd(md, 4, &ap), "4B Apple md rejected");
    }
    // wrong company id
    { AppleParse ap; memset(&ap, 0, sizeof ap); uint8_t md[10] = {0x4D,0x00,0x12,0x19,0x04, 1,2,3,4,5};
      CHECK(!parseAppleMd(md, 10, &ap), "non-Apple cid rejected");
    }
    // iBeacon
    { AppleParse ap; memset(&ap, 0, sizeof ap); uint8_t md[25] = {0x4C,0x00,0x02,0x15, 1,2,3,4, 5,6,7,8,
                                         9,10,11,12,13,14,15,16,17,18,19,20,21};
      bool ok = parseAppleMd(md, 25, &ap);
      CHECK(ok && !strcmp(ap.typeLabel, "iBeacon"), "iBeacon label");
      CHECK(!ap.isTracker && !ap.useFmKey && !ap.separated, "iBeacon flags");
    }
    // Apple, unknown type
    { AppleParse ap; memset(&ap, 0, sizeof ap); uint8_t md[10] = {0x4C,0x00,0x10,0x19,0x04, 1,2,3,4,5};
      CHECK(!parseAppleMd(md, 10, &ap), "unknown Apple type rejected");
    }
    // too short entirely
    { AppleParse ap; memset(&ap, 0, sizeof ap); uint8_t md[2] = {0x4C,0x00};
      CHECK(!parseAppleMd(md, 2, &ap), "2B md rejected");
    }
    if (failures) { printf("%d FAILURES\n", failures); return 1; }
    printf("parseAppleMd: all cases passed\n");
    return 0;
}
"""

with tempfile.TemporaryDirectory() as d:
    path = os.path.join(d, "t.c")
    with open(path, "w") as f:
        f.write(struct_code + fn + cases)
    # NOTE: the function body is C-compatible (bool/memcpy only), so we can
    # exercise its exact text via the C frontend (no host g++ here); the real
    # C++ build is covered by `pio run`.
    r = subprocess.run(["gcc", "-x", "c", "-std=gnu11", "-Wall", "-Wextra", "-o",
                        os.path.join(d, "t"), path], capture_output=True, text=True)
    if r.returncode:
        print(r.stderr)
        sys.exit(1)
    r = subprocess.run([os.path.join(d, "t")])
    sys.exit(r.returncode)
