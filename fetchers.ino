// ============================================================
// fetchers.ino — every per-page network fetcher + Netdata helpers.
//
// Conventions used throughout:
//   - URLs are built into a stack `char buf[256]` with snprintf, not via
//     `String(...) + ...`. Each `+` would allocate a new heap String, and
//     the fetchers run on the cooperative fetch task in a tight loop, so
//     even a few-byte churn per call adds up.
//   - JSON parsing uses ArduinoJson v7 `JsonDocument` (no fixed size).
//     For the larger responses we layer a `Filter` so only fields we
//     read are kept — see fetchHN and fetchQuakes.
//   - Fetchers return true on logical success; false on any HTTP/parse
//     failure or empty payload. The fetch task uses that to decide
//     whether to mark the page as having data.
// ============================================================

// ---- Weather-code → label ----------------------------------
// Open-Meteo's WMO weather codes condensed into one short string per band.
// Shared between TFT renderers and the OLED header.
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

// iso "YYYY-MM-DDTHH:MM" → "HH:MM" into a caller-owned 6-byte buffer.
static void copyHm(const char* iso, char* out) {
  if (!iso || strlen(iso) < 16) { strcpy(out, "--:--"); return; }
  out[0]=iso[11]; out[1]=iso[12]; out[2]=':'; out[3]=iso[14]; out[4]=iso[15]; out[5]='\0';
}

bool fetchWeather() {
  char url[320];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m"
           "&daily=temperature_2m_max,temperature_2m_min,sunrise,sunset"
           "&timezone=Europe%%2FSkopje&forecast_days=1",
           SKOPJE_LAT, SKOPJE_LON);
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
  char url[256];
  snprintf(url, sizeof(url),
           "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=%.4f"
           "&longitude=%.4f&current=pm10,pm2_5,european_aqi&timezone=Europe%%2FSkopje",
           SKOPJE_LAT, SKOPJE_LON);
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
  char url[128];
  snprintf(url, sizeof(url),
           "https://api.binance.com/api/v3/ticker/24hr?symbol=%s", c.symbol);
  String body;
  if (!httpGet(url, body)) return false;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return false;
  c.price     = doc["lastPrice"].as<float>();
  c.change24h = doc["priceChangePercent"].as<float>();
  return true;
}

bool fetchSpark(CryptoCoin& c) {
  char url[160];
  snprintf(url, sizeof(url),
           "https://api.binance.com/api/v3/klines?symbol=%s&interval=1h&limit=24",
           c.symbol);
  String body;
  if (!httpGet(url, body)) return false;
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

  // Each HN item is a small object but the API returns many fields we never
  // read (url, by, kids[], type, time, ...). A filter trims parsing to the
  // three keys we actually use — meaningful since fetchHN parses up to 4
  // items per refresh.
  JsonDocument itemFilter;
  itemFilter["title"] = true;
  itemFilter["score"] = true;
  itemFilter["descendants"] = true;

  hnCount = 0;
  JsonArray a = ids.as<JsonArray>();
  char itemUrl[96];
  for (size_t i = 0; i < a.size() && hnCount < 4; i++) {
    int id = a[i].as<int>();
    snprintf(itemUrl, sizeof(itemUrl),
             "https://hacker-news.firebaseio.com/v0/item/%d.json", id);
    String itemBody;
    if (!httpGet(itemUrl, itemBody)) continue;
    JsonDocument item;
    if (deserializeJson(item, itemBody, DeserializationOption::Filter(itemFilter))) continue;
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
  // Filter: only keep coordinates + the four properties we display. The
  // USGS geojson returns dozens of metadata fields per feature.
  JsonDocument filter;
  filter["features"][0]["geometry"]["coordinates"] = true;
  filter["features"][0]["properties"]["mag"]   = true;
  filter["features"][0]["properties"]["place"] = true;
  filter["features"][0]["properties"]["time"]  = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter));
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
// Build a /data?chart=... URL into the caller's buffer.
static void buildChartUrl(char* buf, size_t sz, const char* chart) {
  snprintf(buf, sz, "%s/data?chart=%s&after=-1&points=1&format=json&options=absolute",
           NETDATA_BASE, chart);
}

bool fetchChartSum(const char* chart, float& sumOut) {
  char url[256];
  buildChartUrl(url, sizeof(url), chart);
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
  char url[256];
  buildChartUrl(url, sizeof(url), chart);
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
  char url[128];
  snprintf(url, sizeof(url), "%s/charts", NETDATA_BASE);
  String body;
  if (!httpGet(url, body)) return false;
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
  char url[128];
  snprintf(url, sizeof(url), "%s/charts", NETDATA_BASE);
  String body;
  if (!httpGet(url, body)) return false;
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
  char url[128];
  snprintf(url, sizeof(url), "%s/info", NETDATA_BASE);
  String body;
  if (!httpGet(url, body)) return false;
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
    char url[128];
    snprintf(url, sizeof(url), "%s/info", NETDATA_BASE);
    String body;
    if (httpGet(url, body)) {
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
    char url[256];
    buildChartUrl(url, sizeof(url), server.tempChart);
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
