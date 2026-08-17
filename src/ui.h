/**
 * UI: TTGO T-Display status/alerts pages + buttons.
 * Compiled out on boards without HAS_DISPLAY (stubs keep call sites clean).
 */
#pragma once
#include <stdint.h>
#include "config.h"

namespace ui {

void begin();
void draw(bool force, Phase curPhase);   // throttled redraw (1 Hz)
void buttons();                          // poll buttons, handle actions
void showAlerts();                       // switch to alerts page

}  // namespace ui
