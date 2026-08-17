#include "ui.h"
#include "brain.h"
#include "link.h"
#include "util.h"

#ifdef HAS_DISPLAY
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#endif

namespace ui {

#ifdef HAS_DISPLAY

static Adafruit_ST7789 tft(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCLK, TFT_RST);
enum Screen : uint8_t { SCR_STATUS = 0, SCR_ALERTS, SCR_COUNT };
static uint8_t curScreen = SCR_STATUS;
static uint32_t lastDraw = 0;

static uint16_t threatColor(float s) {
  if (s >= 0.9) return 0xF800;   // red    CRITICAL
  if (s >= 0.75) return 0xFD20;  // orange HIGH
  if (s >= 0.6)  return 0xFFE0;  // yellow MEDIUM
  return 0x07E0;                 // green  LOW
}
static const char* threatName(float s) {
  if (s >= 0.9) return "CRIT";
  if (s >= 0.75) return "HIGH";
  if (s >= 0.6)  return "MED";
  return "LOW";
}

void begin() {
  pinMode(TFT_BL, OUTPUT); digitalWrite(TFT_BL, HIGH);
  tft.init(135, 240);
  tft.setRotation(1);
  tft.fillScreen(0x0000);
  tft.setTextColor(0xFFFF); tft.setTextSize(2);
  tft.setCursor(10, 40); tft.print("TailBait Companion");
  tft.setTextSize(1);
  tft.setCursor(10, 70); tft.print("BLE + WiFi stalking detector");
  tft.setCursor(10, 90);
  tft.printf("mode: %s  link: %s",
             clink::mode() == MODE_CARRY ? "CARRY" : "SENTINEL",
             clink::connected() ? "up" : "--");
}

void showAlerts() { curScreen = SCR_ALERTS; draw(true, PH_ANALYZE); }

static void drawStatus(Phase curPhase) {
  static const char* PHASE_NAME[PH_COUNT] = { "BLE", "WiFi", "Place", "Eval" };
  tft.fillRect(0, 18, 240, 117, 0x0000);
  int y = 24;
  tft.setTextColor(0xC618); tft.setTextSize(1);
  tft.setCursor(0, y);
  tft.printf("phase:%s place:%d wl:%d %s", PHASE_NAME[curPhase],
             (int)(curPlace >= 0 ? curPlace : -1), (int)wlCount,
             clink::connected() ? "LNK" : "");
  y += 14;
  tft.printf("dev:%d ble:%lu wifi:%lu c%lu", usedDeviceCount(),
             (unsigned long)nBleSeen, (unsigned long)nWifiSeen,
             (unsigned long)cycleCount);
  y += 14;
  for (uint8_t i = 0; i < MAX_PLACES && y < 135 - 10; i++) {
    if (!places[i].used) continue;
    char b[18]; hexMac(places[i].macs[0], b, sizeof(b));
    tft.setTextColor(curPlace == i ? 0x07E0 : 0x8410);
    tft.setCursor(0, y);
    tft.printf("P%d %dAP %lu  %s", i, places[i].nAps,
               (unsigned long)places[i].visits, b);
    y += 11;
  }
}

static void drawAlerts() {
  tft.fillRect(0, 18, 240, 117, 0x0000);
  int y = 22;
  if (!alertCount) {
    tft.setTextColor(0x07E0); tft.setTextSize(2);
    tft.setCursor(10, 50); tft.print("no alerts");
  }
  for (uint8_t i = 0; i < alertCount && y < 121; i++) {
    Device* d = alertRows[i].dev;
    float s = alertRows[i].score;
    uint16_t col = threatColor(s);
    tft.fillRect(0, y, 240, 19, i == 0 ? 0x2104 : 0x0000);
    tft.setTextColor(col); tft.setTextSize(1);
    tft.setCursor(2, y + 2);
    tft.printf("%.10s %s", d->label, threatName(s));
    tft.setCursor(2, y + 11);
    tft.printf("pl:%d rssi:%d %s", devicePlaceCount(*d), d->highestRssi,
               d->isTracker ? "TRK" : "");
    uint8_t bw = (uint8_t)(s * 90);
    tft.drawRect(148, y + 5, 90, 9, 0x8410);
    tft.fillRect(149, y + 6, bw, 7, col);
    y += 20;
  }
  tft.setTextColor(0x8410); tft.setTextSize(1);
  tft.setCursor(0, 126);
  tft.printf("score>=0.5 & %d+ places  L/R:buttons", MIN_PLACES);
}

void draw(bool force, Phase curPhase) {
  if (!force && millis() - lastDraw < 1000) return;
  lastDraw = millis();
  tft.fillScreen(0x0000);
  tft.fillRect(0, 0, 240, 18, 0x019F);
  tft.setTextColor(0xFFFF); tft.setTextSize(1);
  tft.setCursor(4, 6);
  if (curScreen == SCR_STATUS) {
    tft.printf("TB%02d.%d %s P%d B%lu W%lu",
               TB_FW_MAJOR, TB_FW_MINOR,
               clink::mode() == MODE_CARRY ? "CAR" : "SEN",
               countPlaces(), (unsigned long)nBleSeen,
               (unsigned long)nWifiSeen);
    drawStatus(curPhase);
  } else {
    tft.printf("ALERTS (%d)   L:page R:wl", alertCount);
    drawAlerts();
  }
}

// ---- buttons (TTGO: BTN_L=0 BOOT, BTN_R=35) ----
static bool btnL() { return digitalRead(BTN_L) == LOW; }
static bool btnR() { return digitalRead(BTN_R) == LOW; }

void buttons() {
  static uint32_t lT = 0, rT = 0, bothT = 0;
  static bool lWas = false, rWas = false, bothWas = false;
  bool l = btnL(), r = btnR(), both = l && r;
  if (both && !bothWas) bothT = millis();
  if (!both && bothWas && millis() - bothT > 1500) {
    wlClear(); jout("{\"ev\":\"wl_cleared\"}"); draw(true, PH_ANALYZE);
  }
  if (l && !r && !lWas) lT = millis();
  if (!l && lWas && !r && millis() - lT < 1500) {
    curScreen = (curScreen + 1) % SCR_COUNT; draw(true, PH_ANALYZE);
  }
  if (r && !l && !rWas) rT = millis();
  if (!r && rWas && !l && millis() - rT < 1500) {
    if (curScreen == SCR_ALERTS && alertCount && alertRows[0].dev) {
      if (wlAdd(alertRows[0].dev->key)) {
        char b[18]; hexMac(alertRows[0].dev->key, b, sizeof(b));
        jout("{\"ev\":\"wl_add\",\"mac\":\"" + String(b) + "\"}");
        alertRows[0].dev->lastScore = 0;
      }
      analyze(); draw(true, PH_ANALYZE);
    }
  }
  lWas = l; rWas = r; bothWas = both;
}

#else  // !HAS_DISPLAY — stubs

void begin() {}
void draw(bool, Phase) {}
void buttons() {}
void showAlerts() {}

#endif

}  // namespace ui
