// ============================================================
// net.ino — HTTP fetch helper shared by every fetcher.
// All `.ino` files in this folder are concatenated by the Arduino
// build system, so this file shares globals with sketch_may23a.ino.
// ============================================================

// One-shot GET. Auto-selects WiFiClient / WiFiClientSecure based on scheme,
// drops TLS verification (we hit only public/local APIs), and times out at
// 8 s so a flaky upstream can't stall the fetch task indefinitely.
bool httpGet(const char* url, String& out) {
  HTTPClient http;
  bool began = false;
  WiFiClient        plain;
  WiFiClientSecure  secure;
  bool isHttps = (strncmp(url, "https://", 8) == 0);
  if (isHttps) {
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

// String overload for the rare caller that already builds a String.
bool httpGet(const String& url, String& out) {
  return httpGet(url.c_str(), out);
}
