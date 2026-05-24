// ============================================================
// Skopje Dashboard v2 - ESP32 + 1.8" ST7735 (128x160, vertical)
// Pages: Clock | Weather | FX | Crypto | Air | Quake | HN | Server
// Short-press BOOT  -> next page
// Long-press  BOOT  -> force refresh current page
// Double-tap  BOOT  -> toggle slideshow (auto-advance every 8s)
// ============================================================
// File map (all .ino files in this folder are concatenated by the
// Arduino build into a single compilation unit, so globals + types
// declared here are visible to every file below):
//   sketch_may23a.ino  this file: includes, config, globals, setup/loop,
//                      button state machine, orchestration
//   net.ino            httpGet helper
//   fetchers.ino       per-page network fetchers + Netdata helpers
//   render_tft.ino     TFT page renderers + shared chrome
//   render_oled.ino    SSD1306 secondary display rendering
//   partitions.csv     huge_app partition layout (3 MB app, no OTA)
// ============================================================

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <time.h>

// ---------------- CONFIG -------------------------------------
const char* WIFI_SSID = "Daki 2.4Ghz";
const char* WIFI_PASS = "15051997";

const float SKOPJE_LAT = 41.9981f;
const float SKOPJE_LON = 21.4254f;

const char* NETDATA_BASE = "http://192.168.100.81:8090/netdata/api/v1";
const char* TZ_STR       = "CET-1CEST,M3.5.0,M10.5.0/3";

const int BUTTON_PIN = 0;
const int SCREEN_W   = 128;
const int SCREEN_H   = 160;

const unsigned long SLIDESHOW_MS = 8000;
const unsigned long LONG_MS      = 600;
const unsigned long DOUBLE_MS    = 400;
const unsigned long DEBOUNCE_MS  = 30;

// ---------------- DISPLAY + SPRITE ---------------------------
TFT_eSPI    tft = TFT_eSPI();
TFT_eSprite spr = TFT_eSprite(&tft);
bool useSpr = false;

// ---------------- OLED (secondary) ---------------------------
#define OLED_W    128
#define OLED_H     64
#define OLED_SDA   16
#define OLED_SCL   17
Adafruit_SSD1306 oled(OLED_W, OLED_H, &Wire, -1);
bool          oledOk        = false;
unsigned long lastOledTick  = 0;

// ---------------- PAGES --------------------------------------
enum Page {
  PAGE_CLOCK, PAGE_WEATHER, PAGE_FX, PAGE_CRYPTO,
  PAGE_AIRQ, PAGE_QUAKE, PAGE_HN, PAGE_SERVER, NUM_PAGES
};
const char* PAGE_NAMES[] = {
  "Clock", "Weather", "FX", "Crypto", "Air", "Quake", "HN", "Server"
};
const uint16_t PAGE_ACCENTS[] = {
  TFT_CYAN,        // Clock
  TFT_YELLOW,      // Weather
  TFT_GREENYELLOW, // FX
  TFT_ORANGE,      // Crypto
  TFT_GREEN,       // Air
  TFT_RED,         // Quake
  TFT_ORANGE,      // HN
  TFT_MAGENTA      // Server
};

Page currentPage = PAGE_CLOCK;
unsigned long pageLastFetch[NUM_PAGES] = {0};
bool          pageHasData[NUM_PAGES]   = {false};

const unsigned long REFRESH_MS[NUM_PAGES] = {
  60UL * 1000,             // Clock:    1 min (refreshes weather data for sunrise)
  10UL * 60 * 1000,        // Weather: 10 min
  6UL  * 60 * 60 * 1000,   // FX:       6 h
  30UL * 1000,             // Crypto:  30 s
  10UL * 60 * 1000,        // Air:     10 min
  10UL * 60 * 1000,        // Quake:   10 min
  5UL  * 60 * 1000,        // HN:       5 min
  10UL * 1000              // Server:  10 s
};

// ---------------- DATA ---------------------------------------
struct WeatherData {
  float temp, feelsLike, windKph, tempMax, tempMin;
  int   humidity, code;
  char  sunrise[6];   // "HH:MM"
  char  sunset[6];
} weather = {0,0,0,0,0,0,0,"--:--","--:--"};

struct CryptoCoin {
  const char* symbol;
  const char* label;
  uint16_t    color;
  float       price;
  float       change24h;
  float       spark[24];
  int         sparkCount;
};

CryptoCoin coins[] = {
  {"BTCUSDT", "BTC", TFT_ORANGE, 0, 0, {0}, 0},
  {"ETHUSDT", "ETH", TFT_CYAN,   0, 0, {0}, 0},
  {"ADAUSDT", "ADA", TFT_BLUE,   0, 0, {0}, 0},
};
const int NUM_COINS = sizeof(coins) / sizeof(coins[0]);

struct AirData { float pm10, pm25; int aqi; } air = {0,0,0};

struct HNStory { char title[100]; int score; int comments; };
HNStory hnStories[4];
int     hnCount = 0;

struct FXData { float eurMkd, usdMkd, eurUsd; } fx = {0,0,0};

struct Quake {
  float mag;
  char  place[40];
  float distKm;
  time_t when;
};
Quake quakes[3];
int   quakeCount = 0;

#define HIST_N 60
struct ServerData {
  char  hostname[32];
  char  os[24];
  int   cores;
  float ramTotalMB;
  float cpuPct;
  float ramUsedMB;
  float ramPct;
  float load1, load5, load15;
  bool  infoLoaded;

  char  diskChart[40];
  float diskUsedGB;
  float diskAvailGB;
  float diskPct;

  float netRxKBs;
  float netTxKBs;

  long  uptimeSec;

  float cpuHist[HIST_N];
  float ramHist[HIST_N];
  int   histCount;

  float cpuTempC;       // 0 if unavailable
  int   procsRunning;   // 0 if unavailable
  char  tempChart[48];
} server = {"?","?",0,0,0,0,0,0,0,0,false,"",0,0,0,0,0,0,{0},{0},0,0.0f,0,""};

// ---------------- ASYNC FETCH STATE --------------------------
// Bitmask of pages waiting to be fetched. Bit N set => fetch PAGE_N.
// Set from any core; cleared by the fetch task after the call returns.
// Idempotent: re-requesting an already-pending page is a no-op.
volatile bool     fetchInFlight = false;
volatile uint16_t fetchPending  = 0;

bool          slideshow       = false;
unsigned long lastPageAdvance = 0;
unsigned long lastHeaderTick  = 0;

// ---------------- CROSS-FILE FORWARD DECLARATIONS ------------
// The Arduino build auto-generates prototypes for top-level functions,
// but those prototypes can land above where types like Page / TFT_eSPI*
// are visible. Declaring the cross-file entry points by hand below the
// type definitions is the safe way to keep everything compiling no
// matter how the auto-generator decides to splice things in.
bool fetchPage(Page p);                                            // fetchers.ino
const char* weatherCodeStr(int c);                                 // fetchers.ino
bool httpGet(const char* url, String& out);                        // net.ino
bool httpGet(const String& url, String& out);                      // net.ino
void drawHeader(TFT_eSPI* g, const char* title);                   // render_tft.ino
void drawFooter(TFT_eSPI* g);                                      // render_tft.ino
void drawLoading(TFT_eSPI* g);                                     // render_tft.ino
void renderClock(TFT_eSPI* g);                                     // render_tft.ino
void renderWeather(TFT_eSPI* g);                                   // render_tft.ino
void renderFX(TFT_eSPI* g);                                        // render_tft.ino
void renderCrypto(TFT_eSPI* g);                                    // render_tft.ino
void renderAir(TFT_eSPI* g);                                       // render_tft.ino
void renderQuake(TFT_eSPI* g);                                     // render_tft.ino
void renderHN(TFT_eSPI* g);                                        // render_tft.ino
void renderServer(TFT_eSPI* g);                                    // render_tft.ino
void drawOled();                                                   // render_oled.ino

// ---------------- FETCH TASK (core 0) ------------------------
void fetchTask(void*) {
  for (;;) {
    // Pick what to fetch next: prefer the page the user is currently looking
    // at, otherwise drain pending preloads/refreshes in page order.
    int pick = -1;
    int cp   = (int)currentPage;
    if (fetchPending & (1u << cp)) {
      pick = cp;
    } else {
      for (int i = 0; i < NUM_PAGES; i++) {
        if (fetchPending & (1u << i)) { pick = i; break; }
      }
    }
    if (pick >= 0) {
      fetchInFlight = true;
      bool ok = fetchPage((Page)pick);
      if (ok) {
        pageHasData[pick]   = true;
        pageLastFetch[pick] = millis();
        // Weather and Clock share the same upstream — mark both fresh.
        if (pick == PAGE_WEATHER) {
          pageHasData[PAGE_CLOCK]   = true;
          pageLastFetch[PAGE_CLOCK] = millis();
        }
        if (pick == PAGE_CLOCK) {
          pageHasData[PAGE_WEATHER]   = true;
          pageLastFetch[PAGE_WEATHER] = millis();
        }
      }
      fetchPending  &= ~(1u << pick);
      fetchInFlight  = false;
    }
    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
}

// ---------------- PAGE DISPATCH ------------------------------
void renderPage() {
  TFT_eSPI* g = useSpr ? (TFT_eSPI*)&spr : &tft;
  if (useSpr) spr.fillSprite(TFT_BLACK);

  bool hasData = pageHasData[currentPage];
  const char* loadingTitle = PAGE_NAMES[currentPage];

  if (currentPage == PAGE_CLOCK) {
    renderClock(g);  // NTP-only — always renders something
  } else if (!hasData) {
    drawHeader(g, loadingTitle);
    drawLoading(g);
    drawFooter(g);
  } else {
    switch (currentPage) {
      case PAGE_WEATHER: renderWeather(g); break;
      case PAGE_FX:      renderFX(g);      break;
      case PAGE_CRYPTO:  renderCrypto(g);  break;
      case PAGE_AIRQ:    renderAir(g);     break;
      case PAGE_QUAKE:   renderQuake(g);   break;
      case PAGE_HN:      renderHN(g);      break;
      case PAGE_SERVER:  renderServer(g);  break;
      default: break;
    }
  }

  if (useSpr) spr.pushSprite(0, 0);
}

// ---------------- ORCHESTRATION ------------------------------
void requestFetch(Page p) {
  fetchPending |= (1u << (int)p);
}

// Quick horizontal wipe in the new page's accent color before rendering.
// Drawn directly to TFT so it's visible immediately; renderPage() then
// repaints from the sprite, replacing the wipe with new content.
void wipeTransition() {
  uint16_t a = PAGE_ACCENTS[currentPage];
  for (int x = 0; x < SCREEN_W; x += 6) {
    tft.fillRect(x, 0, 6, SCREEN_H, a);
    delay(4);
  }
}

// ---------------- BUTTON STATE MACHINE -----------------------
unsigned long pressStart      = 0;
unsigned long pendingShortAt  = 0;
bool          awaitingSecond  = false;
bool          wasPressed      = false;

void onShortPress() {
  currentPage = (Page)((currentPage + 1) % NUM_PAGES);
  lastPageAdvance = millis();
  wipeTransition();
  renderPage();
}
void onLongPress() {
  // Keep stale data on-screen; only kick off a fresh fetch. The header
  // spinner is the user's feedback that a refresh is in progress.
  pageLastFetch[currentPage] = 0;
  requestFetch(currentPage);
  renderPage();
}
void onDoublePress() {
  slideshow = !slideshow;
  lastPageAdvance = millis();
  renderPage();
}

void checkButton() {
  bool pressed = digitalRead(BUTTON_PIN) == LOW;
  unsigned long now = millis();

  if (pressed && !wasPressed) {
    pressStart = now;
    wasPressed = true;
  } else if (!pressed && wasPressed) {
    wasPressed = false;
    unsigned long dur = now - pressStart;
    if (dur < DEBOUNCE_MS) return;
    if (dur >= LONG_MS) {
      onLongPress();
      awaitingSecond = false;
    } else if (awaitingSecond && (now - pendingShortAt) < DOUBLE_MS) {
      onDoublePress();
      awaitingSecond = false;
    } else {
      pendingShortAt = now;
      awaitingSecond = true;
    }
  }

  if (awaitingSecond && (now - pendingShortAt) > DOUBLE_MS) {
    onShortPress();
    awaitingSecond = false;
  }
}

// ---------------- SPLASH -------------------------------------
void showSplash() {
  TFT_eSPI* g = useSpr ? (TFT_eSPI*)&spr : &tft;
  if (useSpr) spr.fillSprite(TFT_BLACK); else tft.fillScreen(TFT_BLACK);

  g->setTextColor(TFT_CYAN, TFT_BLACK);
  g->setTextSize(2);
  g->setCursor(4, 14); g->print("Skopje");
  g->setCursor(4, 32); g->print("Dashbrd");

  g->setTextSize(1);
  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 60); g->print("SSID");
  g->setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  g->setCursor(4, 72); g->print(WIFI_SSID);

  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 86); g->print("IP");
  g->setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  g->setCursor(4, 98); g->print(WiFi.localIP().toString());

  g->setTextColor(TFT_WHITE, TFT_BLACK);
  g->setCursor(4, 110); g->print("MAC");
  g->setTextColor(TFT_DARKGREY, TFT_BLACK);
  g->setCursor(4, 122); g->print(WiFi.macAddress());

  g->setTextColor(TFT_DARKGREY, TFT_BLACK);
  g->setCursor(4, 140); g->printf("%s %s", __DATE__, __TIME__);

  // Bar outline
  g->drawRect(4, 152, 120, 5, TFT_DARKGREY);
  if (useSpr) spr.pushSprite(0, 0);

  // Animated fill
  for (int p = 0; p <= 100; p += 2) {
    int w = (118 * p) / 100;
    g->fillRect(5, 153, w, 3, TFT_GREENYELLOW);
    if (useSpr) spr.pushSprite(0, 0);
    delay(18);
  }
  delay(150);
}

// ---------------- SETUP / LOOP -------------------------------
void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  tft.init();
  tft.setRotation(0);
  tft.fillScreen(TFT_BLACK);

  spr.setColorDepth(16);
  void* sprBuf = spr.createSprite(SCREEN_W, SCREEN_H);
  useSpr = (sprBuf != nullptr);
  if (useSpr) spr.fillSprite(TFT_BLACK);

  // Secondary OLED on its own I2C bus (does not touch SPI/TFT pins).
  // Probe both common SSD1306 addresses (0x3C / 0x3D) with a short timeout
  // *before* calling oled.begin() — a floating I2C bus can latch a phantom
  // ACK that makes begin() return true, after which every oled.display()
  // blocks for seconds on per-byte Wire timeouts and the BOOT-button
  // polling in loop() effectively stops working.
  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.setClock(400000);
  Wire.setTimeOut(50);
  uint8_t oledAddr = 0;
  const uint8_t probeAddrs[] = { 0x3C, 0x3D };
  for (size_t i = 0; i < sizeof(probeAddrs); i++) {
    Wire.beginTransmission(probeAddrs[i]);
    if (Wire.endTransmission() == 0) { oledAddr = probeAddrs[i]; break; }
  }
  if (oledAddr) {
    oledOk = oled.begin(SSD1306_SWITCHCAPVCC, oledAddr);
    Serial.printf("[OLED] found at 0x%02X, begin=%d\n", oledAddr, oledOk);
  } else {
    oledOk = false;
    Serial.println("[OLED] no device on I2C (SDA=16 SCL=17); check wiring");
  }
  if (oledOk) {
    oled.clearDisplay();
    oled.setTextColor(SSD1306_WHITE);
    oled.setTextSize(1);
    oled.setCursor(0, 0);  oled.println("Skopje Dash");
    oled.setCursor(0, 12); oled.println("Booting...");
    oled.display();
  }

  tft.setTextColor(TFT_WHITE);
  tft.setTextSize(1);
  tft.setCursor(4, 4);
  tft.println("WiFi...");

  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(300);
    tft.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    setenv("TZ", TZ_STR, 1);
    tzset();

    // Quick OLED IP splash — the 2 Hz drawOled() in loop() overwrites this
    // shortly after first render.
    if (oledOk) {
      oled.clearDisplay();
      oled.setTextSize(1);
      oled.setTextColor(SSD1306_WHITE);
      oled.setCursor(0,  0); oled.println("Skopje Dash");
      oled.setCursor(0, 16); oled.print("IP   "); oled.println(WiFi.localIP());
      oled.setCursor(0, 28); oled.print("SSID "); oled.println(WIFI_SSID);
      oled.display();
    }
  }

  showSplash();

  xTaskCreatePinnedToCore(fetchTask, "fetch", 8192, NULL, 1, NULL, 0);

  // Preload every page in the background so navigating to one shows real
  // data instead of "Loading...". The current page is fetched first.
  for (int i = 0; i < NUM_PAGES; i++) requestFetch((Page)i);

  renderPage();
}

void loop() {
  checkButton();
  unsigned long now = millis();

  // Slideshow auto-advance
  if (slideshow && (now - lastPageAdvance > SLIDESHOW_MS)) {
    currentPage = (Page)((currentPage + 1) % NUM_PAGES);
    lastPageAdvance = now;
    wipeTransition();
    renderPage();
  }

  // Trigger fetch if stale (idempotent — request is just an or'd-in bit)
  bool stale = !pageHasData[currentPage] ||
               (now - pageLastFetch[currentPage]) > REFRESH_MS[currentPage];
  if (stale) requestFetch(currentPage);

  // Tick rate adapts to what's on screen so animations stay smooth:
  //   loader (no data yet) -> 10 fps
  //   clock (pulsing colon, seconds bar) -> 4 fps
  //   anything mid-fetch (spinner) -> 5 fps
  //   otherwise -> 1 fps (just refreshes clock + RSSI)
  unsigned long interval = 1000;
  if (!pageHasData[currentPage] && currentPage != PAGE_CLOCK) interval = 100;
  else if (currentPage == PAGE_CLOCK) interval = 250;
  else if (fetchInFlight) interval = 200;

  if (now - lastHeaderTick > interval) {
    lastHeaderTick = now;
    renderPage();
  }

  // Secondary OLED at 10 Hz: the HN ticker needs ~10 fps to scroll
  // smoothly. A full 128x64 frame is ~1 KB; at 400 kHz I2C each push is
  // ~25 ms, so 10 Hz still leaves the bus mostly idle.
  if (now - lastOledTick > 100) {
    lastOledTick = now;
    drawOled();
  }

  delay(15);
}
