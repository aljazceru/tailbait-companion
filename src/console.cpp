#include "console.h"
#include "config.h"
#include "brain.h"
#include "link.h"
#include "radio_ble.h"
#include "radio_wifi.h"
#include "ui.h"
#include "util.h"

static String inBuf;

static void cmdDevices() {
  jout("-- devices (" + String(usedDeviceCount()) + "/" + String(MAX_DEVICES) +
       ", evicted " + String(nDevEvicted) + ") --");
  for (auto& d : devices) {
    if (!d.used) continue;
    char macS[18]; hexMac(d.key, macS, sizeof(macS));
    jout(String(d.label) + " mac=" + macS + " kind=" +
         (d.kind == K_BLE ? "ble" : d.kind == K_WIFI_STA ? "wifi" : "shadow") +
         " places=" + String(devicePlaceCount(d)) +
         " rssi=" + String(d.highestRssi) + " hits=" + String(d.hits) +
         " score=" + String(d.lastScore, 2) +
         (d.whitelisted ? " WL" : "") +
         (d.isTracker ? " TRK" : "") +
         (d.findMySeparated ? " SEP!" : ""));
  }
}

static void cmdPlaces() {
  jout("-- places (" + String(countPlaces()) + ") --");
  for (uint8_t i = 0; i < MAX_PLACES; i++) {
    if (!places[i].used) continue;
    char b[18]; hexMac(places[i].macs[0], b, sizeof(b));
    jout("P" + String(i) + " aps=" + String(places[i].nAps) +
         " visits=" + String(places[i].visits) + " top=" + b);
  }
}

static bool parseMac(const String& hex, uint8_t out[6]) {
  String m = hex; m.replace(":", "");
  if (m.length() != 12 ||
      sscanf(m.c_str(), "%2hhx%2hhx%2hhx%2hhx%2hhx%2hhx",
             &out[0], &out[1], &out[2], &out[3], &out[4], &out[5]) != 6)
    return false;
  return true;
}

static void handleCmd(const String& line) {
  String s = line; s.trim();
  if (s == "help") {
    jout("cmds: devices | places | alerts | sim [tracker|phone] <MAC>");
    jout("      wl | wl add <MAC> | wl clear | wipe");
    jout("      placeSim [0..1] | mode [carry|sentinel] | dwell [ms]");
    jout("      link | tsync <epochSec>");
  } else if (s.startsWith("sim")) {
    String arg = s.substring(4); arg.trim();
    bool tracker = arg.startsWith("tracker");
    String macS = arg;
    if (tracker) macS = arg.substring(8);
    else if (arg.startsWith("phone")) macS = arg.substring(6);
    macS.trim();
    uint8_t mac[6];
    if (!parseMac(macS, mac)) { jout("usage: sim [tracker|phone] aabbccddeeff"); return; }
    if (simInject(tracker, mac)) {
      jout("{\"ev\":\"sim\",\"mac\":\"" + macS + "\",\"places\":3}");
      analyze();
      ui::showAlerts();
    } else jout("tables full");
  } else if (s == "devices") cmdDevices();
  else if (s == "places") cmdPlaces();
  else if (s == "alerts") analyze();
  else if (s == "wl") {
    jout("whitelist (" + String(wlCount) + "):");
    for (size_t i = 0; i < wlCount; i++) {
      char b[18]; hexMac(whitelist[i], b, sizeof(b));
      jout("  " + String(b));
    }
  } else if (s.startsWith("wl add ")) {
    uint8_t mac[6];
    String m = s.substring(7);
    if (parseMac(m, mac)) {
      char b[18]; hexMac(mac, b, sizeof(b));
      jout(String(wlAdd(mac) ? "added " : "full: ") + b);
    } else jout("format: wl add AA:BB:CC:DD:EE:FF");
  } else if (s == "wl clear") { wlClear(); jout("whitelist cleared"); }
  else if (s == "wipe") { dataWipe(); jout("data wiped"); }
  else if (s.startsWith("placeSim")) {   // A2.1: runtime new-place threshold
    String v = s.substring(8); v.trim();
    if (v.length()) {
      float f = v.toFloat();
      if (f > 0 && f <= 1) setPlaceSim(f);
      else jout("usage: placeSim <0..1>  (0.35 mobile, 0.90 strict bench)");
    } else jout("placeSim=" + String(getPlaceSim(), 2));
  }
  else if (s == "mode") {
    jout(String("mode=") + (clink::mode() == MODE_CARRY ? "carry" : "sentinel"));
  } else if (s == "mode carry") clink::setMode(MODE_CARRY);
  else if (s == "mode sentinel") clink::setMode(MODE_SENTINEL);
  else if (s.startsWith("dwell")) {
    String v = s.substring(6); v.trim();
    if (v.length()) clink::setDwellMs((uint16_t)v.toInt());
    else jout("dwell=" + String(clink::dwellMs()) + "ms");
  } else if (s == "link") {
    jout(String("{\"link\":{\"connected\":") + (clink::connected() ? 1 : 0) +
         ",\"subscribed\":" + (clink::subscribed() ? 1 : 0) +
         ",\"tsync\":" + (clink::timeSynced() ? 1 : 0) +
         ",\"mode\":\"" + (clink::mode() == MODE_CARRY ? "carry" : "sentinel") + "\"" +
         ",\"dwell\":" + String(clink::dwellMs()) + "}}");
  } else if (s.startsWith("tsync ")) {
    String v = s.substring(6); v.trim();
    // console convenience: epoch SECONDS (CTRL characteristic takes ms)
    uint64_t ms = (uint64_t)v.toInt() * 1000ULL;
    clink::syncTimeMs(ms);
  } else if (s.length()) jout("unknown cmd (help)");
}

void consoleFeed(char c) {
  if (c == '\n' || c == '\r') {
    if (inBuf.length()) { handleCmd(inBuf); inBuf = ""; }
    return;
  }
  if (inBuf.length() < 96) inBuf += c;
}
