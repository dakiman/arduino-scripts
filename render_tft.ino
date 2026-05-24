// ============================================================
// render_tft.ino — ST7735 TFT rendering: shared draw helpers + every
// per-page renderer. All drawing goes through a `TFT_eSPI* g` so the
// sprite-backed and direct-to-tft paths share the same code.
// ============================================================

// ---- Status colors -----------------------------------------
uint16_t pctColor(float p) {
  if (p <  50) return TFT_GREEN;
  if (p <  75) return TFT_YELLOW;
  if (p <  90) return TFT_ORANGE;
  return TFT_RED;
}

uint16_t aqiColor(int a) {
  if (a <=  20) return TFT_GREEN;
  if (a <=  40) return TFT_GREENYELLOW;
  if (a <=  60) return TFT_YELLOW;
  if (a <=  80) return TFT_ORANGE;
  if (a <= 100) return TFT_RED;
  return TFT_MAGENTA;
}
const char* aqiStatus(int a) {
  if (a <=  20) return "Good";
  if (a <=  40) return "Fair";
  if (a <=  60) return "Moderate";
  if (a <=  80) return "Poor";
  if (a <= 100) return "V.Poor";
  return "Hazard";
}

int rssiBars(int rssi) {
  if (rssi == 0)   return 0;
  if (rssi > -60)  return 4;
  if (rssi > -70)  return 3;
  if (rssi > -80)  return 2;
  return 1;
}

// ---- Chrome: header + footer -------------------------------
void drawHeader(TFT_eSPI* g, const char* title) {
  uint16_t accent = PAGE_ACCENTS[currentPage];
  g->fillRect(0, 0, SCREEN_W, 14, TFT_NAVY);
  g->fillRect(0, 14, SCREEN_W, 2, accent);
  // Tiny page-color square next to title for an extra splash of identity
  g->fillRect(2, 4, 2, 8, accent);
  g->setTextColor(TFT_WHITE, TFT_NAVY);
  g->setTextSize(1);
  g->setCursor(6, 5);
  g->print(title);

  // Spinner during fetch — pulsing dot rotating around a small ring
  if (fetchInFlight) {
    int cx = 76, cy = 7;
    g->drawPixel(cx, cy, TFT_DARKGREY);
    float a = (millis() / 80.0f) * 0.05f;
    for (int k = 0; k < 3; k++) {
      float ang = a - k * 0.4f;
      int dx = cx + (int)(cosf(ang) * 4);
      int dy = cy + (int)(sinf(ang) * 4);
      uint16_t col = (k == 0) ? TFT_YELLOW : (k == 1) ? TFT_ORANGE : TFT_DARKGREY;
      g->drawPixel(dx, dy, col);
      g->drawPixel(dx + 1, dy, col);
      g->drawPixel(dx, dy + 1, col);
    }
  }

  // Freshness badge — time + RSSI moved to the OLED, so the right side of
  // the header now reports how fresh this page's data is.
  if (currentPage != PAGE_CLOCK) {
    char fb[10];
    uint16_t fc = TFT_LIGHTGREY;
    if (!pageHasData[currentPage]) {
      strcpy(fb, "loading");
      fc = TFT_DARKGREY;
    } else {
      unsigned long age = (millis() - pageLastFetch[currentPage]) / 1000UL;
      if (age < 15) {
        strcpy(fb, "fresh");
        fc = accent;
      } else if (age < 60) {
        snprintf(fb, sizeof(fb), "%lus", age);
        fc = TFT_WHITE;
      } else {
        snprintf(fb, sizeof(fb), "%lum", age / 60);
        fc = TFT_LIGHTGREY;
      }
    }
    int fw = (int)strlen(fb) * 6;
    g->setTextColor(fc, TFT_NAVY);
    g->setCursor(SCREEN_W - fw - 2, 5);
    g->print(fb);
  }
}

void drawFooter(TFT_eSPI* g) {
  g->fillRect(0, SCREEN_H - 10, SCREEN_W, 10, TFT_DARKGREY);
  g->setTextColor(TFT_WHITE, TFT_DARKGREY);
  g->setTextSize(1);
  char buf[24];
  snprintf(buf, sizeof(buf), "%d/%d %s", currentPage + 1, NUM_PAGES, PAGE_NAMES[currentPage]);
  g->setCursor(4, SCREEN_H - 8);
  g->print(buf);

  if (slideshow) {
    g->setTextColor(TFT_GREENYELLOW, TFT_DARKGREY);
    g->setCursor(SCREEN_W - 8, SCREEN_H - 8);
    g->print('>');
  }
}

// ---- Generic chart primitives ------------------------------
void drawSparkline(TFT_eSPI* g, int x, int y, int w, int h, float* v, int n, uint16_t color) {
  if (n < 2) return;
  float mn = v[0], mx = v[0];
  for (int i = 1; i < n; i++) { if (v[i] < mn) mn = v[i]; if (v[i] > mx) mx = v[i]; }
  float range = mx - mn;
  if (range < 0.0001f) range = 1;
  for (int i = 1; i < n; i++) {
    int x1 = x + (i - 1) * w / (n - 1);
    int x2 = x +  i      * w / (n - 1);
    int y1 = y + h - (int)((v[i-1] - mn) / range * h);
    int y2 = y + h - (int)((v[i]   - mn) / range * h);
    g->drawLine(x1, y1, x2, y2, color);
  }
}

// Darken an RGB565 color toward black (factor 0..255; 128 ~= half)
static uint16_t darken565(uint16_t c, uint8_t factor) {
  uint8_t r = (c >> 11) & 0x1F;
  uint8_t gC = (c >> 5)  & 0x3F;
  uint8_t b = c & 0x1F;
  r = (uint16_t)r * factor / 255;
  gC = (uint16_t)gC * factor / 255;
  b = (uint16_t)b * factor / 255;
  return (r << 11) | (gC << 5) | b;
}

void drawSparkArea(TFT_eSPI* g, int x, int y, int w, int h, float* v, int n, uint16_t lineCol) {
  if (n < 2) return;
  float mn = v[0], mx = v[0];
  for (int i = 1; i < n; i++) { if (v[i] < mn) mn = v[i]; if (v[i] > mx) mx = v[i]; }
  float range = mx - mn;
  if (range < 0.0001f) range = 1;
  uint16_t fill = darken565(lineCol, 70);
  // Fill: vertical lines down from each point
  for (int i = 0; i < n; i++) {
    int px = x + i * w / (n - 1);
    int py = y + h - (int)((v[i] - mn) / range * h);
    int colH = (y + h) - py;
    if (colH > 0) g->drawFastVLine(px, py, colH, fill);
  }
  // Line on top
  for (int i = 1; i < n; i++) {
    int x1 = x + (i - 1) * w / (n - 1);
    int x2 = x +  i      * w / (n - 1);
    int y1 = y + h - (int)((v[i-1] - mn) / range * h);
    int y2 = y + h - (int)((v[i]   - mn) / range * h);
    g->drawLine(x1, y1, x2, y2, lineCol);
  }
}

static void drawTrendArrow(TFT_eSPI* g, int x, int y, bool up, uint16_t col) {
  if (up) g->fillTriangle(x,     y + 5, x + 5, y + 5, x + 2, y,     col);
  else    g->fillTriangle(x,     y,     x + 5, y,     x + 2, y + 5, col);
}

void drawBar(TFT_eSPI* g, int x, int y, int w, int h, float pct, uint16_t color) {
  if (pct < 0) pct = 0; if (pct > 100) pct = 100;
  g->drawRect(x, y, w, h, TFT_DARKGREY);
  int fillW = (int)((w - 2) * pct / 100.0f);
  g->fillRect(x + 1, y + 1, fillW, h - 2, color);
  g->fillRect(x + 1 + fillW, y + 1, (w - 2) - fillW, h - 2, TFT_BLACK);
}

void drawLoading(TFT_eSPI* g) {
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);
  uint16_t a = PAGE_ACCENTS[currentPage];
  int cx = SCREEN_W / 2;
  int cy = 64;
  int r  = 18;
  int frames = 12;
  int active = (millis() / 80) % frames;
  for (int i = 0; i < frames; i++) {
    float ang = (float)i / frames * 2.0f * (float)M_PI - (float)M_PI / 2.0f;
    int dx = cx + (int)(cosf(ang) * r);
    int dy = cy + (int)(sinf(ang) * r);
    int dist = (active - i + frames) % frames;  // trail
    uint16_t col;
    if      (dist == 0) col = a;
    else if (dist == 1) col = TFT_WHITE;
    else if (dist == 2) col = TFT_LIGHTGREY;
    else if (dist == 3) col = TFT_DARKGREY;
    else                col = 0x2104;
    g->fillCircle(dx, dy, 2, col);
  }
  g->setTextSize(1);
  g->setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  const char* lbl = "Fetching";
  int w = strlen(lbl) * 6;
  g->setCursor((SCREEN_W - w) / 2, cy + r + 12);
  g->print(lbl);
  g->setTextColor(a, TFT_BLACK);
  const char* nm = PAGE_NAMES[currentPage];
  int nw = strlen(nm) * 6;
  g->setCursor((SCREEN_W - nw) / 2, cy + r + 24);
  g->print(nm);
}

// ---- Calendar helpers --------------------------------------
const char* dayName(int wd) {
  static const char* d[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
  if (wd < 0 || wd > 6) return "?";
  return d[wd];
}
const char* monName(int m) {
  static const char* mn[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
  if (m < 0 || m > 11) return "?";
  return mn[m];
}

// ---- Clock page --------------------------------------------
void renderClock(TFT_eSPI* g) {
  drawHeader(g, "Time");
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);

  time_t now = time(nullptr);
  struct tm tmv;
  localtime_r(&now, &tmv);
  bool synced = tmv.tm_year >= (2020 - 1900);

  // Day-of-week banner at top
  g->setTextSize(2);
  g->setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  const char* dn = synced ? dayName(tmv.tm_wday) : "Sync";
  int dnw = strlen(dn) * 6 * 2;
  g->setCursor((SCREEN_W - dnw) / 2, 22);
  g->print(dn);

  // Big HH:MM at size 3 with pulsing colon
  bool colonOn = ((millis() / 500) % 2) == 0;
  char hh[4], mm[4];
  if (synced) {
    snprintf(hh, sizeof(hh), "%02d", tmv.tm_hour);
    snprintf(mm, sizeof(mm), "%02d", tmv.tm_min);
  } else {
    strcpy(hh, "--"); strcpy(mm, "--");
  }
  int chW = 6 * 3;       // size-3 character width
  int total = chW * 5;   // HH:MM = 5 chars = 90
  int x0 = (SCREEN_W - total) / 2;
  g->setTextSize(3);
  g->setTextColor(TFT_CYAN, TFT_BLACK);
  g->setCursor(x0, 44); g->print(hh);
  g->setTextColor(colonOn ? TFT_CYAN : TFT_BLACK, TFT_BLACK);
  g->setCursor(x0 + chW * 2, 44); g->print(":");
  g->setTextColor(TFT_CYAN, TFT_BLACK);
  g->setCursor(x0 + chW * 3, 44); g->print(mm);

  // Seconds progress bar — fills 0->full over the minute
  int barX = 14, barY = 80, barW = SCREEN_W - 28, barH = 5;
  g->drawRect(barX, barY, barW, barH, TFT_DARKGREY);
  if (synced) {
    int filled = (barW - 2) * tmv.tm_sec / 60;
    g->fillRect(barX + 1, barY + 1, filled, barH - 2, TFT_CYAN);
    g->fillRect(barX + 1 + filled, barY + 1, (barW - 2) - filled, barH - 2, 0x10A2);
  }

  // Numeric date
  g->setTextSize(1);
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  char dateStr[24];
  if (synced)
    snprintf(dateStr, sizeof(dateStr), "%d %s %d",
             tmv.tm_mday, monName(tmv.tm_mon), 1900 + tmv.tm_year);
  else
    strcpy(dateStr, "NTP syncing...");
  int dw = strlen(dateStr) * 6;
  g->setCursor((SCREEN_W - dw) / 2, 94);
  g->print(dateStr);

  // Sunrise: small sun above a baseline (rising)
  int sy1 = 116;
  g->fillCircle(12, sy1 + 4, 4, TFT_ORANGE);
  g->drawFastHLine(4, sy1 + 9, 18, TFT_ORANGE);
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(28, sy1); g->print("Rise");
  g->setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  g->setCursor(76, sy1); g->print(weather.sunrise);

  // Sunset: dimmer sun below baseline
  int sy2 = 132;
  g->drawFastHLine(4, sy2 + 1, 18, TFT_ORANGE);
  g->fillCircle(12, sy2 + 6, 4, TFT_RED);
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(28, sy2); g->print("Set");
  g->setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  g->setCursor(76, sy2); g->print(weather.sunset);

  drawFooter(g);
}

// ---- Weather icon primitives (TFT) -------------------------
static void wxSun(TFT_eSPI* g, int cx, int cy, int r, uint16_t col) {
  g->fillCircle(cx, cy, r, col);
  for (int i = 0; i < 8; i++) {
    float ang = i * (float)M_PI / 4.0f;
    int x1 = cx + (int)(cosf(ang) * (r + 3));
    int y1 = cy + (int)(sinf(ang) * (r + 3));
    int x2 = cx + (int)(cosf(ang) * (r + 7));
    int y2 = cy + (int)(sinf(ang) * (r + 7));
    g->drawLine(x1, y1, x2, y2, col);
  }
}
static void wxCloud(TFT_eSPI* g, int cx, int cy, uint16_t col) {
  g->fillCircle(cx - 7, cy + 3, 6, col);
  g->fillCircle(cx + 7, cy + 3, 6, col);
  g->fillCircle(cx,     cy - 2, 8, col);
  g->fillRect(cx - 11, cy + 3, 22, 6, col);
}
static void wxDroplet(TFT_eSPI* g, int cx, int cy, uint16_t col) {
  g->fillCircle(cx, cy + 1, 2, col);
  g->fillTriangle(cx - 2, cy + 1, cx + 2, cy + 1, cx, cy - 3, col);
}
static void wxFlake(TFT_eSPI* g, int cx, int cy, uint16_t col) {
  g->drawLine(cx - 2, cy, cx + 2, cy, col);
  g->drawLine(cx, cy - 2, cx, cy + 2, col);
  g->drawPixel(cx - 1, cy - 1, col);
  g->drawPixel(cx + 1, cy + 1, col);
}

void drawWeatherIcon(TFT_eSPI* g, int cx, int cy, int code) {
  if (code == 0) {
    wxSun(g, cx, cy, 9, TFT_YELLOW);
  } else if (code <= 3) {
    wxSun(g, cx + 7, cy - 6, 6, TFT_YELLOW);
    wxCloud(g, cx - 4, cy + 4, TFT_WHITE);
  } else if (code <= 48) {
    for (int i = 0; i < 4; i++) {
      int w = 24 - i * 2;
      g->fillRect(cx - w / 2, cy - 8 + i * 5, w, 2, TFT_LIGHTGREY);
    }
  } else if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) {
    wxCloud(g, cx, cy - 4, TFT_LIGHTGREY);
    wxDroplet(g, cx - 8, cy + 12, TFT_CYAN);
    wxDroplet(g, cx,     cy + 14, TFT_CYAN);
    wxDroplet(g, cx + 8, cy + 12, TFT_CYAN);
  } else if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) {
    wxCloud(g, cx, cy - 4, TFT_LIGHTGREY);
    wxFlake(g, cx - 8, cy + 13, TFT_WHITE);
    wxFlake(g, cx,     cy + 15, TFT_WHITE);
    wxFlake(g, cx + 8, cy + 13, TFT_WHITE);
  } else if (code >= 95) {
    wxCloud(g, cx, cy - 4, TFT_DARKGREY);
    g->fillTriangle(cx - 1, cy + 6,  cx + 4, cy + 6,  cx,     cy + 12, TFT_YELLOW);
    g->fillTriangle(cx,     cy + 12, cx + 3, cy + 12, cx - 2, cy + 18, TFT_YELLOW);
  } else {
    wxSun(g, cx, cy, 9, TFT_YELLOW);
  }
}

// ---- Weather page ------------------------------------------
void renderWeather(TFT_eSPI* g) {
  drawHeader(g, "Skopje");
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);

  // Condition label
  g->setTextSize(1);
  g->setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  g->setCursor(4, 22);
  g->print(weatherCodeStr(weather.code));

  // Big temp on left, icon on right
  char buf[8];
  snprintf(buf, sizeof(buf), "%d", (int)roundf(weather.temp));
  g->setTextSize(4);
  g->setTextColor(TFT_YELLOW, TFT_BLACK);
  g->setCursor(4, 40);
  g->print(buf);
  int tw = strlen(buf) * 6 * 4;
  // Degree symbol — small ring
  int degX = 4 + tw + 2;
  g->drawCircle(degX + 3, 42, 3, TFT_YELLOW);
  g->setTextSize(2);
  g->setTextColor(TFT_YELLOW, TFT_BLACK);
  g->setCursor(degX + 8, 50);
  g->print("C");

  drawWeatherIcon(g, 100, 56, weather.code);

  // Stats grid
  g->setTextSize(1);
  g->setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  g->setCursor(4,  90); g->print("Feels");
  g->setCursor(4, 104); g->print("Hum");
  g->setCursor(4, 118); g->print("Wind");
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(44,  90); g->printf("%d C",    (int)roundf(weather.feelsLike));
  g->setCursor(44, 104); g->printf("%d %%",   weather.humidity);
  g->setCursor(44, 118); g->printf("%d km/h", (int)roundf(weather.windKph));

  // Hi/Lo bar
  int hi = (int)roundf(weather.tempMax);
  int lo = (int)roundf(weather.tempMin);
  g->setTextColor(TFT_RED,  TFT_BLACK);
  g->setCursor(4, 132); g->printf("H %d", hi);
  g->setTextColor(TFT_CYAN, TFT_BLACK);
  g->setCursor(44, 132); g->printf("L %d", lo);
  // Mini hi-lo line: red dot at right, cyan dot at left
  int lbX = 76, lbY = 136, lbW = 48;
  g->drawFastHLine(lbX, lbY, lbW, TFT_DARKGREY);
  g->fillCircle(lbX, lbY, 2, TFT_CYAN);
  g->fillCircle(lbX + lbW - 1, lbY, 2, TFT_RED);
  // Current temp marker on the line
  if (hi > lo) {
    int cur = (int)roundf(weather.temp);
    if (cur < lo) cur = lo;
    if (cur > hi) cur = hi;
    int mx = lbX + (cur - lo) * (lbW - 1) / (hi - lo);
    g->fillTriangle(mx - 2, lbY - 4, mx + 2, lbY - 4, mx, lbY - 1, TFT_YELLOW);
  }

  drawFooter(g);
}

// ---- FX page -----------------------------------------------
void renderFX(TFT_eSPI* g) {
  drawHeader(g, "FX");
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);

  g->setTextSize(1);
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 22); g->print("open.er-api.com");

  // Three rows of pair + rate, larger
  g->setTextSize(2);

  g->setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  g->setCursor(4, 44); g->print("EUR/MKD");
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 62); g->printf("%6.2f", fx.eurMkd);

  g->setTextColor(TFT_CYAN, TFT_BLACK);
  g->setCursor(4, 82); g->print("USD/MKD");
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 100); g->printf("%6.2f", fx.usdMkd);

  g->setTextSize(1);
  g->setTextColor(TFT_ORANGE, TFT_BLACK);
  g->setCursor(4, 124); g->print("EUR/USD");
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(60, 124); g->printf("%.4f", fx.eurUsd);

  drawFooter(g);
}

// ---- Crypto page -------------------------------------------
void renderCrypto(TFT_eSPI* g) {
  drawHeader(g, "Crypto 24h");
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);

  int y = 20;
  int rowH = 44;
  g->setTextSize(1);
  for (int i = 0; i < NUM_COINS; i++) {
    CryptoCoin& c = coins[i];

    // Coin colored stripe on the left
    g->fillRect(0, y - 2, 2, rowH - 4, c.color);

    // Label
    g->setTextColor(c.color, TFT_BLACK);
    g->setCursor(4, y); g->print(c.label);

    // Price
    g->setTextColor(TFT_WHITE, TFT_BLACK);
    char pb[16];
    if      (c.price > 1000) snprintf(pb, sizeof(pb), "$%.0f", c.price);
    else if (c.price > 1)    snprintf(pb, sizeof(pb), "$%.2f", c.price);
    else                     snprintf(pb, sizeof(pb), "$%.4f", c.price);
    g->setCursor(28, y); g->print(pb);

    // Trend arrow + percent
    bool up = c.change24h >= 0;
    uint16_t chCol = up ? TFT_GREEN : TFT_RED;
    drawTrendArrow(g, 4, y + 10, up, chCol);
    g->setTextColor(chCol, TFT_BLACK);
    char cb[12]; snprintf(cb, sizeof(cb), "%+.2f%%", c.change24h);
    g->setCursor(12, y + 10); g->print(cb);

    // Filled gradient sparkline
    drawSparkArea(g, 50, y + 8, 74, 22, c.spark, c.sparkCount, c.color);

    // Subtle row divider
    if (i < NUM_COINS - 1) {
      g->drawFastHLine(2, y + rowH - 4, SCREEN_W - 4, 0x1082);
    }
    y += rowH;
  }
  drawFooter(g);
}

// ---- Air-quality page --------------------------------------
void renderAir(TFT_eSPI* g) {
  drawHeader(g, "Air Quality");
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);

  g->setTextSize(1);
  g->setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  g->setCursor(4, 22); g->print("Skopje EU AQI");

  // Big number, color-coded
  uint16_t col = aqiColor(air.aqi);
  char buf[8];
  snprintf(buf, sizeof(buf), "%d", air.aqi);
  g->setTextSize(5);
  g->setTextColor(col, TFT_BLACK);
  int w = strlen(buf) * 6 * 5;
  g->setCursor((SCREEN_W - w) / 2, 38);
  g->print(buf);

  // Status pill below
  const char* s = aqiStatus(air.aqi);
  g->setTextSize(2);
  int sw = strlen(s) * 6 * 2;
  int pillX = (SCREEN_W - sw - 12) / 2;
  g->fillRoundRect(pillX, 86, sw + 12, 18, 4, col);
  g->setTextColor(TFT_BLACK, col);
  g->setCursor(pillX + 6, 89);
  g->print(s);

  // Gradient color-scale meter with a marker
  int barX = 4, barY = 112, barW = 120, barH = 7;
  uint16_t segCols[] = {
    TFT_GREEN, TFT_GREENYELLOW, TFT_YELLOW, TFT_ORANGE, TFT_RED, TFT_MAGENTA
  };
  int segW = barW / 6;
  for (int i = 0; i < 6; i++) {
    g->fillRect(barX + i * segW, barY, segW, barH, segCols[i]);
  }
  g->drawRect(barX, barY, barW, barH, TFT_DARKGREY);
  // Marker (triangle above + thin line through)
  float aqiVal = air.aqi;
  if (aqiVal < 0) aqiVal = 0;
  if (aqiVal > 120) aqiVal = 120;
  int markX = barX + (int)(aqiVal / 120.0f * (barW - 1));
  g->fillTriangle(markX - 3, barY - 5, markX + 3, barY - 5, markX, barY - 1, TFT_WHITE);
  g->drawFastVLine(markX, barY, barH, TFT_BLACK);

  // Particle stats
  g->setTextSize(1);
  g->setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  g->setCursor(4, 126); g->print("PM2.5");
  g->setCursor(4, 138); g->print("PM10");
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(44, 126); g->printf("%.1f ug", air.pm25);
  g->setCursor(44, 138); g->printf("%.1f ug", air.pm10);

  drawFooter(g);
}

// ---- Quake page --------------------------------------------
static void agoStr(time_t when, char* out, size_t n) {
  time_t now = time(nullptr);
  if (when <= 0 || now <= 0) { snprintf(out, n, "?"); return; }
  long diff = (long)(now - when);
  if (diff < 0) diff = 0;
  if (diff < 60)        snprintf(out, n, "%lds",  diff);
  else if (diff < 3600) snprintf(out, n, "%ldm",  diff / 60);
  else if (diff < 86400)snprintf(out, n, "%ldh",  diff / 3600);
  else                  snprintf(out, n, "%ldd",  diff / 86400);
}

void renderQuake(TFT_eSPI* g) {
  drawHeader(g, "Quakes 500km");
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);

  g->setTextSize(1);
  if (quakeCount == 0) {
    g->setTextColor(TFT_GREEN, TFT_BLACK);
    g->setCursor(4, 70); g->print("None nearby");
    g->setTextColor(TFT_DARKGREY, TFT_BLACK);
    g->setCursor(4, 84); g->print("(last 24h, M2.5+)");
    drawFooter(g);
    return;
  }

  int y = 22;
  for (int i = 0; i < quakeCount; i++) {
    Quake& q = quakes[i];
    uint16_t magCol = TFT_GREEN;
    if (q.mag >= 5.0f) magCol = TFT_RED;
    else if (q.mag >= 4.0f) magCol = TFT_ORANGE;
    else if (q.mag >= 3.0f) magCol = TFT_YELLOW;

    // Rounded badge with magnitude
    char mb[8]; snprintf(mb, sizeof(mb), "M%.1f", q.mag);
    int mbW = strlen(mb) * 6 * 2;
    g->fillRoundRect(2, y - 1, mbW + 8, 18, 3, magCol);
    g->setTextColor(TFT_BLACK, magCol);
    g->setTextSize(2);
    g->setCursor(6, y + 2); g->print(mb);

    // Distance + ago to the right
    g->setTextSize(1);
    char ago[8]; agoStr(q.when, ago, sizeof(ago));
    g->setTextColor(magCol, TFT_BLACK);
    g->setCursor(60, y);     g->printf("%dkm", (int)roundf(q.distKm));
    g->setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    g->setCursor(60, y + 9); g->print(ago);

    // Place line below
    g->setTextColor(TFT_WHITE, TFT_BLACK);
    char pl[22];
    strncpy(pl, q.place, sizeof(pl) - 1);
    pl[sizeof(pl) - 1] = '\0';
    g->setCursor(4, y + 20); g->print(pl);

    // Subtle divider
    if (i < quakeCount - 1)
      g->drawFastHLine(4, y + 32, SCREEN_W - 8, 0x1082);

    y += 36;
  }
  drawFooter(g);
}

// ---- Hacker News page --------------------------------------
void renderHN(TFT_eSPI* g) {
  drawHeader(g, "Hacker News");
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);

  g->setTextSize(1);
  int y = 20;
  for (int i = 0; i < hnCount; i++) {
    g->setTextColor(TFT_ORANGE, TFT_BLACK);
    g->setCursor(2, y); g->printf("%d.", i + 1);

    g->setTextColor(TFT_WHITE, TFT_BLACK);
    const char* t = hnStories[i].title;
    int len = strlen(t), lineStart = 0;
    char line[24];
    for (int ln = 0; ln < 2 && lineStart < len; ln++) {
      int lineEnd = lineStart + 19;
      if (lineEnd >= len) lineEnd = len;
      else {
        int sp = lineEnd;
        while (sp > lineStart && t[sp] != ' ') sp--;
        if (sp > lineStart) lineEnd = sp;
      }
      int ll = lineEnd - lineStart;
      memcpy(line, t + lineStart, ll);
      if (ln == 1 && lineEnd < len) {
        if (ll > 16) ll = 16;
        memcpy(line + ll, "...", 3); ll += 3;
      }
      line[ll] = '\0';
      g->setCursor(14, y + ln * 9);
      g->print(line);
      lineStart = lineEnd;
      while (lineStart < len && t[lineStart] == ' ') lineStart++;
    }

    g->setTextColor(TFT_DARKGREY, TFT_BLACK);
    g->setCursor(14, y + 19);
    g->printf("%d pts / %d c", hnStories[i].score, hnStories[i].comments);

    y += 31;
  }
  drawFooter(g);
}

// ---- Server page -------------------------------------------
void renderServer(TFT_eSPI* g) {
  drawHeader(g, "Server");
  g->fillRect(0, 16, SCREEN_W, SCREEN_H - 26, TFT_BLACK);

  g->setTextSize(1);
  // Row 1: hostname + uptime
  g->setTextColor(TFT_CYAN, TFT_BLACK);
  g->setCursor(4, 18); g->print(server.hostname);

  char ub[16] = "";
  if (server.uptimeSec > 0) {
    long s = server.uptimeSec;
    long d = s / 86400; long h = (s % 86400) / 3600;
    snprintf(ub, sizeof(ub), "%ldd %ldh", d, h);
  }
  g->setTextColor(TFT_DARKGREY, TFT_BLACK);
  g->setCursor(70, 18); g->print(ub);

  // CPU label + percentage (load lives on the OLED now)
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 30); g->print("CPU");
  g->setTextColor(pctColor(server.cpuPct), TFT_BLACK);
  char buf[20];
  snprintf(buf, sizeof(buf), "%5.1f%%", server.cpuPct);
  g->setCursor(28, 30); g->print(buf);

  drawBar(g, 4, 40, 120, 5, server.cpuPct, pctColor(server.cpuPct));
  drawSparkline(g, 4, 46, 120, 10, server.cpuHist, server.histCount, TFT_GREEN);

  // RAM
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 60); g->print("RAM");
  g->setTextColor(pctColor(server.ramPct), TFT_BLACK);
  snprintf(buf, sizeof(buf), "%5.1f%%", server.ramPct);
  g->setCursor(28, 60); g->print(buf);
  g->setTextColor(TFT_DARKGREY, TFT_BLACK);
  if (server.ramTotalMB > 0)
    snprintf(buf, sizeof(buf), "%d/%dM", (int)roundf(server.ramUsedMB), (int)roundf(server.ramTotalMB));
  else
    snprintf(buf, sizeof(buf), "%dM", (int)roundf(server.ramUsedMB));
  g->setCursor(76, 60); g->print(buf);

  drawBar(g, 4, 70, 120, 5, server.ramPct, pctColor(server.ramPct));
  drawSparkline(g, 4, 76, 120, 10, server.ramHist, server.histCount, TFT_MAGENTA);

  // Disk
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 90); g->print("Dsk");
  g->setTextColor(pctColor(server.diskPct), TFT_BLACK);
  snprintf(buf, sizeof(buf), "%5.1f%%", server.diskPct);
  g->setCursor(28, 90); g->print(buf);
  g->setTextColor(TFT_DARKGREY, TFT_BLACK);
  float diskTotal = server.diskUsedGB + server.diskAvailGB;
  if (diskTotal > 0)
    snprintf(buf, sizeof(buf), "%d/%dG", (int)roundf(server.diskUsedGB), (int)roundf(diskTotal));
  else
    snprintf(buf, sizeof(buf), "-");
  g->setCursor(76, 90); g->print(buf);
  drawBar(g, 4, 100, 120, 5, server.diskPct, pctColor(server.diskPct));

  // Net
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 112); g->print("Net");
  g->setTextColor(TFT_GREEN, TFT_BLACK);
  g->setCursor(28, 112); g->printf("D %.1f", server.netRxKBs);
  g->setTextColor(TFT_ORANGE, TFT_BLACK);
  g->setCursor(76, 112); g->printf("U %.1f", server.netTxKBs);

  // CPU temp + running processes (replaced the old 5m/15m load line)
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 126); g->print("Tmp");
  if (server.cpuTempC > 0) {
    uint16_t tc = TFT_GREEN;
    if      (server.cpuTempC >= 80) tc = TFT_RED;
    else if (server.cpuTempC >= 65) tc = TFT_ORANGE;
    else if (server.cpuTempC >= 50) tc = TFT_YELLOW;
    g->setTextColor(tc, TFT_BLACK);
    g->setCursor(28, 126); g->printf("%.0fC", server.cpuTempC);
  } else {
    g->setTextColor(TFT_DARKGREY, TFT_BLACK);
    g->setCursor(28, 126); g->print("n/a");
  }
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(64, 126); g->print("Prc");
  g->setTextColor(TFT_CYAN, TFT_BLACK);
  g->setCursor(88, 126); g->printf("%d", server.procsRunning);

  // OS line
  g->setTextColor(TFT_DARKGREY, TFT_BLACK);
  g->setCursor(4, 138); g->printf("%s %dc", server.os, server.cores);

  drawFooter(g);
}
