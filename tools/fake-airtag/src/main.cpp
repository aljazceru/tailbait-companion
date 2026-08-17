/**
 * fake-airtag — AirTag emulation beacon (TailBait A3 verification rig).
 *
 * Emits legacy BLE advertisements whose manufacturer data mirrors an Apple
 * Find My "offline finding" frame:
 *
 *   4C 00 | 12 | 19 | status | pubkey[6] | pad[16] | hint[2]     (29 bytes)
 *
 * A real AirTag sends a 22-byte rotating public key; the companion parser
 * (ble::parseAppleMd) fingerprints only md[5..9] and ignores the rest, so 6
 * random key bytes + zero padding is enough for the rig.
 *
 * Serial console @115200 (line commands, feedback prefixed "FAKE:"):
 *   sep on|off   status byte 0x04 / 0x00 (separated from owner)
 *   rot          NEW random pubkey AND new random MAC — full deinit/reinit
 *                (classic ESP32 NimBLE cannot swap the address live)
 *   rotmac       new random MAC only, SAME pubkey — key-continuity probe
 *                (receiver must keep the same device row: hits++)
 *   stop|start   halt / resume advertising
 *   status       dump current state
 *
 * The TTGO T-Display classic has no user-controllable LED, so command
 * feedback is serial-only (LED code kept for boards that have one).
 */
#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_system.h>   // esp_random / esp_fill_random

// ---------------- Find My manufacturer data ----------------
static const uint8_t MD_LEN   = 29;   // company(2) type(1) len(1) payload(25)
static const uint8_t FM_TYPE  = 0x12;
static const uint8_t FM_LEN   = 0x19;
static uint8_t md[MD_LEN];
static uint8_t status = 0x04;         // boot state: separated (per brief)
static bool   running = true;

// NimBLE address value[] is little-endian: val[5] is the MSB on air.
// Static-random addresses need the top two bits of the MSB set (0xC0..).
static uint8_t mac[6];

static void randomMac() {
  esp_fill_random(mac, 6);
  mac[5] = 0xC0 | (mac[5] & 0x3F);
}

static void randomKey() {          // 6 random pubkey bytes at md[5..10]
  esp_fill_random(md + 5, 6);
}

static void rebuildMd() {
  // header + status; md[5..10] (pubkey) is PRESERVED — callers set it via
  // randomKey() before/without touching it. pad + hint stay zero.
  memset(md + 11, 0, MD_LEN - 11);
  md[0] = 0x4C; md[1] = 0x00;      // Apple, little-endian
  md[2] = FM_TYPE; md[3] = FM_LEN;
  md[4] = status;
}

// ---------------- stack (de)init with custom address ----------------
// The whole stack is torn down and rebuilt on MAC change: on the classic
// ESP32 the controller rejects an address swap while NimBLE runs, so
// deinit(true) -> new addr -> init() is the reliable path.
static bool stackUp() {
  if (!NimBLEDevice::init("fake-airtag")) return false;
  if (!NimBLEDevice::setOwnAddr(mac)) {          // ble_hs_id_set_rnd
    Serial.println("FAKE: ERR setOwnAddr failed");
    return false;
  }
  NimBLEDevice::setOwnAddrType(1);               // 1 = BLE_OWN_ADDR_RANDOM

  NimBLEAdvertisementData advData;
  advData.setManufacturerData(md, MD_LEN);       // 31-byte legacy adv, exact fit

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->stop();
  adv->setAdvertisementData(advData);
  adv->setMinInterval(0xA0);                     // 160*0.625 = 100 ms
  adv->setMaxInterval(0xC8);                     // 200*0.625 = 125 ms
  return true;
}

static void stackDown() {
  if (NimBLEDevice::isInitialized()) NimBLEDevice::deinit(true);
}

// ---------------- feedback ----------------
static void printMac() {
  // display order: mac[5]..mac[0]
  char b[18];
  snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X",
           mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]);
  Serial.print(b);
}

static void printKey() {
  for (int i = 0; i < 6; i++) Serial.printf("%02X", md[5 + i]);
}

static void printStatus(const char* tag) {
  Serial.printf("FAKE: %s mac=", tag); printMac();
  Serial.print(" key=");              printKey();
  Serial.printf(" sep=%d adv=%s\n", status & 0x04 ? 1 : 0,
                running ? "up" : "down");
}

#ifdef LED_BUILTIN
static void ledPulse() {            // short blink = command accepted
  digitalWrite(LED_BUILTIN, HIGH); delay(30); digitalWrite(LED_BUILTIN, LOW);
}
#else
static void ledPulse() {}           // T-Display classic: serial feedback only
#endif

// ---------------- commands ----------------
static void cmdSep(bool on) {
  status = on ? 0x04 : 0x00;
  rebuildMd();
  if (NimBLEDevice::isInitialized() && running) {
    NimBLEDevice::getAdvertising()->stop();
    NimBLEAdvertisementData d;
    d.setManufacturerData(md, MD_LEN);
    NimBLEDevice::getAdvertising()->setAdvertisementData(d);
    NimBLEDevice::getAdvertising()->start();
  }
  Serial.printf("FAKE: sep %s -> status=0x%02X (adv data patched)\n",
                on ? "on" : "off", status);
  ledPulse();
}

static bool reinit(bool keepKey) {  // deinit -> new identity -> up
  Serial.print("FAKE: reinit old mac="); printMac();
  Serial.print(" old key=");        printKey(); Serial.println();
  stackDown();
  randomMac();
  if (!keepKey) randomKey();
  rebuildMd();
  if (!stackUp()) { Serial.println("FAKE: ERR stackUp failed"); return false; }
  if (running && !NimBLEDevice::getAdvertising()->start())
    Serial.println("FAKE: ERR adv start failed");
  Serial.print("FAKE: reinit new mac="); printMac();
  Serial.print(" new key=");        printKey(); Serial.println();
  ledPulse();
  return true;
}

static void handleLine(const String& line) {
  String s = line; s.trim();
  if (s == "sep on")       cmdSep(true);
  else if (s == "sep off") cmdSep(false);
  else if (s == "rot")     reinit(false);          // new key AND new MAC
  else if (s == "rotmac")  reinit(true);           // new MAC, same key
  else if (s == "stop") {
    running = false;
    if (NimBLEDevice::isInitialized()) NimBLEDevice::getAdvertising()->stop();
    Serial.println("FAKE: advertising stopped");
    ledPulse();
  } else if (s == "start") {
    running = true;
    if (NimBLEDevice::isInitialized() &&
        !NimBLEDevice::getAdvertising()->start())
      Serial.println("FAKE: ERR adv start failed");
    else Serial.println("FAKE: advertising started");
    ledPulse();
  } else if (s == "status") printStatus("status");
  else if (s.length()) Serial.printf("FAKE: unknown cmd '%s' (sep on|off | rot | rotmac | stop|start | status)\n", s.c_str());
}

// ---------------- Arduino ----------------
static String inBuf;
static uint32_t lastHb = 0;

void setup() {
  Serial.begin(115200);
  delay(200);
#ifdef LED_BUILTIN
  pinMode(LED_BUILTIN, OUTPUT);
#endif
  randomMac();
  randomKey();
  rebuildMd();
  Serial.println("\nFAKE: fake-airtag emitter up (AirTag emulation, TailBait A3 rig)");
  if (!stackUp()) { Serial.println("FAKE: ERR initial stackUp failed"); return; }
  if (!NimBLEDevice::getAdvertising()->start())
    Serial.println("FAKE: ERR initial adv start failed");
  printStatus("boot");
  Serial.println("FAKE: cmds: sep on|off | rot | rotmac | stop|start | status");
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (inBuf.length()) { Serial.printf("FAKE: > %s\n", inBuf.c_str()); handleLine(inBuf); inBuf = ""; }
    } else if (inBuf.length() < 64) inBuf += c;
  }
  if (millis() - lastHb > 5000) {   // heartbeat: timeline anchor for logs
    lastHb = millis();
    if (NimBLEDevice::isInitialized()) printStatus("hb");
    else Serial.println("FAKE: hb stack down");
  }
}
