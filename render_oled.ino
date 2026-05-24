// ============================================================
// render_oled.ino — SSD1306 secondary display rendering.
//
// Bicolor SSD1306 panel: this specific module's yellow strip extends down
// through y=16 (17 rows), so all numeric/graphic content starts at y=17.
// The yellow band stays header-only — values never bleed into yellow.
//
// Layout:
//   y=0..16   yellow header     condition (L) + Hi/Lo (R)
//   y=17..32  TEMP + WX icon (L)  |  BTC / ETH prices (R)
//   y=34..52  AQI + smiley   (L)  |  RAM / CPU stats   (R)
//   y=55..62  HN headlines scrolling marquee
// Updated at 10 Hz from loop() so the ticker scrolls smoothly.
// ============================================================

static int aqiMood(int aqi) {
  // Mood index lines up with aqiStatus(): Good/Fair/Moderate/Poor/V.Poor/Hazard
  if (aqi <=  20) return 0;
  if (aqi <=  40) return 1;
  if (aqi <=  60) return 2;
  if (aqi <=  80) return 3;
  if (aqi <= 100) return 4;
  return 5;
}

static void oledSmiley(int cx, int cy, int mood) {
  oled.drawCircle(cx, cy, 7, SSD1306_WHITE);
  if (mood == 5) {
    // Hazard: X eyes + flat frown
    oled.drawLine(cx - 4, cy - 3, cx - 2, cy - 1, SSD1306_WHITE);
    oled.drawLine(cx - 4, cy - 1, cx - 2, cy - 3, SSD1306_WHITE);
    oled.drawLine(cx + 2, cy - 3, cx + 4, cy - 1, SSD1306_WHITE);
    oled.drawLine(cx + 2, cy - 1, cx + 4, cy - 3, SSD1306_WHITE);
    oled.drawLine(cx - 3, cy + 3, cx + 3, cy + 3, SSD1306_WHITE);
    return;
  }
  // Eyes
  oled.drawPixel(cx - 3, cy - 2, SSD1306_WHITE);
  oled.drawPixel(cx + 3, cy - 2, SSD1306_WHITE);
  switch (mood) {
    case 0:  // very happy
      oled.drawLine(cx - 3, cy + 1, cx - 2, cy + 3, SSD1306_WHITE);
      oled.drawLine(cx - 2, cy + 3, cx + 2, cy + 3, SSD1306_WHITE);
      oled.drawLine(cx + 2, cy + 3, cx + 3, cy + 1, SSD1306_WHITE);
      break;
    case 1:  // happy
      oled.drawLine(cx - 2, cy + 2, cx + 2, cy + 2, SSD1306_WHITE);
      oled.drawPixel(cx - 3, cy + 1, SSD1306_WHITE);
      oled.drawPixel(cx + 3, cy + 1, SSD1306_WHITE);
      break;
    case 2:  // neutral
      oled.drawLine(cx - 3, cy + 2, cx + 3, cy + 2, SSD1306_WHITE);
      break;
    case 3:  // sad
      oled.drawLine(cx - 2, cy + 3, cx + 2, cy + 3, SSD1306_WHITE);
      oled.drawPixel(cx - 3, cy + 4, SSD1306_WHITE);
      oled.drawPixel(cx + 3, cy + 4, SSD1306_WHITE);
      break;
    case 4:  // very sad
      oled.drawLine(cx - 3, cy + 4, cx - 2, cy + 2, SSD1306_WHITE);
      oled.drawLine(cx - 2, cy + 2, cx + 2, cy + 2, SSD1306_WHITE);
      oled.drawLine(cx + 2, cy + 2, cx + 3, cy + 4, SSD1306_WHITE);
      break;
  }
}

// Compact weather glyph for the OLED top row. Designed to fit in a 16x14
// bounding box centered at (cx, cy) — i.e., all pixels lie in [cy-7, cy+6].
// At cy=24 that draws cleanly inside the y=17..32 top-row band.
static void oledWeatherIcon(int cx, int cy, int code) {
  if (code == 0) {
    // Sun: small ball + 8 single-pixel rays
    oled.fillCircle(cx, cy, 3, SSD1306_WHITE);
    oled.drawPixel(cx - 6, cy,     SSD1306_WHITE);
    oled.drawPixel(cx + 6, cy,     SSD1306_WHITE);
    oled.drawPixel(cx,     cy - 6, SSD1306_WHITE);
    oled.drawPixel(cx,     cy + 6, SSD1306_WHITE);
    oled.drawPixel(cx - 5, cy - 5, SSD1306_WHITE);
    oled.drawPixel(cx + 5, cy - 5, SSD1306_WHITE);
    oled.drawPixel(cx - 5, cy + 5, SSD1306_WHITE);
    oled.drawPixel(cx + 5, cy + 5, SSD1306_WHITE);
  } else if (code <= 3) {
    // Partly cloudy: small sun upper-left, small cloud lower-right
    oled.fillCircle(cx - 4, cy - 3, 2, SSD1306_WHITE);
    oled.drawPixel(cx - 7, cy - 3, SSD1306_WHITE);
    oled.drawPixel(cx - 4, cy - 6, SSD1306_WHITE);
    oled.fillCircle(cx + 1, cy + 1, 2, SSD1306_WHITE);
    oled.fillCircle(cx + 5, cy + 1, 2, SSD1306_WHITE);
    oled.fillCircle(cx + 3, cy - 1, 3, SSD1306_WHITE);
    oled.fillRect(cx + 1, cy + 1, 5, 2, SSD1306_WHITE);
  } else if (code <= 48) {
    // Fog: 4 staggered horizontal lines
    oled.drawFastHLine(cx - 6, cy - 5, 12, SSD1306_WHITE);
    oled.drawFastHLine(cx - 5, cy - 2, 10, SSD1306_WHITE);
    oled.drawFastHLine(cx - 6, cy + 1, 12, SSD1306_WHITE);
    oled.drawFastHLine(cx - 5, cy + 4, 10, SSD1306_WHITE);
  } else if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) {
    // Rain: low-profile cloud + 3 drops
    oled.fillCircle(cx - 4, cy - 2, 2, SSD1306_WHITE);
    oled.fillCircle(cx + 4, cy - 2, 2, SSD1306_WHITE);
    oled.fillCircle(cx,     cy - 4, 3, SSD1306_WHITE);
    oled.fillRect(cx - 6, cy - 2, 12, 2, SSD1306_WHITE);
    oled.drawPixel(cx - 4, cy + 2, SSD1306_WHITE);
    oled.drawPixel(cx - 4, cy + 3, SSD1306_WHITE);
    oled.drawPixel(cx,     cy + 3, SSD1306_WHITE);
    oled.drawPixel(cx,     cy + 4, SSD1306_WHITE);
    oled.drawPixel(cx + 4, cy + 2, SSD1306_WHITE);
    oled.drawPixel(cx + 4, cy + 3, SSD1306_WHITE);
  } else if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) {
    // Snow: same cloud + 3 single-pixel flakes
    oled.fillCircle(cx - 4, cy - 2, 2, SSD1306_WHITE);
    oled.fillCircle(cx + 4, cy - 2, 2, SSD1306_WHITE);
    oled.fillCircle(cx,     cy - 4, 3, SSD1306_WHITE);
    oled.fillRect(cx - 6, cy - 2, 12, 2, SSD1306_WHITE);
    oled.drawPixel(cx - 4, cy + 3, SSD1306_WHITE);
    oled.drawPixel(cx,     cy + 4, SSD1306_WHITE);
    oled.drawPixel(cx + 4, cy + 3, SSD1306_WHITE);
  } else if (code >= 95) {
    // Thunder: cloud + zig-zag bolt
    oled.fillCircle(cx - 4, cy - 2, 2, SSD1306_WHITE);
    oled.fillCircle(cx + 4, cy - 2, 2, SSD1306_WHITE);
    oled.fillCircle(cx,     cy - 4, 3, SSD1306_WHITE);
    oled.fillRect(cx - 6, cy - 2, 12, 2, SSD1306_WHITE);
    oled.drawLine(cx,     cy + 1, cx - 2, cy + 5, SSD1306_WHITE);
    oled.drawLine(cx - 2, cy + 5, cx + 1, cy + 5, SSD1306_WHITE);
  } else {
    oled.fillCircle(cx, cy, 3, SSD1306_WHITE);
  }
}

// Compact price formatter — keeps the output ≤ 5 chars across every coin
// we track (BTC, ETH, ADA) so "<LBL> <price>" still leaves room for the
// up/down arrow at the right edge of the OLED's top-right cell.
static void formatCryptoPrice(char* buf, size_t sz, float price) {
  if      (price >= 100000) snprintf(buf, sz, "%dk",    (int)roundf(price / 1000));
  else if (price >= 10000)  snprintf(buf, sz, "%.1fk",  price / 1000);
  else if (price >= 1000)   snprintf(buf, sz, "%.2fk",  price / 1000);
  else if (price >= 100)    snprintf(buf, sz, "%.0f",   price);
  else if (price >= 10)     snprintf(buf, sz, "%.1f",   price);
  else if (price >= 1)      snprintf(buf, sz, "%.2f",   price);
  else                      snprintf(buf, sz, "%.3f",   price);
}

static void oledMiniBar(int x, int y, int w, int h, float pct) {
  if (pct < 0) pct = 0; if (pct > 100) pct = 100;
  oled.drawRect(x, y, w, h, SSD1306_WHITE);
  int fw = (int)((w - 2) * pct / 100.0f);
  if (fw > 0) oled.fillRect(x + 1, y + 1, fw, h - 2, SSD1306_WHITE);
}

// Build a single marquee string from the cached HN headlines and draw it
// scrolling left at a fixed pixel/second rate. When the joined string is
// wider than the screen we render two copies offset by exactly its width
// so the wrap is seamless. Using uint64 for the offset math means the
// position never glitches on millis() overflow (49.7-day rollover).
static void drawTicker() {
  static char           tickerBuf[400] = "Loading news...";
  static int            tickerLen      = 15;
  static unsigned long  builtFromFetch = 0;

  if (hnCount > 0 && pageLastFetch[PAGE_HN] != builtFromFetch) {
    builtFromFetch = pageLastFetch[PAGE_HN];
    int p = 0;
    const char sep[] = "  *  ";
    const int  sepLen = sizeof(sep) - 1;
    for (int i = 0; i < hnCount; i++) {
      const char* t = hnStories[i].title;
      int tl = (int)strlen(t);
      if (p + tl + sepLen >= (int)sizeof(tickerBuf)) break;
      memcpy(tickerBuf + p, t, tl);   p += tl;
      memcpy(tickerBuf + p, sep, sepLen); p += sepLen;
    }
    tickerBuf[p] = '\0';
    tickerLen = p;
  }

  if (tickerLen <= 0) return;
  int widthPx = tickerLen * 6;

  oled.setTextSize(1);
  oled.setTextWrap(false);

  if (widthPx <= OLED_W) {
    oled.setCursor((OLED_W - widthPx) / 2, 55);
    oled.print(tickerBuf);
    return;
  }
  uint64_t ms = (uint64_t)millis();
  long offset = (long)((ms * 18 / 1000) % (uint64_t)widthPx);  // 18 px/sec
  oled.setCursor(-offset, 55);
  oled.print(tickerBuf);
  oled.setCursor(-offset + widthPx, 55);
  oled.print(tickerBuf);
}

void drawOled() {
  if (!oledOk) return;
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextWrap(true);  // ticker turns this off; restore for other text

  bool wxReady     = pageHasData[PAGE_WEATHER] || pageHasData[PAGE_CLOCK];
  bool aqiReady    = pageHasData[PAGE_AIRQ];
  bool svrReady    = pageHasData[PAGE_SERVER];
  bool cryptoReady = pageHasData[PAGE_CRYPTO];

  // ---- YELLOW HEADER BAND (y=0..16) — headers only ----
  // Left: condition. Right: today's Hi/Lo. weatherCodeStr returns short
  // labels (max "Snow shwr" = 9 chars), so this fits 128 px even with
  // double-digit negatives.
  oled.setTextSize(1);
  const char* cond = wxReady ? weatherCodeStr(weather.code) : "Loading";
  oled.setCursor(2, 4);
  oled.print(cond);
  if (wxReady) {
    char hl[16];
    snprintf(hl, sizeof(hl), "H%d L%d",
             (int)roundf(weather.tempMax), (int)roundf(weather.tempMin));
    int hlw = (int)strlen(hl) * 6;
    oled.setCursor(OLED_W - hlw - 2, 4);
    oled.print(hl);
  }

  // ---- DIVIDERS ----
  oled.drawFastHLine(0, 33, OLED_W, SSD1306_WHITE);  // top/middle row
  oled.drawFastVLine(64, 17, 36, SSD1306_WHITE);     // continuous column splitter
  oled.drawFastHLine(0, 53, OLED_W, SSD1306_WHITE);  // middle/ticker

  // ---- TOP-LEFT: temperature + small weather icon (y=17..32) ----
  // Temp at left, icon at right of the half-cell. Layout shifted down by
  // one row so the size-2 cell no longer touches the yellow strip's
  // bottom edge at y=16.
  char tb[8];
  if (wxReady) snprintf(tb, sizeof(tb), "%d", (int)roundf(weather.temp));
  else         strcpy(tb, "--");
  int tlen = (int)strlen(tb);
  int tw   = tlen * 12;
  oled.setTextSize(2);
  oled.setCursor(2, 17);
  oled.print(tb);
  oled.drawCircle(2 + tw + 3, 18, 2, SSD1306_WHITE);  // degree ring
  if (wxReady) oledWeatherIcon(48, 24, weather.code);

  // ---- TOP-RIGHT: BTC / ETH prices (y=17..32) ----
  // Two size-1 lines exactly fill 16 px. Up/down filled-triangle arrow at
  // the right edge tracks the 24h change sign; price label uses formatCryptoPrice.
  oled.setTextSize(1);
  for (int i = 0; i < 2; i++) {
    CryptoCoin& c = coins[i];
    int y = 17 + i * 8;
    oled.setCursor(67, y);
    if (cryptoReady) {
      char pb[12];
      formatCryptoPrice(pb, sizeof(pb), c.price);
      oled.printf("%s %s", c.label, pb);
      int ax = 122, ay = y + 1;
      if (c.change24h >= 0) {
        oled.fillTriangle(ax, ay + 5, ax + 4, ay + 5, ax + 2, ay,     SSD1306_WHITE);
      } else {
        oled.fillTriangle(ax, ay,     ax + 4, ay,     ax + 2, ay + 5, SSD1306_WHITE);
      }
    } else {
      oled.printf("%s --", c.label);
    }
  }

  // ---- MIDDLE-LEFT: AQI + smiley (y=34..52) ----
  if (aqiReady) {
    char ab[8]; snprintf(ab, sizeof(ab), "%d", air.aqi);
    oled.setTextSize(2);
    oled.setCursor(2, 36);
    oled.print(ab);
    oledSmiley(52, 44, aqiMood(air.aqi));
  } else {
    oled.setTextSize(2);
    oled.setCursor(2, 36); oled.print("--");
  }

  // ---- MIDDLE-RIGHT: server stats with mini bars ----
  // Text uses %3d so width is constant (30 px) regardless of value, which
  // keeps the bar's left edge fixed. Bar is 20 px wide at the right edge.
  oled.setTextSize(1);
  if (svrReady) {
    oled.setCursor(68, 37);
    oled.printf("R%3d%%", (int)roundf(server.ramPct));
    oledMiniBar(106, 38, 20, 5, server.ramPct);
    oled.setCursor(68, 45);
    oled.printf("C%3d%%", (int)roundf(server.cpuPct));
    oledMiniBar(106, 46, 20, 5, server.cpuPct);
  } else {
    oled.setCursor(68, 37); oled.print("R  --");
    oled.setCursor(68, 45); oled.print("C  --");
  }

  // ---- TICKER (y=54..62): HN headlines marquee ----
  drawTicker();

  oled.display();
}
