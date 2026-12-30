// =====================================================================
//  Claude-Usage-Wuerfel  -  Firmware fuer den NMMiner NM-TV-154
//  Zeigt Session- (5 h) und Wochen-Nutzung deines Claude-Abos an.
//
//  Datenquelle: GET https://api.anthropic.com/api/oauth/usage
//  (inoffiziell, dasselbe Endpoint wie Claude Code /usage - kann sich aendern)
//
//  Optional: Codex-Nutzung im Wechsel mit Claude. Der Wuerfel meldet sich dafuer
//  selbst an (Code auf dem Display) und fragt chatgpt.com direkt.
//
//  Einrichten: Setup-Portal, Webseite des Wuerfels im Heimnetz oder src/config.h
//
//  Bedienung (Touch-Taste oben auf dem Wuerfel):
//    kurz tippen          -> Seite wechseln (Uebersicht / Details)
//    ~1 s halten          -> Helligkeit durchschalten
//    > 6 s halten         -> Setup-Portal (WLAN, Token, Codex)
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
#include <WebServer.h>
#include <ESPmDNS.h>
#include <mbedtls/base64.h>
#include "roots.h"
#include "fonts/PlexMono12.h"
#include "fonts/PlexMono14.h"
#include "fonts/PlexMonoBold16.h"
#include "fonts/PlexMonoBold20.h"

// Eigene Vorgaben (freiwillig): src/config.example.h nach src/config.h kopieren
#if __has_include("config.h")
#include "config.h"
#endif
#ifndef CFG_WIFI_SSID
#define CFG_WIFI_SSID ""
#endif
#ifndef CFG_WIFI_PASS
#define CFG_WIFI_PASS ""
#endif
#ifndef CFG_CLAUDE_TOKEN
#define CFG_CLAUDE_TOKEN ""
#endif
#ifndef CFG_CODEX
#define CFG_CODEX 0
#endif
#ifndef CFG_WEB_PIN
#define CFG_WEB_PIN ""
#endif
#ifndef CFG_VIEW_S
#define CFG_VIEW_S 8
#endif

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
static const char *HOST_NAME = "claude-cube";           // http://claude-cube.local
static const uint32_t CODEX_POLL_MS = 300000;           // Codex alle 5 Minuten
// Anmeldung und Abfrage wie im offenen Codex-CLI (github.com/openai/codex)
static const char *CODEX_USAGE_URL = "https://chatgpt.com/backend-api/wham/usage";
static const char *CODEX_AUTH_URL  = "https://auth.openai.com";
static const char *CODEX_CLIENT_ID = "app_EMoamEEZ73f0CkXaXp7hrann";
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
#define C_GREEN   0x5F2D
#define C_MUTED   0x4208   // leere Balkenzellen

TFT_eSPI tft;
TFT_eSprite scene(&tft);   // Pixel-Art-Szene (8 Bit)
TFT_eSprite row(&tft);     // eine Zeile unten (16 Bit, flimmerfrei)
Preferences prefs;

String  token;
bool    codexOn = false;     // Codex anzeigen?
String  cxRefresh, cxAccess, cxAccount;   // eigene Codex-Anmeldung des Wuerfels
time_t  cxExpires = 0;
String  webPin;              // Passwort der Webseite, steht auf der Detailseite
uint8_t viewSec = 8;         // Wechsel zwischen Claude und Codex
uint8_t brightIdx = 0;
uint8_t page = 0;
uint16_t touchThreshold = 0;
float touchBase = 0;

enum Status { ST_BOOT, ST_OK, ST_NET_ERR, ST_AUTH_ERR, ST_RATE, ST_NO_TOKEN, ST_PARSE, ST_LOGIN };
Status status = ST_BOOT;
int lastHttp = 0;

struct Usage {
  bool   valid = false;
  float  session = 0, weekly = 0;   // < 0: kein Wert (Abo ohne dieses Limit)
  time_t sessionReset = 0, weeklyReset = 0;
  bool   hasOpus = false;
  float  opus = 0;
  time_t fetchedAt = 0;
} usage, codexUsage;   // usage = Claude

uint32_t lastFetchMs = 0, nextIntervalMs = 0;
bool     fetchedOnce = false;
bool     useProbe = false;   // true = Rate-Limit-Header statt Usage-API

Status   codexStatus = ST_BOOT;
int      codexHttp = 0;
bool     showCodex = false;          // was gerade angezeigt wird
uint32_t lastCodexMs = 0, codexIntervalMs = 0;
bool     codexOnce = false;

// Laufende Codex-Anmeldung (Geraete-Code)
String   loginCode, loginId;         // loginCode leer = keine Anmeldung offen
uint32_t loginStart = 0, loginPoll = 0, loginEveryMs = 5000, loginRetryMs = 0;
uint8_t  loginTries = 0;             // nach 2 unbenutzten Codes (halbe Stunde) ist Schluss
static const uint32_t LOGIN_MS = 14UL * 60000UL;   // Codes gelten 15 Minuten

// Alles, was die Anzeige ueber den gerade sichtbaren Dienst wissen muss
struct View {
  const char  *name;
  const Usage &u;
  Status       st;
  int          http;
  uint16_t     colSession, colWeekly;
};
static View view() {
  if (showCodex) return {"codex", codexUsage, codexStatus, codexHttp, C_GREEN, C_CYAN};
  return {"claude", usage, status, lastHttp, C_CYAN, C_PINK};
}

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
// Smooth Font (IBM Plex Mono) laden. TFT_eSPI schaetzt die Breite des Leerzeichens nur,
// bei einer Monospace-Schrift muss sie genau einer Zeichenbreite entsprechen.
static void useFont(TFT_eSPI &d, const uint8_t *f) {
  if (d.fontLoaded && d.gFont.gArray == f) return;
  d.loadFont(f);
  d.gFont.spaceWidth = d.textWidth("0");
}

static int cursorX = 0;   // Position des blinkenden Cursors hinter dem Prompt

static String statusTag(uint16_t &col) {
  const View v = view();
  switch (v.st) {
    case ST_OK:       col = C_GREEN;  return "[ok]";
    case ST_NET_ERR:  col = C_ORANGE; return "[offline]";
    case ST_AUTH_ERR: col = C_RED;    return "[" + String(v.http) + "]";
    case ST_RATE:     col = C_ORANGE; return "[429]";
    case ST_NO_TOKEN: col = C_RED;    return "[setup]";
    case ST_PARSE:    col = C_RED;    return (v.http > 0 && v.http != 200) ? "[" + String(v.http) + "]" : String("[err]");
    case ST_LOGIN:    col = C_ORANGE; return "[login]";
    default:          col = C_GREY;   return "[...]";
  }
}

static void drawHeader() {
  tft.fillRect(0, 0, 240, 27, C_BG);
  useFont(tft, PlexMono14);
  int cw = tft.textWidth("0");
  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(C_GREEN, C_BG);
  tft.drawString(">", 6, 13);
  tft.setTextColor(C_YELLOW, C_BG);
  String cmd = String(view().name) + " --usage";
  tft.drawString(cmd, 6 + 2 * cw, 13);
  cursorX = 6 + (3 + cmd.length()) * cw;

  uint16_t col;
  String tag = statusTag(col);
  useFont(tft, PlexMono12);
  tft.setTextDatum(MR_DATUM);
  tft.setTextColor(col, C_BG);
  tft.drawString(tag, 234, 13);
  tft.drawFastHLine(0, 27, 240, C_FRAME);
  tft.drawFastHLine(0, 130, 240, C_FRAME);
}

static void drawCursor(bool on) {
  if (cursorX) tft.fillRect(cursorX, 6, 7, 14, on ? C_YELLOW : C_BG);
}

// ---- Pixel-Art-Szene: Programmiererin am Schreibtisch bei Nacht ----
static const int P = 3;  // Pixelgroesse
static inline void px(int x, int y, int w, int h, uint16_t c) { scene.fillRect(x * P, y * P, w * P, h * P, c); }

// ---- Katze: kommt nach jeder neuen Abfrage vorbei ----
enum CatState : uint8_t { CAT_OFF, CAT_IN, CAT_LIE, CAT_OUT };
static CatState catState = CAT_OFF;
static int      catX = 0;                 // linke Kante in Szene-Pixeln
static uint32_t catLieSince = 0;
static const int      CAT_START  = -12;   // ausserhalb links
static const int      CAT_SPOT   = 35;    // Liegeplatz vor dem Monitor
static const uint32_t CAT_PET_MS = 10000; // so lange wird gestreichelt
static const uint16_t CAT_FUR = 0xEC66, CAT_STRIPE = 0xAAC3, CAT_LIGHT = 0xFEF6, CAT_EYE = 0x2104;

static void startCat() {
  if (catState != CAT_OFF) return;
  catState = CAT_IN;
  catX = CAT_START;
}

// ein Schritt pro Animations-Frame (140 ms)
static void updateCat() {
  switch (catState) {
    case CAT_IN:  if (++catX >= CAT_SPOT) { catState = CAT_LIE; catLieSince = millis(); } break;
    case CAT_LIE: if (millis() - catLieSince >= CAT_PET_MS) catState = CAT_OUT; break;
    case CAT_OUT: if (--catX <= CAT_START) catState = CAT_OFF; break;
    default: break;
  }
}

static void drawCat(uint32_t frame) {
  if (catState == CAT_OFF) return;
  bool right = catState != CAT_OUT;       // Blickrichtung
  // Pixel relativ zur Katze (dx 0..10, Blick nach rechts), bei Bedarf gespiegelt
  auto c = [&](int dx, int y, int w, int h, uint16_t col) {
    int x = right ? catX + dx : catX + 11 - dx - w;
    px(x, y, w, h, col);
  };
  if (catState == CAT_LIE) {
    bool swish = (frame / 3) % 2;
    c(1, 23, 2, 1, CAT_FUR);                     // Schwanz um den Koerper
    c(0, swish ? 22 : 23, 1, 1, CAT_STRIPE);     // Schwanzspitze wippt
    c(3, 20, 6, 1, CAT_FUR);                     // Ruecken
    c(2, 21, 8, 3, CAT_FUR);                     // Koerper
    c(4, 20, 1, 1, CAT_STRIPE);
    c(6, 20, 1, 1, CAT_STRIPE);
    c(5, 22, 1, 1, CAT_STRIPE);
    c(8, 19, 3, 3, CAT_FUR);                     // Kopf
    c(8, 18, 1, 1, CAT_FUR);                     // Ohren
    c(10, 18, 1, 1, CAT_FUR);
    c(9, 20, 1, 1, CAT_STRIPE);                  // Auge zu (zufrieden)
    c(10, 21, 1, 1, CAT_LIGHT);                  // Schnauze
    c(9, 23, 2, 1, CAT_LIGHT);                   // Vorderpfoten
    // Herzchen steigen auf
    uint32_t t = frame % 16;
    if (t < 8) {
      int hx = catX + 12, hy = 17 - t / 2;
      px(hx, hy, 1, 1, C_PINK);
      px(hx + 2, hy, 1, 1, C_PINK);
      px(hx, hy + 1, 3, 1, C_PINK);
      px(hx + 1, hy + 2, 1, 1, C_PINK);
    }
  } else {
    bool step = frame % 2;
    c(1, 18, 1, 2, CAT_FUR);                     // Schwanz hoch
    c(step ? 0 : 2, 17, 1, 1, CAT_STRIPE);       // Spitze wackelt
    c(2, 20, 7, 2, CAT_FUR);                     // Koerper
    c(3, 21, 5, 1, CAT_LIGHT);                   // Bauch
    c(4, 20, 1, 1, CAT_STRIPE);
    c(6, 20, 1, 1, CAT_STRIPE);
    c(8, 19, 3, 2, CAT_FUR);                     // Kopf
    c(8, 18, 1, 1, CAT_FUR);                     // Ohren
    c(10, 18, 1, 1, CAT_FUR);
    c(9, 19, 1, 1, CAT_EYE);                     // Auge
    c(10, 20, 1, 1, CAT_LIGHT);                  // Schnauze
    if (step) { c(3, 22, 1, 2, CAT_FUR); c(7, 22, 1, 2, CAT_FUR); }   // Beine
    else      { c(4, 22, 1, 2, CAT_FUR); c(6, 22, 1, 2, CAT_FUR); }
  }
}

// Die Wand ist schwarz. Licht gibt es nur vom Monitor (kuehl) und von der Tischlampe (warm).
// Der 8-Bit-Sprite kennt keine feinen Dunkeltoene, daher ein geordnetes Dithering (Bayer 4x4):
// je naeher an der Lichtquelle, desto mehr Pixel tragen die Lichtfarbe.
static void drawWall() {
  static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  struct Light { int x, y, r; uint16_t col; };
  static const Light LIGHTS[] = {
    {123, 45, 46, 0x2109},   // Monitor-Mitte, kuehles Blaugrau
    {160, 51, 36, 0x4920},   // unter dem Lampenschirm, warmes Braun-Orange
  };
  scene.fillRect(0, 0, 240, 24 * P, TFT_BLACK);
  for (const Light &l : LIGHTS) {
    int r2 = l.r * l.r;
    for (int y = max(0, l.y - l.r); y < min(24 * P, l.y + l.r); y++)
      for (int x = max(0, l.x - l.r); x < min(240, l.x + l.r); x++) {
        int d2 = (x - l.x) * (x - l.x) + (y - l.y) * (y - l.y);
        if (d2 >= r2) continue;
        int level = 16 - d2 * 16 / r2;          // 16 in der Mitte, 0 am Rand
        if (level > BAYER[y & 3][x & 3]) scene.drawPixel(x, y, l.col);
      }
  }
}

static void drawScene(uint32_t frame) {
  // Wand (dunkel, nur vom Monitor und der Lampe beleuchtet)
  drawWall();
  // Fenster- und Regalfarben dunkel: im Raum gibt es nur Monitor- und Lampenlicht
  const uint16_t WIN_FRAME = 0x2109, SHELF = 0x2120;
  // Fenster mit Mond und Sternen
  px(56, 2, 18, 13, WIN_FRAME);
  px(57, 3, 16, 11, 0x0866);
  px(64, 3, 1, 11, WIN_FRAME);
  px(57, 8, 16, 1, WIN_FRAME);
  px(69, 4, 2, 2, 0xFF9A);
  const uint8_t stars[][2] = {{59, 4}, {62, 6}, {58, 11}, {67, 10}, {71, 12}, {61, 12}, {66, 5}};
  for (int i = 0; i < 7; i++)
    if (((frame / 4) + i * 3) % 7 != 0) px(stars[i][0], stars[i][1], 1, 1, 0xCE7F);
  // Buecherregal
  px(2, 3, 13, 20, SHELF);
  px(3, 4, 11, 18, TFT_BLACK);
  // Buecher nur schwach sichtbar: Rot, Blau, Ocker, Gruen, Lila, Petrol
  const uint16_t bookCol[] = {0x4000, 0x0008, 0x4240, 0x0240, 0x4008, 0x0128};
  for (int s = 0; s < 3; s++) {
    int base = 9 + s * 6;
    px(3, base, 11, 1, SHELF);
    for (int b = 0; b < 9; b++) {
      int hgt = 3 + ((b * 7 + s * 3) % 3);
      if ((b + s) % 5 == 4) continue;
      px(4 + b, base - hgt, 1, hgt, bookCol[(b + s * 2) % 6]);
    }
  }
  // Lampe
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
  // beim Streicheln der Katze wird nicht weitergetippt
  static uint32_t typeTick = 0;
  if (catState != CAT_LIE) typeTick++;
  int typed = (typeTick % (total + 20));
  for (int i = 0; i < 5 && typed > 0; i++) {
    int n = min((int)lineLen[i], typed);
    px(34 + indent[i], 10 + i * 2, n, 1, lineCol[i]);
    if (n < lineLen[i] && (frame % 4) < 2) px(34 + indent[i] + n, 10 + i * 2, 1, 1, C_WHITE);
    typed -= lineLen[i];
  }
  // Katze (vor dem Monitor, hinter der Person)
  drawCat(frame);
  // Person (Seitenansicht, schaut zum Monitor)
  px(22, 7, 6, 3, 0x39C2);    // Haare
  px(21, 9, 4, 5, 0x39C2);
  px(25, 10, 3, 3, 0xF60F);   // Gesicht
  px(27, 11, 1, 1, 0x2104);   // Auge
  px(21, 14, 8, 9, 0x6A59);   // Hoodie
  px(21, 23, 11, 3, 0x2B4D);  // Beine
  if (catState == CAT_LIE) {
    // streicheln: Hand faehrt ueber den Ruecken hin und her
    int ph = frame % 10;
    int hx = catX + 2 + (ph < 5 ? ph : 9 - ph);
    px(28, 18, 4, 2, 0x5A38);            // Oberarm
    px(32, 19, hx - 32, 1, 0x5A38);      // Unterarm
    px(hx, 19, 2, 1, 0xF60F);            // Hand
  } else {
    bool typing = (frame / 2) % 2;
    px(28, 18, 5, 2, 0x5A38);   // Arm
    px(33, typing ? 21 : 22, 2, 1, 0xF60F);  // Hand tippt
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

// Balken als Text:  [#########-----]  67%
static const int BAR_CELLS = 14;

// v < 0: kein Wert vorhanden
static void drawUsageRow(int y, const char *label, uint16_t labelCol, float v) {
  row.fillSprite(C_BG);
  useFont(row, PlexMono14);
  row.setTextDatum(ML_DATUM);
  row.setTextColor(labelCol, C_BG);
  row.drawString(label, 6, 8);

  useFont(row, PlexMonoBold16);
  int cw = row.textWidth("0");
  int filled = v >= 0 ? (int)(constrain(v, 0.0f, 100.0f) / 100.0f * BAR_CELLS + 0.5f) : 0;
  String on, off;
  for (int i = 0; i < BAR_CELLS; i++) {
    if (i < filled) on += '#';
    else            off += '-';
  }
  int x = 6;
  row.setTextColor(C_GREY, C_BG);
  row.drawString("[", x, 25);
  x += cw;
  if (on.length()) {
    row.setTextColor(barColor(v, labelCol), C_BG);
    row.drawString(on, x, 25);
    x += cw * on.length();
  }
  if (off.length()) {
    row.setTextColor(C_MUTED, C_BG);
    row.drawString(off, x, 25);
    x += cw * off.length();
  }
  row.setTextColor(C_GREY, C_BG);
  row.drawString("]", x, 25);

  row.setTextDatum(MR_DATUM);
  row.setTextColor(C_WHITE, C_BG);
  String pct = "--%";
  if (v >= 0) pct = String((int)(v + 0.5f)) + "%";
  row.drawString(pct, 234, 25);
  row.pushSprite(0, y);
}

static void drawResetRow() {
  const View v = view();
  // ohne 5-h-Fenster den Reset der Woche zeigen
  bool week = v.u.valid && v.u.session < 0 && v.u.weeklyReset;
  row.fillSprite(C_BG);
  useFont(row, PlexMono14);
  row.setTextDatum(ML_DATUM);
  row.setTextColor(C_GREY, C_BG);
  row.drawString(week ? "week_reset" : "reset_in", 6, 18);
  useFont(row, PlexMonoBold20);
  row.setTextDatum(MR_DATUM);
  if (v.st == ST_AUTH_ERR || v.st == ST_NO_TOKEN) {
    row.setTextColor(C_RED, C_BG);
    row.drawString("token?", 234, 18);
  } else {
    row.setTextColor(C_YELLOW, C_BG);
    row.drawString(fmtRemaining(week ? v.u.weeklyReset : v.u.sessionReset), 234, 18);
  }
  row.pushSprite(0, 203);
}

// Detailseite: je zwei Zeilen in den Zeilen-Sprite zeichnen (flimmerfrei)
static void drawDetails(bool clear) {
  if (clear) tft.fillRect(0, 131, 240, 4, C_BG);
  const View v = view();
  struct Line { const char *k; String v; uint16_t c; } L[7];
  int n = 0;
  L[n++] = {"session_reset", fmtClock(v.u.sessionReset, false), v.colSession};
  L[n++] = {"weekly_reset", fmtClock(v.u.weeklyReset, true), v.colWeekly};
  if (v.u.hasOpus) L[n++] = {"opus_week", String((int)(v.u.opus + 0.5f)) + "%", C_WHITE};
  String st;
  switch (v.st) {
    case ST_OK: {
      long age = (long)(time(nullptr) - v.u.fetchedAt);
      st = age < 60 ? "aktuell (vor " + String(age) + " s)" : "vor " + String(age / 60) + " min";
      break;
    }
    case ST_NET_ERR:  st = "Netzfehler " + String(v.http); break;
    case ST_AUTH_ERR: st = "Token ungueltig (" + String(v.http) + ")"; break;
    case ST_RATE:     st = "zu viele Anfragen"; break;
    case ST_NO_TOKEN: st = "kein Token"; break;
    case ST_PARSE:    st = "Antwort unlesbar"; break;
    case ST_LOGIN:    st = "Anmeldung fehlt"; break;
    default:          st = "startet..."; break;
  }
  L[n++] = {"status", st, (uint16_t)(v.st == ST_OK ? C_WHITE : C_ORANGE)};
  if (!v.u.hasOpus) L[n++] = {"source", showCodex ? "chatgpt.com" : useProbe ? "ratelimit-header" : "usage-api", C_GREY};
  L[n++] = {"ip", WiFi.isConnected() ? WiFi.localIP().toString() : String("kein WLAN"), C_GREY};
  L[n++] = {"web_pin", webPin, C_GREY};   // Anmeldung auf der Webseite

  useFont(row, PlexMono12);
  for (int chunk = 0; chunk < 3; chunk++) {
    row.fillSprite(C_BG);
    for (int j = 0; j < 2; j++) {
      int i = chunk * 2 + j, y = 8 + j * 17;
      if (i >= n) break;
      row.setTextDatum(ML_DATUM);
      row.setTextColor(C_GREY, C_BG);
      row.drawString(L[i].k, 6, y);
      row.setTextDatum(MR_DATUM);
      row.setTextColor(L[i].c, C_BG);
      row.drawString(L[i].v, 234, y);
    }
    row.pushSprite(0, 135 + chunk * 34);
  }
}

// Drei freie Textzeilen statt der Balken (Codex-Anmeldung, Ersteinrichtung)
static void drawHint(const String &a, const String &b, const String &big, const String &c) {
  row.setTextDatum(MC_DATUM);
  row.fillSprite(C_BG);
  useFont(row, PlexMono12);
  row.setTextColor(C_WHITE, C_BG);
  row.drawString(a, 120, 9);
  row.setTextColor(C_CYAN, C_BG);
  row.drawString(b, 120, 26);
  row.pushSprite(0, 132);
  row.fillSprite(C_BG);
  useFont(row, PlexMonoBold20);
  row.setTextColor(C_YELLOW, C_BG);
  row.drawString(big, 120, 18);
  row.pushSprite(0, 168);
  row.fillSprite(C_BG);
  useFont(row, PlexMono12);
  row.setTextColor(C_GREY, C_BG);
  row.drawString(c, 120, 18);
  row.pushSprite(0, 203);
}

static bool drawHints() {
  if (token.isEmpty() && !codexOn) {
    drawHint("Im Browser einrichten:", "http://" + WiFi.localIP().toString(), webPin, "PIN fuer die Webseite");
    return true;
  }
  if (!showCodex || codexStatus != ST_LOGIN) return false;
  if (loginCode.length()) {
    uint32_t used = (millis() - loginStart) / 60000;
    drawHint("Am Handy oder PC oeffnen:", "auth.openai.com/codex/device", loginCode, "gilt noch " + String(used < 14 ? 14 - used : 0) + " min");
  } else if (loginTries >= 2) {
    drawHint("Codex nicht angemeldet", "Neuer Code: im Browser", "", "http://" + WiFi.localIP().toString());
  } else {
    drawHint("Codex-Anmeldung", "hole Code...", "", codexHttp && codexHttp != 200 ? "Fehler " + String(codexHttp) + ", neuer Versuch" : String(""));
  }
  return true;
}

static void drawLower() {
  const View v = view();
  const Usage &u = v.u;
  static int8_t lastPage = -1;
  static bool lastOpus = false;
  if (page == 0 && drawHints()) {
  } else if (page == 0) {
    bool noLimit = u.valid && u.session < 0;   // manche Abos haben kein 5-h-Limit
    drawUsageRow(132, noLimit ? "session (kein limit)" : "session", v.colSession, u.valid ? u.session : -1);
    drawUsageRow(168, "weekly", v.colWeekly, u.valid ? u.weekly : -1);
    drawResetRow();
  } else {
    drawDetails(lastPage != page || lastOpus != u.hasOpus);
  }
  lastPage = page;
  lastOpus = u.hasOpus;
}

static void drawMessage(const char *title, const String &l1, const String &l2 = "", const String &l3 = "") {
  tft.fillScreen(C_BG);
  useFont(tft, PlexMonoBold16);
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(C_YELLOW, C_BG);
  tft.drawString(title, 120, 50);
  useFont(tft, PlexMono12);
  tft.setTextColor(C_WHITE, C_BG);
  tft.drawString(l1, 120, 100);
  tft.setTextColor(C_CYAN, C_BG);
  tft.drawString(l2, 120, 125);
  tft.setTextColor(C_GREY, C_BG);
  tft.drawString(l3, 120, 150);
}

// =====================================================================
//  Setup-Portal (WLAN, Token, Codex)
// =====================================================================
static void onPortalStart(WiFiManager *) {
  drawMessage("Einrichtung", String("WLAN: ") + AP_NAME, String("Passwort: ") + AP_PASS, "dann 192.168.4.1 oeffnen");
}

static bool runWifiManager(bool forcePortal) {
  WiFiManager wm;
  WiFiManagerParameter tokenParam("token", "Claude-Token (aus 'claude setup-token', leer = behalten)", "", 260);
  wm.setDebugOutput(false);   // sonst koennten Eingaben im seriellen Log landen
  WiFiManagerParameter tokenHelp("<p>Claude und Codex kannst du auch sp&auml;ter einrichten. Sobald der W&uuml;rfel im WLAN ist, "
                                 "&ouml;ffne <b>http://claude-cube.local</b>, dort steht Schritt f&uuml;r Schritt, wie du an den Token kommst.</p>");
  wm.addParameter(&tokenHelp);
  wm.addParameter(&tokenParam);
  WiFiManagerParameter codexParam("codex", "Codex anzeigen (Anmeldung danach per Code auf dem Display)", "1", 2,
                                  codexOn ? "type=\"checkbox\" checked" : "type=\"checkbox\"", WFM_LABEL_AFTER);
  wm.addParameter(&codexParam);
  bool saved = false;
  wm.setSaveParamsCallback([&saved]() { saved = true; });
  wm.setAPCallback(onPortalStart);
  wm.setConnectTimeout(20);
  wm.setTitle("Claude Cube");
  // bei der Ersteinrichtung offen lassen; sonst nach 5 min neu versuchen (z. B. Router war aus)
  wm.setConfigPortalTimeout(forcePortal || !wm.getWiFiIsSaved() ? 0 : 300);
  bool ok = forcePortal ? wm.startConfigPortal(AP_NAME, AP_PASS)
                        : wm.autoConnect(AP_NAME, AP_PASS);
  String t = String(tokenParam.getValue());
  t.trim();
  if (t.length() > 20) {
    token = t;
    prefs.putString("token", token);
  }
  if (saved) {
    codexOn = String(codexParam.getValue()) == "1";
    prefs.putBool("codex", codexOn);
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
  if (v.isEmpty()) return -1;   // Abo ohne dieses Limit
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
      usage.session      = fh["utilization"] | -1.0f;
      usage.sessionReset = parseIso(fh["resets_at"].as<const char *>());
      usage.weekly       = sd["utilization"] | -1.0f;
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
//  Codex: Anmeldung per Geraete-Code, Token erneuern, Nutzung abfragen
//  Der Wuerfel hat eine eigene Anmeldung. Die auf dem PC bleibt unberuehrt,
//  denn jedes Erneuern macht den alten Refresh-Token ungueltig.
// =====================================================================
static int codexHttpCall(const String &url, const char *type, const String &body, String &out) {
  WiFiClientSecure client;
  client.setCACert(ROOT_CAS);
  client.setTimeout(15);
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(client, url)) return -1;
  http.setUserAgent("claude-cube/1.0");
  http.addHeader("Accept", "application/json");
  int code;
  if (type) {
    http.addHeader("Content-Type", type);
    code = http.POST(body);
  } else {
    http.addHeader("Authorization", "Bearer " + cxAccess);
    if (cxAccount.length()) http.addHeader("ChatGPT-Account-Id", cxAccount);
    code = http.GET();
  }
  if (code > 0) out = http.getString();
  http.end();
  return code;
}

static String urlEncode(const String &s) {
  String o;
  char hex[4];
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (isalnum(c) || strchr("-_.~", c)) { o += (char)c; continue; }
    snprintf(hex, sizeof(hex), "%%%02X", c);
    o += hex;
  }
  return o;
}

static void codexForget() {
  cxRefresh = cxAccess = cxAccount = "";
  cxExpires = 0;
  prefs.remove("cxRef");
  prefs.remove("cxAcc");
  codexUsage = Usage();
  loginCode = "";
  loginTries = 0;
  loginRetryMs = 0;
  codexOnce = false;
  codexHttp = 0;
  codexStatus = ST_LOGIN;
}

// Ablaufzeit und Konto stehen im mittleren Teil des Access-Tokens (JWT)
static void codexReadAccess() {
  cxExpires = 0;
  cxAccount = "";
  int a = cxAccess.indexOf('.'), b = cxAccess.indexOf('.', a + 1);
  if (a < 0 || b < 0) return;
  String p = cxAccess.substring(a + 1, b);
  p.replace('-', '+');
  p.replace('_', '/');
  while (p.length() % 4) p += '=';
  size_t cap = p.length() * 3 / 4 + 1, len = 0;
  unsigned char *buf = (unsigned char *)malloc(cap);
  if (!buf) return;
  if (mbedtls_base64_decode(buf, cap, &len, (const unsigned char *)p.c_str(), p.length()) == 0) {
    JsonDocument filter, doc;
    filter["exp"] = true;
    filter["https://api.openai.com/auth"]["chatgpt_account_id"] = true;
    if (!deserializeJson(doc, (const char *)buf, len, DeserializationOption::Filter(filter))) {
      cxExpires = (time_t)(doc["exp"] | (int64_t)0);
      cxAccount = doc["https://api.openai.com/auth"]["chatgpt_account_id"] | "";
    }
  }
  free(buf);
}

// Antwort von /oauth/token uebernehmen. Zuerst sichern, denn der alte Refresh-Token ist verbraucht.
static bool codexStoreTokens(const String &body) {
  JsonDocument filter, doc;
  filter["access_token"] = filter["refresh_token"] = true;
  if (deserializeJson(doc, body, DeserializationOption::Filter(filter))) return false;
  String ref = doc["refresh_token"] | "", acc = doc["access_token"] | "";
  if (acc.isEmpty()) return false;
  if (ref.length()) {
    cxRefresh = ref;
    if (!prefs.putString("cxRef", cxRefresh)) Serial.println("[codex] Refresh-Token nicht gespeichert!");
  }
  cxAccess = acc;
  prefs.putString("cxAcc", cxAccess);
  codexReadAccess();
  return cxRefresh.length() > 0;
}

// Status fuer Fehler ohne gueltige Antwort
static Status httpError(int code) { return code == 429 ? ST_RATE : code > 0 && code < 500 ? ST_PARSE : ST_NET_ERR; }

// Ist der Refresh-Token endgueltig verbraucht? Nur dann ist eine neue Anmeldung noetig (wie im Codex-CLI)
static bool codexLoginDead(int code, const String &body) {
  if (code == 401) return true;
  if (code != 400) return false;
  for (const char *e : {"invalid_grant", "refresh_token_expired", "refresh_token_reused", "refresh_token_invalidated"})
    if (body.indexOf(e) >= 0) return true;
  return false;
}

static bool codexRefreshTokens() {
  String out;
  codexHttp = codexHttpCall(String(CODEX_AUTH_URL) + "/oauth/token", "application/json",
                            String("{\"client_id\":\"") + CODEX_CLIENT_ID +
                            "\",\"grant_type\":\"refresh_token\",\"refresh_token\":\"" + cxRefresh + "\"}", out);
  Serial.printf("[codex] Token erneuern: HTTP %d\n", codexHttp);
  if (codexHttp == 200 && codexStoreTokens(out)) return true;
  if (codexLoginDead(codexHttp, out)) codexForget();
  else codexStatus = httpError(codexHttp);
  return false;
}

static void codexRequestCode() {
  String out;
  int code = codexHttpCall(String(CODEX_AUTH_URL) + "/api/accounts/deviceauth/usercode", "application/json",
                           String("{\"client_id\":\"") + CODEX_CLIENT_ID + "\"}", out);
  JsonDocument doc;
  codexHttp = code;
  loginRetryMs = millis() + 60000;
  if (code == 200 && !deserializeJson(doc, out)) {
    loginId = doc["device_auth_id"] | "";
    loginCode = doc["user_code"] | "";
    long sec = doc["interval"].as<String>().toInt();   // kommt als Text
    loginEveryMs = constrain(sec, 5L, 60L) * 1000UL;
    loginStart = loginPoll = millis();
    loginTries++;
  }
  Serial.printf("[codex] Anmeldecode holen: HTTP %d\n", code);
}

static void codexPollLogin() {
  JsonDocument req, doc;
  String body, out;
  req["device_auth_id"] = loginId;
  req["user_code"] = loginCode;
  serializeJson(req, body);
  int code = codexHttpCall(String(CODEX_AUTH_URL) + "/api/accounts/deviceauth/token", "application/json", body, out);
  if (code == 429) loginEveryMs = min(loginEveryMs * 2, (uint32_t)60000);
  if (code != 200 && code != 403 && code != 404) Serial.printf("[codex] Warten auf Anmeldung: HTTP %d\n", code);
  if (code != 200 || deserializeJson(doc, out)) return;   // 403/404 = noch nicht bestaetigt
  String ac = doc["authorization_code"] | "", cv = doc["code_verifier"] | "";
  loginCode = "";
  out = "";
  code = codexHttpCall(String(CODEX_AUTH_URL) + "/oauth/token", "application/x-www-form-urlencoded",
                       "grant_type=authorization_code&code=" + urlEncode(ac) +
                       "&redirect_uri=https%3A%2F%2Fauth.openai.com%2Fdeviceauth%2Fcallback&client_id=" + CODEX_CLIENT_ID +
                       "&code_verifier=" + urlEncode(cv), out);
  bool ok = code == 200 && codexStoreTokens(out);
  Serial.printf("[codex] Anmeldung: HTTP %d, %s\n", code, ok ? "ok" : "fehlgeschlagen");
  if (ok) {
    loginTries = 0;
    codexOnce = false;
    codexStatus = ST_BOOT;
  }
}

static void codexReadWindow(JsonObjectConst w) {
  if (w.isNull() || w["used_percent"].isNull()) return;
  bool week = (w["limit_window_seconds"] | 0L) > 86400L;
  (week ? codexUsage.weekly : codexUsage.session) = w["used_percent"].as<float>();
  (week ? codexUsage.weeklyReset : codexUsage.sessionReset) = (time_t)(w["reset_at"] | (int64_t)0);
}

static void fetchCodex() {
  if (!timeValid()) { codexStatus = ST_NET_ERR; codexHttp = -100; return; }
  // rechtzeitig erneuern, damit kein Ausfall entsteht (Access-Token gilt etwa 10 Tage)
  bool renewed = false;
  if (cxAccess.isEmpty() || (cxExpires && cxExpires - time(nullptr) < 86400)) {
    if (codexRefreshTokens()) renewed = true;
    else if (cxAccess.isEmpty() || cxExpires <= time(nullptr)) return;   // sonst reicht der alte noch
  }
  String out;
  codexHttp = codexHttpCall(CODEX_USAGE_URL, nullptr, "", out);
  if (codexHttp == 401 && !renewed) {
    if (!codexRefreshTokens()) return;
    codexHttp = codexHttpCall(CODEX_USAGE_URL, nullptr, "", out);
  }
  JsonDocument filter, doc;
  filter["rate_limit"] = true;
  if (codexHttp == 200 && !deserializeJson(doc, out, DeserializationOption::Filter(filter)) && !doc["rate_limit"].isNull()) {
    codexUsage = Usage();
    codexUsage.session = codexUsage.weekly = -1;
    codexReadWindow(doc["rate_limit"]["primary_window"]);
    codexReadWindow(doc["rate_limit"]["secondary_window"]);
    codexUsage.fetchedAt = time(nullptr);
    codexUsage.valid = true;
    codexStatus = ST_OK;
  } else if (codexHttp == 401 || codexHttp == 403) {
    codexStatus = ST_AUTH_ERR;
  } else {
    codexStatus = codexHttp == 200 ? ST_PARSE : httpError(codexHttp);
  }
  Serial.printf("[codex] HTTP %d  session=%.0f%% weekly=%.0f%%  heap=%u min=%u\n",
                codexHttp, codexUsage.session, codexUsage.weekly, ESP.getFreeHeap(), ESP.getMinFreeHeap());
}

// Einen Schritt weiter, je nachdem was gerade ansteht. true = neue Werte geholt
static bool codexLoop() {
  uint32_t now = millis();
  if (cxRefresh.length()) {
    if (codexOnce && now - lastCodexMs < codexIntervalMs) return false;
    fetchCodex();
    codexOnce = true;
    lastCodexMs = millis();
    codexIntervalMs = codexStatus == ST_OK ? CODEX_POLL_MS
                    : codexStatus == ST_NET_ERR ? RETRY_MS : BACKOFF_MS;
    return codexStatus == ST_OK;
  }
  codexStatus = ST_LOGIN;
  if (!timeValid()) return false;   // ohne Uhrzeit keine TLS-Pruefung
  if (loginCode.length()) {
    if (now - loginStart >= LOGIN_MS) {
      loginCode = "";
      Serial.println("[codex] Anmeldecode abgelaufen");
    }
    else if (now - loginPoll >= loginEveryMs) { codexPollLogin(); loginPoll = millis(); }
  } else if (loginTries < 2 && (!loginRetryMs || (int32_t)(now - loginRetryMs) >= 0)) {
    codexRequestCode();
  }
  return false;
}

// =====================================================================
//  Webseite des Wuerfels: Status und Einstellungen
//  Anmeldung mit der PIN von der Detailseite
// =====================================================================
WebServer web(80);
String    webKey;       // schuetzt Formulare vor fremden Seiten
String    webSession;   // Cookie nach richtiger PIN, gilt bis zum Neustart
uint8_t   webFails = 0;
uint32_t  webLockMs = 0;

#define WEB_HEAD "<!DOCTYPE html><html lang=\"de\"><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\">" \
  "<title>Claude Cube</title><style>body{font:16px system-ui;max-width:32em;margin:auto;padding:1em;background:#101014;color:#eee}" \
  "h1{font-size:1.4em}section{background:#1c1c24;border-radius:8px;padding:1em;margin:1em 0}h2{margin-top:0;font-size:1.1em}" \
  "label{display:block;margin:.8em 0}input:not([type=checkbox]),select{width:100%;box-sizing:border-box;padding:.6em;font-size:1em}" \
  "button{padding:.7em 1em;font-size:1em}a{color:#5bf}b.c{font-size:1.6em;color:#fd0}li{margin:.6em 0}code{background:#000;padding:.15em .4em;border-radius:4px;user-select:all}li code{display:inline-block;margin:.2em 0;overflow-wrap:anywhere}summary{cursor:pointer;color:#5bf}</style><h1>Claude Cube</h1>"

static void webSend(int code, const String &html) {
  web.sendHeader("Cache-Control", "no-store");
  web.sendHeader("X-Frame-Options", "DENY");
  web.send(code, "text/html", html);
}

static void webLoginPage(int code, const char *note) {
  webSend(code, String(F(WEB_HEAD "<section><h2>Anmelden</h2><p>Tippe kurz oben auf den W&uuml;rfel. In der Zeile <b>web_pin</b> steht eine Zahl, die gib hier ein."
                         "<form method=\"post\" action=\"/login\"><label>PIN vom Display<input name=\"pin\" maxlength=\"64\" autocomplete=\"off\" autofocus></label>"
                         "<button>Anmelden</button></form><p>")) + note + "</section></html>");
}

static void webLogin() {
  if (webFails >= 10 && millis() - webLockMs < 60000) { webLoginPage(429, "Zu viele Versuche. Bitte eine Minute warten."); return; }
  String pin = web.arg("pin");
  pin.trim();
  if (pin != webPin) {
    if (webFails < 10) webFails++;
    webLockMs = millis();
    delay(300);   // Ausprobieren bremsen
    webLoginPage(403, "Die PIN stimmt nicht.");
    return;
  }
  webFails = 0;
  web.sendHeader("Set-Cookie", "cube=" + webSession + "; HttpOnly; SameSite=Strict; Path=/");
  web.sendHeader("Location", "/");
  web.send(303);
}

static bool webAllowed(bool post) {
  if (web.header("Cookie").indexOf("cube=" + webSession) < 0) {
    webLoginPage(post ? 403 : 200, "");
    return false;
  }
  if (post && web.arg("k") != webKey) { web.send(403, "text/plain", "Seite neu laden"); return false; }
  return true;
}

static String webPercent(const Usage &u) {
  if (!u.valid) return "noch keine Werte";
  return (u.session < 0 ? String("5 Stunden: kein Limit") : "5 Stunden: " + String((int)(u.session + 0.5f)) + " %") +
         ", Woche: " + (u.weekly < 0 ? String("--") : String((int)(u.weekly + 0.5f)) + " %");
}

static int codexState();

static void webPage() {
  if (!webAllowed(false)) return;
  String h;
  h.reserve(5200);
  h = F(WEB_HEAD);
  String k = "<input type=\"hidden\" name=\"k\" value=\"" + webKey + "\">";
  h += "<section><h2>Nutzung</h2><p>Claude: " + (token.isEmpty() ? String("kein Token") : webPercent(usage)) +
       "<p>Codex: " + (!codexOn ? String("aus") : cxRefresh.isEmpty() ? String("nicht angemeldet") : webPercent(codexUsage)) + "</section>";
  // Eigenes Formular, damit ein neuer Token die uebrigen Einstellungen nicht anfasst
  h += token.isEmpty() ? F("<section><h2>Claude-Anmeldung</h2>") : F("<section><h2>Claude-Anmeldung</h2><p>Token ist gespeichert.<details><summary>Token &auml;ndern</summary>");
  h += F("<p>Du brauchst dazu einen PC oder Mac und ein Claude-Abo (Pro oder Max)."
         "<ol><li>&Ouml;ffne auf dem PC das Terminal. Unter Windows: Start-Taste, <b>PowerShell</b> tippen, Enter."
         "<li>Nur wenn Claude Code noch fehlt, installieren und danach ein neues Terminal &ouml;ffnen:<br>"
         "Windows: <code>irm https://claude.ai/install.ps1 | iex</code><br>"
         "Mac und Linux: <code>curl -fsSL https://claude.ai/install.sh | bash</code>"
         "<li>Diesen Befehl eingeben:<br><code>claude setup-token</code>"
         "<li>Der Browser &ouml;ffnet sich. Melde dich an und best&auml;tige."
         "<li>Im Terminal steht jetzt ein langer Token, er beginnt mit <code>sk-ant-oat01-</code>. Kopiere ihn ganz, ohne Leerzeichen und Zeilenumbruch. Er wird nur einmal angezeigt."
         "<li>Hier einf&uuml;gen und speichern:</ol>");
  h += "<form method=\"post\" action=\"/claude\">" + k +
       "<label>Claude-Token<input type=\"password\" name=\"token\" maxlength=\"300\" autocomplete=\"off\"></label><button>Token speichern</button></form>"
       "<p>Der Token gilt 1 Jahr. Behandle ihn wie ein Passwort.";
  if (token.length())
    h += "<form onsubmit=\"return confirm('Claude-Token wirklich l&ouml;schen?')\" method=\"post\" action=\"/claude\">" + k + "<input type=\"hidden\" name=\"del\" value=\"1\"><button>Token l&ouml;schen</button></form></details>";
  h += F("</section>");
  String codexForm = "<form method=\"post\" action=\"/codex\">" + k + "<button>";
  h += F("<section><h2>Codex-Anmeldung</h2>");
  if (!codexOn) {
    h += "<p>Du brauchst ein ChatGPT-Konto mit Codex." + codexForm + "Mit Codex anmelden</button></form>";
  } else if (cxRefresh.length()) {
    codexForm.replace("<form ", "<form onsubmit=\"return confirm('Die jetzige Codex-Anmeldung wird gel&ouml;scht. Fortfahren?')\" ");
    h += "<p>Angemeldet. Du musst nichts weiter tun.<details><summary>Neu anmelden</summary>" + codexForm + "Anmeldung l&ouml;schen und neu anmelden</button></form></details>";
  } else if (loginCode.length()) {
    h += "<ol><li>Diesen Code kopieren:<br><b class=\"c\"><code>" + loginCode + "</code></b>"
         "<li><a target=\"_blank\" rel=\"noopener noreferrer\" href=\"https://auth.openai.com/codex/device\">Hier klicken und bei OpenAI anmelden</a>, dann den Code dort eingeben."
         "<li>Fertig. Der W&uuml;rfel &uuml;bernimmt die Anmeldung von selbst, diese Seite aktualisiert sich.</ol>"
         "<p>Nimmt OpenAI den Code nicht an, erlaube in ChatGPT unter Einstellungen, Sicherheit die Anmeldung per Ger&auml;tecode.";
  } else if (loginTries < 2) {
    h += F("<p>Code wird geholt...");
  } else {
    h += codexForm + "Neuen Code holen</button></form>";
  }
  h += F("</section>");
  h += "<section><h2>Einstellungen</h2><form method=\"post\" action=\"/save\">" + k +
       "<label><input type=\"checkbox\" name=\"codex\" value=\"1\"" + (codexOn ? " checked" : "") + "> Codex anzeigen</label>"
       "<label>Wechsel nach Sekunden<input type=\"number\" name=\"view\" min=\"3\" max=\"120\" value=\"" + String(viewSec) + "\"></label>"
       "<label>Helligkeit<select name=\"bri\">";
  static const char *B[] = {"sehr hell", "hell", "mittel", "dunkel", "sehr dunkel"};
  for (uint8_t i = 0; i < sizeof(BRIGHT_LEVELS); i++)
    h += "<option value=\"" + String(i) + "\"" + (i == brightIdx ? " selected" : "") + ">" + B[i] + "</option>";
  h += F("</select></label><button>Speichern</button></form></section>"
         "<p>WLAN &auml;ndern: Taste am W&uuml;rfel &uuml;ber 6 Sekunden halten.");
  // Seite neu laden, sobald sich bei der Codex-Anmeldung etwas tut oder nach einem Neustart die PIN fehlt (nicht, waehrend jemand einen Token eintippt)
  h += "<script>let s='" + String(codexState()) + "';if(s=='1'||s=='2')setInterval(()=>fetch('/state').then(r=>r.text()).then(t=>{"
       "if(t!=s&&!document.querySelector('[name=token]').value)location.reload()}).catch(()=>{}),4000)</script>";
  h += F("</html>");
  webSend(200, h);
}

// 0 = aus, 1 = wartet auf Code, 2 = Code da, 3 = angemeldet
static int codexState() { return !codexOn ? 0 : cxRefresh.length() ? 3 : loginCode.length() ? 2 : 1; }

static void webBack() {
  web.sendHeader("Location", "/");
  web.send(303);
}

static void webClaude() {
  if (!webAllowed(true)) return;
  bool del = web.hasArg("del");
  String t = web.arg("token");
  for (const char *w : {" ", "\r", "\n", "\t"}) t.replace(w, "");   // beim Kopieren aus dem Terminal umgebrochen
  if (!del && !t.startsWith("sk-ant-")) {
    webSend(400, F(WEB_HEAD "<section><p>Das ist kein Claude-Token. Er beginnt mit <code>sk-ant-oat01-</code>.<p><a href=\"/\">Zur&uuml;ck</a></section></html>"));
    return;
  }
  token = del ? String("") : t;
  prefs.putString("token", token);
  usage = Usage();
  useProbe = fetchedOnce = false;
  status = token.isEmpty() ? ST_NO_TOKEN : ST_BOOT;
  webBack();
}

static void webSave() {
  if (!webAllowed(true)) return;
  bool on = web.hasArg("codex");
  if (on != codexOn) {
    codexOn = on;
    prefs.putBool("codex", codexOn);
    loginTries = 0;
    loginRetryMs = 0;
    loginCode = "";
  }
  if (web.arg("view").length()) {
    viewSec = constrain(web.arg("view").toInt(), 3L, 120L);
    prefs.putUChar("view", viewSec);
  }
  if (web.arg("bri").length()) {
    brightIdx = constrain(web.arg("bri").toInt(), 0L, (long)sizeof(BRIGHT_LEVELS) - 1);
    prefs.putUChar("bri", brightIdx);
    setBacklight();
  }
  webBack();
}

static void webCodex() {
  if (!webAllowed(true)) return;
  codexOn = true;
  prefs.putBool("codex", true);
  codexForget();
  webBack();
}

static String randomHex() {
  char b[33];
  for (int i = 0; i < 4; i++) snprintf(b + i * 8, 9, "%08lx", (unsigned long)esp_random());
  return b;
}

static void webBegin() {
  webKey = randomHex();
  webSession = randomHex();
  static const char *headers[] = {"Cookie"};
  web.collectHeaders(headers, 1);
  web.on("/login", HTTP_POST, webLogin);
  web.on("/", HTTP_GET, webPage);
  web.on("/claude", HTTP_POST, webClaude);
  web.on("/save", HTTP_POST, webSave);
  web.on("/codex", HTTP_POST, webCodex);
  web.on("/state", HTTP_GET, []() { if (webAllowed(false)) web.send(200, "text/plain", String(codexState())); });
  web.begin();
  if (MDNS.begin(HOST_NAME)) MDNS.addService("http", "tcp", 80);
}

// Vorgaben aus config.h einmal uebernehmen (erst wieder, wenn sie sich aendern)
static void applyConfig() {
  const char *all = CFG_WIFI_SSID "\n" CFG_WIFI_PASS "\n" CFG_CLAUDE_TOKEN "\n";
  uint32_t hash = 2166136261u ^ (CFG_CODEX ? 1 : 0) ^ ((uint32_t)CFG_VIEW_S << 8);
  for (const char *p = all; *p; p++) hash = (hash ^ (uint8_t)*p) * 16777619u;
  if (prefs.getUInt("cfg", 0) == hash) return;
  if (strlen(CFG_CLAUDE_TOKEN)) { token = CFG_CLAUDE_TOKEN; prefs.putString("token", token); }
  if (CFG_CODEX) { codexOn = true; prefs.putBool("codex", true); }
  viewSec = constrain(CFG_VIEW_S, 3, 120);
  prefs.putUChar("view", viewSec);
  if (strlen(CFG_WIFI_SSID)) {
    WiFi.begin(CFG_WIFI_SSID, CFG_WIFI_PASS);   // merkt sich der ESP32 selbst
    for (int i = 0; i < 80 && !WiFi.isConnected(); i++) delay(250);
  }
  prefs.putUInt("cfg", hash);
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
      web.stop();   // Port 80 gehoert jetzt dem Portal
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
  codexOn = prefs.getBool("codex", false);
  cxRefresh = prefs.getString("cxRef", "");
  cxAccess = prefs.getString("cxAcc", "");
  codexReadAccess();
  viewSec = constrain(prefs.getUChar("view", CFG_VIEW_S), 3, 120);
  webPin = strlen(CFG_WEB_PIN) ? String(CFG_WEB_PIN) : prefs.getString("pin", "");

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

  WiFi.setHostname(HOST_NAME);
  WiFi.mode(WIFI_STA);
  if (webPin.isEmpty()) {            // erst mit aktivem Funk liefert esp_random echten Zufall
    char pin[9];
    snprintf(pin, sizeof(pin), "%08lu", (unsigned long)(esp_random() % 100000000UL));
    webPin = pin;
    prefs.putString("pin", webPin);
  }
  applyConfig();
  bool ok = runWifiManager(false);   // Portal oeffnet sich, wenn kein WLAN bekannt ist
  if (!ok) {
    drawMessage("Claude Cube", "Kein WLAN", "Neustart...");
    delay(3000);
    ESP.restart();
  }
  WiFi.setAutoReconnect(true);

  drawMessage("Claude Cube", "Hole Uhrzeit...");
  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 40 && !timeValid(); i++) delay(250);

  webBegin();
  showCodex = token.isEmpty() && codexOn;
  if (token.isEmpty()) status = ST_NO_TOKEN;
  tft.fillScreen(C_BG);
  drawHeader();
  drawScene(0);
  drawLower();
}

void loop() {
  static uint32_t frame = 0, lastAnim = 0, lastLower = 0;
  static Status shownStatus = ST_BOOT;
  handleTouch();
  web.handleClient();

  uint32_t now = millis();
  if (WiFi.isConnected() && !token.isEmpty() && (!fetchedOnce || now - lastFetchMs >= nextIntervalMs)) {
    fetchUsage();
    fetchedOnce = true;
    lastFetchMs = millis();
    nextIntervalMs = status == ST_OK ? (useProbe ? 300000UL : POLL_MS) : status == ST_RATE ? BACKOFF_MS
                   : status == ST_AUTH_ERR ? BACKOFF_MS : RETRY_MS;
    drawLower();
    startCat();   // nach jeder Abfrage kommt die Katze vorbei
  }
  if (WiFi.isConnected() && codexOn && codexLoop()) {
    drawLower();
    startCat();
  }
  if (!WiFi.isConnected()) {
    if (!token.isEmpty()) { status = ST_NET_ERR; lastHttp = -2; }
    if (cxRefresh.length()) {
      if (codexStatus == ST_OK) codexIntervalMs = RETRY_MS;   // nach dem Ausfall nicht erst 5 min warten
      codexStatus = ST_NET_ERR;
      codexHttp = -2;
    }
  }

  // Claude und Codex im Wechsel; ist nur eines eingerichtet, bleibt es stehen
  static uint32_t lastSwitch = 0;
  bool next = showCodex;
  if (now - lastSwitch >= viewSec * 1000UL) { lastSwitch = now; next = !showCodex; }
  if (!codexOn)                                        next = false;
  else if (token.isEmpty() || loginCode.length())      next = true;   // Anmeldecode stehen lassen
  bool switched = next != showCodex;
  showCodex = next;

  Status st = view().st;
  if (switched || st != shownStatus) { shownStatus = st; drawHeader(); drawLower(); }

  if (now - lastAnim >= 140) { lastAnim = now; updateCat(); drawScene(++frame); }
  static uint32_t lastBlink = 0;
  static bool cursorOn = false;
  if (now - lastBlink >= 500) { lastBlink = now; cursorOn = !cursorOn; drawCursor(cursorOn); }
  if (now - lastLower >= 1000) { lastLower = now; drawLower(); }
}
