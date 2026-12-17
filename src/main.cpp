// =====================================================================
//  Claude-Usage-Wuerfel  -  Firmware fuer den NMMiner NM-TV-154
//  Zeigt Session- (5 h) und Wochen-Nutzung deines Claude-Abos an.
//
//  Datenquelle: GET https://api.anthropic.com/api/oauth/usage
//  (inoffiziell, dasselbe Endpoint wie Claude Code /usage - kann sich aendern)
//
//  Bedienung (Touch-Taste oben auf dem Wuerfel):
//    kurz tippen          -> Seite wechseln (Uebersicht / Details)
//    ~1 s halten          -> Helligkeit durchschalten
//    > 6 s halten         -> Setup-Portal (WLAN + Token neu eingeben)
// =====================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WiFiManager.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <time.h>
#include "roots.h"

// ---------- Hardware NM-TV-154 ----------
#define PIN_BL        19   // Backlight, aktiv LOW (PWM)
#define PIN_LCD_PWR   21   // Display-Versorgung, aktiv LOW
#define TOUCH_PIN     T9   // GPIO32, kapazitive Taste oben

// ---------- Einstellungen ----------
static const char *AP_NAME = "ClaudeCube-Setup";
static const char *AP_PASS = "claudecube";              // min. 8 Zeichen
static const char *TZ_INFO = "CET-1CEST,M3.5.0,M10.5.0/3"; // Europa/Berlin
static const char *USAGE_URL = "https://api.anthropic.com/api/oauth/usage";
static const uint32_t POLL_MS    = 120000;  // alle 2 Minuten abfragen
static const uint32_t RETRY_MS   = 30000;   // nach Netzwerkfehler
static const uint32_t BACKOFF_MS = 600000;  // nach 429 (zu viele Anfragen)
static const uint8_t  BRIGHT_LEVELS[] = {255, 160, 90, 40, 12};

// ---------- Farben ----------
#define C_BG      0x0841   // fast schwarz-blau
#define C_FRAME   0x4810
#define C_YELLOW  0xFEA0
#define C_CYAN    0x5EFF
#define C_PINK    0xFB39
#define C_WHITE   0xFFFF
#define C_GREY    0xAD55
#define C_DIM     0x2945
#define C_ORANGE  0xFC60
#define C_RED     0xF8A3

TFT_eSPI tft;
TFT_eSprite scene(&tft);   // Pixel-Art-Szene (8 Bit)
TFT_eSprite row(&tft);     // eine Zeile unten (16 Bit, flimmerfrei)
Preferences prefs;

String  token;
uint8_t brightIdx = 0;
uint8_t page = 0;
uint16_t touchThreshold = 0;
float touchBase = 0;

enum Status { ST_BOOT, ST_OK, ST_NET_ERR, ST_AUTH_ERR, ST_RATE, ST_NO_TOKEN, ST_PARSE };
Status status = ST_BOOT;
int lastHttp = 0;

struct Usage {
  bool   valid = false;
  float  session = 0, weekly = 0;
  time_t sessionReset = 0, weeklyReset = 0;
  bool   hasOpus = false;
  float  opus = 0;
  time_t fetchedAt = 0;
} usage;

uint32_t lastFetchMs = 0, nextIntervalMs = 0;
bool     fetchedOnce = false;
bool     useProbe = false;   // true = Rate-Limit-Header statt Usage-API

// =====================================================================
//  Hilfsfunktionen
// =====================================================================
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

// "2026-12-17T16:00:00.123456+00:00" -> Unix-Zeit (UTC)
static time_t parseIso(const char *s) {
  if (!s || strlen(s) < 19) return 0;
  int Y, M, D, h, m, sec;
  if (sscanf(s, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) < 6) return 0;
  int64_t t = daysFromCivil(Y, M, D) * 86400LL + h * 3600 + m * 60 + sec;
  const char *p = s + 19;
  while (*p && *p != '+' && *p != '-' && *p != 'Z') p++;
  if (*p == '+' || *p == '-') {
    int oh = 0, om = 0;
    sscanf(p + 1, "%d:%d", &oh, &om);
    int off = oh * 3600 + om * 60;
    t -= (*p == '+') ? off : -off;
  }
  return (time_t)t;
}

static bool timeValid() { return time(nullptr) > 1700000000; }

static String fmtRemaining(time_t target) {
  if (!target || !timeValid()) return "--";
  long r = (long)(target - time(nullptr));
  if (r <= 0) return "jetzt";
  long d = r / 86400, h = (r % 86400) / 3600, m = (r % 3600) / 60;
  if (d > 0) return String(d) + "d " + String(h) + "h";
  if (h > 0) return String(h) + "h " + String(m) + "m";
  if (m > 0) return String(m) + "m";
  return String(r) + "s";
}

static String fmtClock(time_t t, bool withDay) {
  if (!t) return "--";
  static const char *WD[] = {"So", "Mo", "Di", "Mi", "Do", "Fr", "Sa"};
  struct tm lt;
  localtime_r(&t, &lt);
  char buf[24];
  if (withDay) snprintf(buf, sizeof buf, "%s %02d.%02d. %02d:%02d", WD[lt.tm_wday], lt.tm_mday, lt.tm_mon + 1, lt.tm_hour, lt.tm_min);
  else         snprintf(buf, sizeof buf, "%02d:%02d", lt.tm_hour, lt.tm_min);
  return buf;
}

static void setBacklight() {
  ledcWrite(0, 255 - BRIGHT_LEVELS[brightIdx]);   // aktiv LOW -> invertieren
}

// =====================================================================
//  Zeichnen
// =====================================================================
static void drawHeader() {
  tft.fillRect(0, 0, 240, 27, C_BG);
  tft.setFreeFont(&FreeSansBold9pt7b);
  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(C_YELLOW);
  tft.drawString("Claude Usage", 6, 13);

  const char *tag = "used";
  uint16_t col = C_GREY;
  switch (status) {
    case ST_NET_ERR:  tag = "offline"; col = C_ORANGE; break;
    case ST_AUTH_ERR: tag = "token?";  col = C_RED;    break;
    case ST_RATE:     tag = "pause";   col = C_ORANGE; break;
    case ST_NO_TOKEN: tag = "setup";   col = C_RED;    break;
    case ST_PARSE:    tag = "fehler";  col = C_RED;    break;
    default: break;
  }
  tft.setTextFont(2);
  tft.setTextDatum(MR_DATUM);
  tft.setTextColor(col, C_BG);
  tft.drawString(tag, 234, 13);
  tft.drawFastHLine(0, 27, 240, C_FRAME);
  tft.drawFastHLine(0, 130, 240, C_FRAME);
}

// ---- Pixel-Art-Szene: Programmiererin am Schreibtisch bei Nacht ----
static const int P = 3;  // Pixelgroesse
static inline void px(int x, int y, int w, int h, uint16_t c) { scene.fillRect(x * P, y * P, w * P, h * P, c); }

static void drawScene(uint32_t frame) {
  // Wand
  px(0, 0, 80, 24, 0x2109);
  px(0, 0, 80, 3, 0x18C7);
  // Fenster mit Mond und Sternen
  px(56, 2, 18, 13, 0x52B1);
  px(57, 3, 16, 11, 0x0866);
  px(64, 3, 1, 11, 0x52B1);
  px(57, 8, 16, 1, 0x52B1);
  px(69, 4, 2, 2, 0xFF9A);
  const uint8_t stars[][2] = {{59, 4}, {62, 6}, {58, 11}, {67, 10}, {71, 12}, {61, 12}, {66, 5}};
  for (int i = 0; i < 7; i++)
    if (((frame / 4) + i * 3) % 7 != 0) px(stars[i][0], stars[i][1], 1, 1, 0xCE7F);
  // Buecherregal
  px(2, 3, 13, 20, 0x49E5);
  px(3, 4, 11, 18, 0x18A3);
  const uint16_t bookCol[] = {0xD2A6, 0x4D7F, 0xFE60, 0x6E6D, 0xC21F, 0xFB2C};
  for (int s = 0; s < 3; s++) {
    int base = 9 + s * 6;
    px(3, base, 11, 1, 0x49E5);
    for (int b = 0; b < 9; b++) {
      int hgt = 3 + ((b * 7 + s * 3) % 3);
      if ((b + s) % 5 == 4) continue;
      px(4 + b, base - hgt, 1, hgt, bookCol[(b + s * 2) % 6]);
    }
  }
  // Lampe mit warmem Schein
  for (int gy = 14; gy < 24; gy++)
    for (int gx = 48; gx < 58; gx++)
      if (((gx + gy) & 1) == 0 && abs(gx - 53) + (gy - 14) / 2 < 6) px(gx, gy, 1, 1, 0x3A0A);
  px(51, 12, 5, 2, C_YELLOW);
  px(53, 14, 1, 9, 0x7BCF);
  px(52, 23, 3, 1, 0x7BCF);
  // Schreibtisch
  px(0, 24, 80, 2, 0x6A24);
  px(0, 26, 80, 8, 0x1882);
  px(3, 26, 2, 8, 0x40E3);
  px(75, 26, 2, 8, 0x40E3);
  // Stuhl
  px(17, 13, 3, 13, 0x3150);
  px(17, 26, 13, 2, 0x3150);
  px(22, 28, 2, 6, 0x2108);
  // Person (Seitenansicht, schaut zum Monitor)
  px(22, 7, 6, 3, 0x39C2);    // Haare
  px(21, 9, 4, 5, 0x39C2);
  px(25, 10, 3, 3, 0xF60F);   // Gesicht
  px(27, 11, 1, 1, 0x2104);   // Auge
  px(21, 14, 8, 9, 0x6A59);   // Hoodie
  px(21, 23, 11, 3, 0x2B4D);  // Beine
  bool typing = (frame / 2) % 2;
  px(28, 18, 5, 2, 0x5A38);   // Arm
  px(33, typing ? 21 : 22, 2, 1, 0xF60F);  // Hand tippt
  // Monitor
  px(32, 8, 18, 14, 0x18E5);
  px(33, 9, 16, 12, 0x0A0C);
  px(40, 22, 2, 1, 0x4A69);
  px(37, 23, 8, 1, 0x4A69);
  px(34, 23, 12, 1, 0x8C71);  // Tastatur
  // Code, der Zeile fuer Zeile getippt wird
  const uint8_t lineLen[] = {10, 7, 12, 5, 9};
  const uint8_t indent[]  = {0, 2, 2, 4, 0};
  const uint16_t lineCol[] = {0x7EBF, 0xFE8C, 0x9F53, 0xFC76, 0x7EBF};
  int total = 0;
  for (int i = 0; i < 5; i++) total += lineLen[i];
  int typed = (frame % (total + 20));
  for (int i = 0; i < 5 && typed > 0; i++) {
    int n = min((int)lineLen[i], typed);
    px(34 + indent[i], 10 + i * 2, n, 1, lineCol[i]);
    if (n < lineLen[i] && (frame % 4) < 2) px(34 + indent[i] + n, 10 + i * 2, 1, 1, C_WHITE);
    typed -= lineLen[i];
  }
  // Tasse mit Dampf
  px(57, 21, 3, 3, 0xE73C);
  px(60, 22, 1, 1, 0xE73C);
  for (int i = 0; i < 4; i++) {
    int off = ((frame / 3 + i) % 3) - 1;
    px(58 + off, 20 - i - 1, 1, 1, 0x8C92);
  }
  scene.pushSprite(0, 28);
}

static uint16_t barColor(float v, uint16_t base) {
  if (v >= 90) return C_RED;
  if (v >= 75) return C_ORANGE;
  return base;
}

static void drawBar(int y, float v, uint16_t col) {
  int segs = 58;
  int filled = (int)(constrain(v, 0.0f, 100.0f) / 100.0f * segs + 0.5f);
  for (int i = 0; i < segs; i++)
    row.fillRect(6 + i * 4, y, 3, 4, i < filled ? col : C_DIM);
}

static void drawUsageRow(int y, const char *label, uint16_t labelCol, float v) {
  row.fillSprite(C_BG);
  row.setFreeFont(&FreeSansBold12pt7b);
  row.setTextDatum(ML_DATUM);
  row.setTextColor(labelCol);
  row.drawString(label, 6, 13);
  row.setTextDatum(MR_DATUM);
  row.setTextColor(C_WHITE);
  String pct = "--%";
  if (usage.valid) pct = String((int)(v + 0.5f)) + "%";
  row.drawString(pct, 234, 13);
  drawBar(28, v, barColor(v, labelCol));
  row.pushSprite(0, y);
}

static void drawResetRow() {
  row.fillSprite(C_BG);
  row.setFreeFont(&FreeSans9pt7b);
  row.setTextDatum(ML_DATUM);
  row.setTextColor(C_GREY);
  row.drawString("Reset", 6, 18);
  row.setFreeFont(&FreeSansBold12pt7b);
  row.setTextDatum(MR_DATUM);
  if (status == ST_AUTH_ERR || status == ST_NO_TOKEN) {
    row.setTextColor(C_RED);
    row.drawString("Token?", 234, 18);
  } else {
    row.setTextColor(C_YELLOW);
    row.drawString(fmtRemaining(usage.sessionReset), 234, 18);
  }
  row.pushSprite(0, 203);
}

static void drawDetails(bool clear) {
  if (clear) tft.fillRect(0, 131, 240, 109, C_BG);
  tft.setTextFont(2);
  tft.setTextDatum(TL_DATUM);
  int y = 135;
  auto line = [&](const char *k, const String &v, uint16_t col) {
    tft.setTextPadding(0);
    tft.setTextColor(C_GREY, C_BG);
    tft.drawString(k, 6, y);
    tft.setTextColor(col, C_BG);
    tft.setTextDatum(TR_DATUM);
    tft.setTextPadding(130);          // alten Text ueberschreiben, ohne Flackern
    tft.drawString(v, 234, y);
    tft.setTextPadding(0);
    tft.setTextDatum(TL_DATUM);
    y += 17;
  };
  line("Session-Reset", fmtClock(usage.sessionReset, false), C_CYAN);
  line("Wochen-Reset", fmtClock(usage.weeklyReset, true), C_PINK);
  if (usage.hasOpus) line("Opus (Woche)", String((int)(usage.opus + 0.5f)) + "%", C_WHITE);
  String st;
  switch (status) {
    case ST_OK: {
      long age = (long)(time(nullptr) - usage.fetchedAt);
      st = age < 60 ? "aktuell (vor " + String(age) + " s)" : "vor " + String(age / 60) + " min";
      break;
    }
    case ST_NET_ERR:  st = "Netzfehler " + String(lastHttp); break;
    case ST_AUTH_ERR: st = "Token ungueltig (" + String(lastHttp) + ")"; break;
    case ST_RATE:     st = "zu viele Anfragen"; break;
    case ST_NO_TOKEN: st = "kein Token"; break;
    case ST_PARSE:    st = "Antwort unlesbar"; break;
    default:          st = "startet..."; break;
  }
  line("Status", st, status == ST_OK ? C_WHITE : C_ORANGE);
  line("Quelle", useProbe ? "Rate-Limit-Header" : "Usage-API", C_GREY);
  line("IP", WiFi.isConnected() ? WiFi.localIP().toString() : String("kein WLAN"), C_GREY);
}

static void drawLower() {
  static int8_t lastPage = -1;
  static bool lastOpus = false;
  if (page == 0) {
    drawUsageRow(132, "Session", C_CYAN, usage.session);
    drawUsageRow(168, "Weekly", C_PINK, usage.weekly);
    drawResetRow();
  } else {
    drawDetails(lastPage != page || lastOpus != usage.hasOpus);
  }
  lastPage = page;
  lastOpus = usage.hasOpus;
}

static void drawMessage(const char *title, const String &l1, const String &l2 = "", const String &l3 = "") {
  tft.fillScreen(C_BG);
  tft.setFreeFont(&FreeSansBold9pt7b);
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(C_YELLOW);
  tft.drawString(title, 120, 50);
  tft.setTextFont(2);
  tft.setTextColor(C_WHITE, C_BG);
  tft.drawString(l1, 120, 100);
  tft.setTextColor(C_CYAN, C_BG);
  tft.drawString(l2, 120, 125);
  tft.setTextColor(C_GREY, C_BG);
  tft.drawString(l3, 120, 150);
}

// =====================================================================
//  Setup-Portal (WLAN + Token)
// =====================================================================
static void onPortalStart(WiFiManager *) {
  drawMessage("Einrichtung", String("WLAN: ") + AP_NAME, String("Passwort: ") + AP_PASS, "dann 192.168.4.1 oeffnen");
}

static bool runWifiManager(bool forcePortal) {
  WiFiManager wm;
  WiFiManagerParameter tokenParam("token", "Claude-Token (aus 'claude setup-token', leer = behalten)", "", 260);
  wm.addParameter(&tokenParam);
  wm.setAPCallback(onPortalStart);
  wm.setConnectTimeout(20);
  wm.setTitle("Claude Cube");
  if (forcePortal) wm.setConfigPortalTimeout(0);
  else             wm.setConfigPortalTimeout(300);
  bool ok = forcePortal ? wm.startConfigPortal(AP_NAME, AP_PASS)
                        : wm.autoConnect(AP_NAME, AP_PASS);
  String t = String(tokenParam.getValue());
  t.trim();
  if (t.length() > 20) {
    token = t;
    prefs.putString("token", token);
  }
  return ok;
}

// =====================================================================
//  Abruf der Nutzungsdaten
//  Weg 1: /api/oauth/usage (liefert alles, kostet nichts)
//  Weg 2 (Fallback, falls der Token dafuer nicht freigegeben ist):
//         Mini-Anfrage an /v1/messages (1 Ausgabe-Token mit Haiku) und
//         die Rate-Limit-Header der Antwort auslesen.
// =====================================================================
static float headerPercent(const String &v) {
  if (v.isEmpty()) return 0;
  float f = v.toFloat();
  return f <= 1.0f ? f * 100.0f : f;   // Header liefert 0..1
}

static time_t headerTime(const String &v) {
  if (v.isEmpty()) return 0;
  if (v.indexOf('-') > 0) return parseIso(v.c_str());
  return (time_t)atoll(v.c_str());
}

static void fetchViaProbe() {
  WiFiClientSecure client;
  client.setCACert(ROOT_CAS);
  client.setTimeout(20);
  HTTPClient http;
  http.setTimeout(20000);
  if (!http.begin(client, "https://api.anthropic.com/v1/messages")) { status = ST_NET_ERR; lastHttp = -1; return; }
  const char *keys[] = {
    "anthropic-ratelimit-unified-5h-utilization", "anthropic-ratelimit-unified-5h-reset",
    "anthropic-ratelimit-unified-7d-utilization", "anthropic-ratelimit-unified-7d-reset"};
  http.collectHeaders(keys, 4);
  http.addHeader("Authorization", "Bearer " + token);
  http.addHeader("anthropic-beta", "oauth-2025-04-20");
  http.addHeader("anthropic-version", "2023-06-01");
  http.addHeader("Content-Type", "application/json");
  http.setUserAgent("claude-cube/1.0");
  int code = http.POST("{\"model\":\"claude-haiku-4-5\",\"max_tokens\":1,"
                       "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}");
  lastHttp = code;
  String s5 = http.header(keys[0]), w7 = http.header(keys[2]);
  if ((code == 200 || code == 429) && (s5.length() || w7.length())) {
    usage.session      = headerPercent(s5);
    usage.sessionReset = headerTime(http.header(keys[1]));
    usage.weekly       = headerPercent(w7);
    usage.weeklyReset  = headerTime(http.header(keys[3]));
    usage.hasOpus      = false;
    usage.fetchedAt    = time(nullptr);
    usage.valid        = true;
    status = ST_OK;
  } else if (code == 401 || code == 403) {
    status = ST_AUTH_ERR;
  } else if (code == 429) {
    status = ST_RATE;
  } else {
    status = code > 0 ? ST_PARSE : ST_NET_ERR;
  }
  http.end();
  Serial.printf("[probe] HTTP %d  session=%.0f%% weekly=%.0f%%\n", code, usage.session, usage.weekly);
}

static void fetchUsage() {
  if (token.isEmpty()) { status = ST_NO_TOKEN; return; }
  if (!timeValid())    { status = ST_NET_ERR; lastHttp = -100; return; }
  if (useProbe)        { fetchViaProbe(); return; }

  WiFiClientSecure client;
  client.setCACert(ROOT_CAS);
  client.setTimeout(15);
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(client, USAGE_URL)) { status = ST_NET_ERR; lastHttp = -1; return; }
  http.addHeader("Authorization", "Bearer " + token);
  http.addHeader("anthropic-beta", "oauth-2025-04-20");
  http.addHeader("Accept", "application/json");
  http.setUserAgent("claude-cube/1.0");

  int code = http.GET();
  lastHttp = code;
  if (code == 200) {
    String body = http.getString();
    JsonDocument doc;
    if (deserializeJson(doc, body)) {
      status = ST_PARSE;
    } else {
      JsonObject fh = doc["five_hour"], sd = doc["seven_day"], op = doc["seven_day_opus"];
      usage.session      = fh["utilization"] | 0.0f;
      usage.sessionReset = parseIso(fh["resets_at"].as<const char *>());
      usage.weekly       = sd["utilization"] | 0.0f;
      usage.weeklyReset  = parseIso(sd["resets_at"].as<const char *>());
      usage.hasOpus      = !op.isNull() && !op["utilization"].isNull();
      usage.opus         = op["utilization"] | 0.0f;
      usage.fetchedAt    = time(nullptr);
      usage.valid        = true;
      status = ST_OK;
    }
  } else if (code == 401 || code == 403) {
    // Token darf das Usage-Endpoint nicht -> auf Mini-Anfrage umschalten
    http.end();
    Serial.printf("[usage] HTTP %d -> wechsle auf Header-Abfrage\n", code);
    useProbe = true;
    fetchViaProbe();
    return;
  } else if (code == 429) {
    // Usage-API blockiert (bekanntes Problem) -> dauerhaft auf Header-Abfrage wechseln
    http.end();
    Serial.println("[usage] HTTP 429 -> wechsle auf Header-Abfrage");
    useProbe = true;
    fetchViaProbe();
    return;
  } else {
    status = ST_NET_ERR;
  }
  http.end();
  Serial.printf("[usage] HTTP %d  session=%.0f%% weekly=%.0f%%  heap=%u\n",
                code, usage.session, usage.weekly, ESP.getFreeHeap());
}

// =====================================================================
//  Touch-Taste
// =====================================================================
static void calibrateTouch() {
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) { sum += touchRead(TOUCH_PIN); delay(10); }
  uint16_t base = sum / 16;
  //touchThreshold = base * 2 / 3;
  touchBase = base;
  touchThreshold = base * 88 / 100;   // 97 -> 85
  Serial.printf("[touch] Basis %u, Schwelle %u\n", base, touchThreshold);
}

static void handleTouch() {
  static uint32_t lastRead = 0, tStart = 0;
  static bool down = false, portalHint = false;
  if (millis() - lastRead < 30) return;
  lastRead = millis();

  //bool now = touchRead(TOUCH_PIN) < touchThreshold;
  uint16_t raw = touchRead(TOUCH_PIN);
  // Hysterese: druecken unter 88 %, loslassen erst ueber 93 % des Ruhewerts
  bool now = down ? raw < touchBase * 0.93f : raw < touchThreshold;
  // Ruhewert langsam nachfuehren, solange nicht beruehrt wird
  if (!now && !down) {
    touchBase = touchBase * 0.99f + raw * 0.01f;
    touchThreshold = (uint16_t)(touchBase * 0.88f);
  }
  if (now && !down) { down = true; tStart = millis(); portalHint = false; }
  else if (now && down) {
    if (!portalHint && millis() - tStart > 6000) {
      portalHint = true;
      drawMessage("Setup", "Loslassen fuer", "WLAN- & Token-Einrichtung");
    }
  } else if (!now && down) {
    down = false;
    uint32_t d = millis() - tStart;
    if (portalHint) {
      runWifiManager(true);
      ESP.restart();
    } else if (d >= 800) {
      brightIdx = (brightIdx + 1) % sizeof(BRIGHT_LEVELS);
      prefs.putUChar("bri", brightIdx);
      setBacklight();
    } else if (d >= 40) {
      page ^= 1;
      drawLower();
    }
  }
}

// =====================================================================
//  setup / loop
// =====================================================================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_LCD_PWR, OUTPUT);
  digitalWrite(PIN_LCD_PWR, LOW);   // Display einschalten
  delay(50);

  ledcSetup(0, 5000, 8);
  ledcAttachPin(PIN_BL, 0);
  prefs.begin("cube", false);
  brightIdx = prefs.getUChar("bri", 0) % sizeof(BRIGHT_LEVELS);
  token = prefs.getString("token", "");

  tft.init();
  tft.setRotation(0);
  tft.setSwapBytes(true);
  tft.fillScreen(C_BG);
  setBacklight();

  scene.setColorDepth(8);
  scene.createSprite(240, 102);
  row.setColorDepth(16);
  row.createSprite(240, 36);

  calibrateTouch();
  drawMessage("Claude Cube", "Verbinde mit WLAN...");

  WiFi.mode(WIFI_STA);
  bool ok = runWifiManager(token.isEmpty());
  if (!ok || token.isEmpty()) {
    drawMessage("Claude Cube", "Kein WLAN / Token", "Neustart...");
    delay(3000);
    ESP.restart();
  }
  WiFi.setAutoReconnect(true);

  drawMessage("Claude Cube", "Hole Uhrzeit...");
  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 40 && !timeValid(); i++) delay(250);

  tft.fillScreen(C_BG);
  drawHeader();
  drawScene(0);
  drawLower();
}

void loop() {
  static uint32_t frame = 0, lastAnim = 0, lastLower = 0;
  static Status shownStatus = ST_BOOT;
  handleTouch();

  uint32_t now = millis();
  if (WiFi.isConnected() && (!fetchedOnce || now - lastFetchMs >= nextIntervalMs)) {
    fetchUsage();
    fetchedOnce = true;
    lastFetchMs = millis();
    nextIntervalMs = status == ST_OK ? (useProbe ? 300000UL : POLL_MS) : status == ST_RATE ? BACKOFF_MS
                   : status == ST_AUTH_ERR ? BACKOFF_MS : RETRY_MS;
    drawLower();
  } else if (!WiFi.isConnected() && status != ST_NET_ERR) {
    status = ST_NET_ERR;
    lastHttp = -2;
  }

  if (status != shownStatus) { shownStatus = status; drawHeader(); drawLower(); }

  if (now - lastAnim >= 140) { lastAnim = now; drawScene(++frame); }
  if (now - lastLower >= 1000) { lastLower = now; drawLower(); }
}
