// ============================================================
// Skopje Dashboard v2 - ESP32 + 1.8" ST7735 (128x160, vertical)
// Pages: Clock | Weather | FX | Crypto | Air | Quake | HN | Server
// Short-press BOOT  -> next page
// Long-press  BOOT  -> force refresh current page
// Double-tap  BOOT  -> toggle slideshow (auto-advance every 8s)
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

// ---------------- HTTP HELPER --------------------------------
bool httpGet(const String& url, String& out) {
  HTTPClient http;
  bool began = false;
  WiFiClient        plain;
  WiFiClientSecure  secure;
  if (url.startsWith("https://")) {
    secure.setInsecure();
    began = http.begin(secure, url);
  } else {
    began = http.begin(plain, url);
  }
  if (!began) return false;
  http.setTimeout(8000);
  int code = http.GET();
  if (code == 200) out = http.getString();
  http.end();
  return code == 200;
}

// ---------------- FETCHERS -----------------------------------
const char* weatherCodeStr(int c) {
  if (c == 0)  return "Clear";
  if (c <= 3)  return "Cloudy";
  if (c <= 48) return "Fog";
  if (c <= 57) return "Drizzle";
  if (c <= 67) return "Rain";
  if (c <= 77) return "Snow";
  if (c <= 82) return "Showers";
  if (c <= 86) return "Snow shwr";
  if (c <= 99) return "T-storm";
  return "?";
}

static void copyHm(const char* iso, char* out) {
  // iso format "YYYY-MM-DDTHH:MM"
  if (!iso || strlen(iso) < 16) { strcpy(out, "--:--"); return; }
  out[0]=iso[11]; out[1]=iso[12]; out[2]=':'; out[3]=iso[14]; out[4]=iso[15]; out[5]='\0';
}

bool fetchWeather() {
  String url = String("https://api.open-meteo.com/v1/forecast?latitude=") + SKOPJE_LAT +
               "&longitude=" + SKOPJE_LON +
               "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m" +
               "&daily=temperature_2m_max,temperature_2m_min,sunrise,sunset&timezone=Europe%2FSkopje&forecast_days=1";
  String body;
  if (!httpGet(url, body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  weather.temp      = doc["current"]["temperature_2m"]        | 0.0f;
  weather.feelsLike = doc["current"]["apparent_temperature"]  | 0.0f;
  weather.humidity  = doc["current"]["relative_humidity_2m"]  | 0;
  weather.windKph   = doc["current"]["wind_speed_10m"]        | 0.0f;
  weather.code      = doc["current"]["weather_code"]          | 0;
  weather.tempMax   = doc["daily"]["temperature_2m_max"][0]   | 0.0f;
  weather.tempMin   = doc["daily"]["temperature_2m_min"][0]   | 0.0f;
  copyHm(doc["daily"]["sunrise"][0] | "", weather.sunrise);
  copyHm(doc["daily"]["sunset"][0]  | "", weather.sunset);
  return true;
}

bool fetchAir() {
  String url = String("https://air-quality-api.open-meteo.com/v1/air-quality?latitude=") +
               SKOPJE_LAT + "&longitude=" + SKOPJE_LON +
               "&current=pm10,pm2_5,european_aqi&timezone=Europe%2FSkopje";
  String body;
  if (!httpGet(url, body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  air.pm10 = doc["current"]["pm10"]          | 0.0f;
  air.pm25 = doc["current"]["pm2_5"]         | 0.0f;
  air.aqi  = doc["current"]["european_aqi"]  | 0;
  return true;
}

bool fetchTicker(CryptoCoin& c) {
  String body;
  if (!httpGet(String("https://api.binance.com/api/v3/ticker/24hr?symbol=") + c.symbol, body))
    return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  c.price     = doc["lastPrice"].as<float>();
  c.change24h = doc["priceChangePercent"].as<float>();
  return true;
}

bool fetchSpark(CryptoCoin& c) {
  String body;
  if (!httpGet(String("https://api.binance.com/api/v3/klines?symbol=") + c.symbol + "&interval=1h&limit=24", body))
    return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  JsonArray arr = doc.as<JsonArray>();
  c.sparkCount = 0;
  for (JsonArray k : arr) {
    if (c.sparkCount >= 24) break;
    c.spark[c.sparkCount++] = k[4].as<float>();
  }
  return c.sparkCount > 0;
}

bool fetchCrypto() {
  bool ok = true;
  for (int i = 0; i < NUM_COINS; i++) {
    if (!fetchTicker(coins[i])) ok = false;
    if (!fetchSpark (coins[i])) ok = false;
  }
  return ok;
}

bool fetchHN() {
  String body;
  if (!httpGet("https://hacker-news.firebaseio.com/v0/topstories.json", body)) return false;
  JsonDocument ids;
  if (deserializeJson(ids, body)) return false;

  hnCount = 0;
  JsonArray a = ids.as<JsonArray>();
  for (size_t i = 0; i < a.size() && hnCount < 4; i++) {
    int id = a[i].as<int>();
    String itemBody;
    if (!httpGet(String("https://hacker-news.firebaseio.com/v0/item/") + id + ".json", itemBody)) continue;
    JsonDocument item;
    if (deserializeJson(item, itemBody)) continue;
    const char* t = item["title"] | "";
    strncpy(hnStories[hnCount].title, t, sizeof(hnStories[hnCount].title) - 1);
    hnStories[hnCount].title[sizeof(hnStories[hnCount].title) - 1] = '\0';
    hnStories[hnCount].score    = item["score"]       | 0;
    hnStories[hnCount].comments = item["descendants"] | 0;
    hnCount++;
  }
  return hnCount > 0;
}

bool fetchFX() {
  // open.er-api.com — free, no key, supports MKD. frankfurter.app dropped MKD
  // and now 301-redirects to .dev which HTTPClient doesn't follow by default.
  String body;
  if (!httpGet("https://open.er-api.com/v6/latest/EUR", body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  fx.eurUsd = doc["rates"]["USD"] | 0.0f;
  fx.eurMkd = doc["rates"]["MKD"] | 0.0f;
  fx.usdMkd = (fx.eurUsd > 0) ? (fx.eurMkd / fx.eurUsd) : 0.0f;
  return fx.eurUsd > 0 && fx.eurMkd > 0 && fx.usdMkd > 0;
}

static float haversineKm(float lat1, float lon1, float lat2, float lon2) {
  const float R = 6371.0f;
  float dLat = (lat2 - lat1) * (float)M_PI / 180.0f;
  float dLon = (lon2 - lon1) * (float)M_PI / 180.0f;
  float a = sinf(dLat/2)*sinf(dLat/2) +
            cosf(lat1 * (float)M_PI/180.0f) * cosf(lat2 * (float)M_PI/180.0f) *
            sinf(dLon/2)*sinf(dLon/2);
  return 2 * R * atan2f(sqrtf(a), sqrtf(1 - a));
}

bool fetchQuakes() {
  String body;
  if (!httpGet("https://earthquake.usgs.gov/earthquakes/feed/v1.0/summary/2.5_day.geojson", body))
    return false;
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (err) return false;
  JsonArray feats = doc["features"].as<JsonArray>();
  quakeCount = 0;
  for (JsonObject f : feats) {
    if (quakeCount >= 3) break;
    JsonArray coords = f["geometry"]["coordinates"].as<JsonArray>();
    if (coords.size() < 2) continue;
    float lon = coords[0].as<float>();
    float lat = coords[1].as<float>();
    float d = haversineKm(SKOPJE_LAT, SKOPJE_LON, lat, lon);
    if (d > 500.0f) continue;
    Quake& q = quakes[quakeCount++];
    q.mag = f["properties"]["mag"]     | 0.0f;
    q.distKm = d;
    long long ms = f["properties"]["time"] | (long long)0;
    q.when = (time_t)(ms / 1000);
    const char* pl = f["properties"]["place"] | "";
    strncpy(q.place, pl, sizeof(q.place) - 1);
    q.place[sizeof(q.place) - 1] = '\0';
  }
  return true;  // may be 0 quakes — that's still success
}

// ---- Netdata helpers ----------------------------------------
bool fetchChartSum(const char* chart, float& sumOut) {
  String url = String(NETDATA_BASE) + "/data?chart=" + chart +
               "&after=-1&points=1&format=json&options=absolute";
  String body;
  if (!httpGet(url, body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  JsonArray rows = doc["data"].as<JsonArray>();
  if (rows.size() == 0) return false;
  JsonArray row = rows[0].as<JsonArray>();
  float s = 0;
  for (size_t i = 1; i < row.size(); i++) s += row[i].as<float>();
  sumOut = s;
  return true;
}

bool fetchChartCol(const char* chart, const char* col, float& out) {
  String url = String(NETDATA_BASE) + "/data?chart=" + chart +
               "&after=-1&points=1&format=json&options=absolute";
  String body;
  if (!httpGet(url, body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  JsonArray labels = doc["labels"].as<JsonArray>();
  JsonArray rows   = doc["data"].as<JsonArray>();
  if (labels.size() == 0 || rows.size() == 0) return false;
  JsonArray row = rows[0].as<JsonArray>();
  for (size_t i = 0; i < labels.size(); i++) {
    if (strcmp(labels[i] | "", col) == 0 && i < row.size()) {
      out = row[i].as<float>();
      return true;
    }
  }
  return false;
}

bool findDiskChart() {
  String body;
  if (!httpGet(String(NETDATA_BASE) + "/charts", body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  JsonObject charts = doc["charts"].as<JsonObject>();
  for (JsonPair kv : charts) {
    const char* id = kv.key().c_str();
    if (strncmp(id, "disk_space.", 11) == 0) {
      strncpy(server.diskChart, id, sizeof(server.diskChart) - 1);
      server.diskChart[sizeof(server.diskChart) - 1] = '\0';
      return true;
    }
  }
  return false;
}

// CPU temperature lives on system-specific sensor charts. Prefer Intel
// coretemp, then AMD k10temp, then any sensors.*temp* — first match wins.
bool findTempChart() {
  String body;
  if (!httpGet(String(NETDATA_BASE) + "/charts", body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  JsonObject charts = doc["charts"].as<JsonObject>();
  const char* prefixes[] = { "sensors.coretemp", "sensors.k10temp", "sensors." };
  for (size_t p = 0; p < sizeof(prefixes) / sizeof(prefixes[0]); p++) {
    const char* pref = prefixes[p];
    size_t prefLen = strlen(pref);
    for (JsonPair kv : charts) {
      const char* id = kv.key().c_str();
      if (strncmp(id, pref, prefLen) == 0 && strstr(id, "temp")) {
        strncpy(server.tempChart, id, sizeof(server.tempChart) - 1);
        server.tempChart[sizeof(server.tempChart) - 1] = '\0';
        return true;
      }
    }
  }
  return false;
}

bool fetchServerInfo() {
  String body;
  if (!httpGet(String(NETDATA_BASE) + "/info", body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  const char* h = doc["mirrored_hosts"][0] | (doc["hostname"] | "host");
  const char* o = doc["os_name"] | (doc["os_id"] | "?");
  strncpy(server.hostname, h, sizeof(server.hostname) - 1);
  server.hostname[sizeof(server.hostname) - 1] = '\0';
  strncpy(server.os, o, sizeof(server.os) - 1);
  server.os[sizeof(server.os) - 1] = '\0';
  server.cores      = doc["cores_total"] | 0;
  server.ramTotalMB = (doc["ram_total"] | 0.0f) / (1024.0f * 1024.0f);
  server.uptimeSec  = doc["uptime"] | 0L;
  server.infoLoaded = true;
  findDiskChart();
  findTempChart();
  return true;
}

static void pushHist(float* buf, int& count, float v) {
  if (count < HIST_N) {
    buf[count++] = v;
  } else {
    for (int i = 1; i < HIST_N; i++) buf[i-1] = buf[i];
    buf[HIST_N - 1] = v;
  }
}

bool fetchServer() {
  bool ok = true;
  if (!server.infoLoaded) {
    if (!fetchServerInfo()) ok = false;
  } else {
    // refresh uptime occasionally (cheap; piggyback on info every fetch)
    String body;
    if (httpGet(String(NETDATA_BASE) + "/info", body)) {
      JsonDocument doc;
      if (!deserializeJson(doc, body)) {
        server.uptimeSec = doc["uptime"] | server.uptimeSec;
      }
    }
  }

  float cpu;
  if (fetchChartSum("system.cpu", cpu)) server.cpuPct = cpu; else ok = false;

  float used = 0, freeMB = 0, cached = 0, buffers = 0;
  bool ramOk = true;
  if (!fetchChartCol("system.ram", "used",    used))    ramOk = false;
  fetchChartCol("system.ram", "free",    freeMB);
  fetchChartCol("system.ram", "cached",  cached);
  fetchChartCol("system.ram", "buffers", buffers);
  if (ramOk) {
    server.ramUsedMB = used;
    float total = used + freeMB + cached + buffers;
    server.ramPct = total > 0 ? (used / total) * 100.0f : 0;
  } else ok = false;

  float l1 = 0, l5 = 0, l15 = 0;
  if (fetchChartCol("system.load", "load1",  l1))  server.load1  = l1; else ok = false;
  fetchChartCol("system.load", "load5",  l5);  server.load5  = l5;
  fetchChartCol("system.load", "load15", l15); server.load15 = l15;

  // Disk
  if (server.diskChart[0]) {
    float u = 0, av = 0;
    fetchChartCol(server.diskChart, "used",  u);
    fetchChartCol(server.diskChart, "avail", av);
    server.diskUsedGB  = u;
    server.diskAvailGB = av;
    float t = u + av;
    server.diskPct = t > 0 ? (u / t) * 100.0f : 0;
  }

  // Network — system.net is in kilobits/s by default; convert to KB/s (div 8).
  float rx = 0, tx = 0;
  fetchChartCol("system.net", "received", rx);
  fetchChartCol("system.net", "sent",     tx);
  server.netRxKBs = fabsf(rx) / 8.0f;
  server.netTxKBs = fabsf(tx) / 8.0f;

  // Running processes
  float runProcs = 0;
  if (fetchChartCol("system.processes", "running", runProcs))
    server.procsRunning = (int)runProcs;

  // CPU temp: scan all columns and take the max (Package + per-core),
  // so the hottest reading wins.
  if (server.tempChart[0]) {
    String url = String(NETDATA_BASE) + "/data?chart=" + server.tempChart +
                 "&after=-1&points=1&format=json&options=absolute";
    String body;
    if (httpGet(url, body)) {
      JsonDocument doc;
      if (!deserializeJson(doc, body)) {
        JsonArray rows = doc["data"].as<JsonArray>();
        if (rows.size() > 0) {
          JsonArray row = rows[0].as<JsonArray>();
          float mx = 0;
          for (size_t i = 1; i < row.size(); i++) {
            float v = row[i].as<float>();
            if (v > mx) mx = v;
          }
          if (mx > 0) server.cpuTempC = mx;
        }
      }
    }
  }

  pushHist(server.cpuHist, server.histCount, server.cpuPct);
  // Mirror into ramHist at the same slot — histCount was just advanced by the cpu push.
  if (server.histCount < HIST_N) {
    server.ramHist[server.histCount - 1] = server.ramPct;
  } else {
    for (int i = 1; i < HIST_N; i++) server.ramHist[i-1] = server.ramHist[i];
    server.ramHist[HIST_N - 1] = server.ramPct;
  }

  return ok;
}

bool fetchPage(Page p) {
  switch (p) {
    case PAGE_CLOCK:   return fetchWeather();  // shares sunrise/sunset
    case PAGE_WEATHER: return fetchWeather();
    case PAGE_FX:      return fetchFX();
    case PAGE_CRYPTO:  return fetchCrypto();
    case PAGE_AIRQ:    return fetchAir();
    case PAGE_QUAKE:   return fetchQuakes();
    case PAGE_HN:      return fetchHN();
    case PAGE_SERVER:  return fetchServer();
    default:           return false;
  }
}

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

// ---------------- DRAW HELPERS -------------------------------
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

// ---------------- OLED RENDER --------------------------------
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

// ---------------- RENDERERS ----------------------------------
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

  // Sunrise / sunset with small sun glyphs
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

// ---- Weather icon primitives ----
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
  // Secondary OLED. Probe both common SSD1306 addresses (0x3C / 0x3D) with a
  // short timeout *before* calling oled.begin() — a floating I2C bus can
  // latch a phantom ACK that makes begin() return true, after which every
  // oled.display() blocks for seconds on per-byte Wire timeouts and the
  // BOOT-button polling in loop() effectively stops working.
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
