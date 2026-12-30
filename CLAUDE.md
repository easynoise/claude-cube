# Claude Cube – Projektkontext

Eigene Firmware für einen NMMiner **NM-TV-154** (Desktop-Würfel). Das Display zeigt die
Nutzung des Claude-Pro-Abos: Session (5 h) und Weekly in %, dazu den Countdown bis zum
Session-Reset. Oben läuft eine animierte Pixel-Art-Szene.
Antworten und Kommentare bitte auf Deutsch.

## Hardware
- ESP32-WROOM-32E (ESP32-D0WD-V3), 4 MB Flash, **kein PSRAM**
- Display: ST7789, 240×240, SPI – MOSI 13, SCLK 14, CS 15, DC 2, RST -1 (HSPI, 40 MHz)
- Backlight: GPIO19, PWM, **aktiv LOW** (ledc-Kanal 0, Wert invertiert)
- Display-Versorgung: GPIO21, **aktiv LOW**
- Touch: kapazitives Feld oben auf dem Gehäuse, T9 / GPIO32. Es gibt **keinen Touchscreen**.
  - Ruhewert ca. 97, mit Finger ca. 80 – das Signal ändert sich nur um ~17 %
  - Drücken unter 88 % des Ruhewerts, Loslassen über 93 %; der Ruhewert wird langsam nachgeführt
- USB-Seriell: CH340 auf **COM3**

## Build & Upload
- PlatformIO, Umgebung `nm-tv-154` (espressif32@6.6.0, Arduino-Core 2.x, `huge_app.csv`)
- Bauen: `pio run` · Flashen: `pio run -t upload` · Monitor: `pio device monitor -b 115200`
- Die TFT_eSPI-Konfiguration steht komplett in den `build_flags` von `platformio.ini`
  (keine User_Setup.h). Die 2.x-API wird verwendet (`ledcSetup`/`ledcAttachPin`).
- Wichtige Logzeilen im Monitor: `[usage] HTTP …`, `[probe] HTTP …`, `[codex] HTTP …`, `[touch] …`

## Datenquelle (beide Wege inoffiziell)
- Token: aus `claude setup-token` (`sk-ant-oat01-…`, 1 Jahr gültig, nur Inferenz-Scope).
  Er liegt im NVS (`Preferences`, Namespace `cube`, Schlüssel `token`). Eingabe über das
  WiFiManager-Portal: Taste länger als 6 s halten → WLAN `ClaudeCube-Setup` / Passwort `claudecube`.
- Weg 1: `GET https://api.anthropic.com/api/oauth/usage` mit `anthropic-beta: oauth-2025-04-20`.
  Antwort: `five_hour` / `seven_day` mit `utilization` (0–100) und `resets_at` (ISO).
  **Liefert in der Praxis fast immer 429** (bekanntes, aggressives Rate-Limit).
- Weg 2 (Ausweichweg, aktiv nach 401/403/429): `POST /v1/messages` mit `claude-haiku-4-5` und
  `max_tokens: 1`. Ausgewertet werden die Header `anthropic-ratelimit-unified-5h-utilization`,
  `-5h-reset`, `-7d-utilization` und `-7d-reset` (Utilization 0..1, Reset als Unix-Zeit).
  Abfrage alle 5 Minuten. Jede Abfrage verbraucht einen winzigen Teil des Limits.
- Codex (optional): Der Würfel meldet sich per Geräte-Code selbst an (`codexLoop()`), wie das offene Codex-CLI.
  Refresh-Token im NVS (`cxRef`), Access-Token (`cxAcc`) gilt etwa 10 Tage. Jedes Erneuern macht den alten
  Refresh-Token ungültig, deshalb nie die Anmeldung eines PCs auf den Würfel kopieren und neue Tokens sofort speichern.
- Tokens nie ins serielle Log, auf die Webseite oder in Fehlermeldungen schreiben.
- `src/config.h` enthält Zugangsdaten: nie committen.
- TLS wird mit Root-CAs aus `src/roots.h` geprüft. **Kein** `setInsecure()` verwenden.

## Code-Hinweise
- Alles liegt in `src/main.cpp`. Die Szene ist ein 8-Bit-Sprite (240×102), die Zeilen unten
  ein 16-Bit-Sprite (240×36) – flimmerfrei. Wegen des fehlenden PSRAM sparsam mit RAM
  umgehen: TLS braucht ~45 KB Heap.
- Schrift: IBM Plex Mono als TFT_eSPI-Smooth-Font (`-DSMOOTH_FONT=1`), Arrays in `src/fonts/`
  (12/14 Regular, 16/20 Bold), erzeugt mit `tools/make_vlw.py` (braucht `freetype-py`).
  Immer über `useFont()` laden: Sie setzt die Leerzeichenbreite auf die Monospace-Breite.
  Für die Kantenglättung `setTextColor(fg, bg)` immer mit Hintergrundfarbe aufrufen.
- Katze: kommt nach jeder Abfrage (`startCat()`), liegt `CAT_PET_MS` vor dem Monitor; dabei
  ruht das Code-Tippen.
- README-Bilder (`docs/`): `python tools/render_preview.py <ttf-ordner> docs` bildet die Anzeige
  in Python nach. Bei Änderungen an `drawScene()`, `drawCat()` oder am Layout dort nachziehen.
- Bedienung: kurz tippen = Seite wechseln, ~1 s halten = Helligkeit, > 6 s = Setup-Portal.
- Zeitzone `CET-1CEST,M3.5.0,M10.5.0/3`, NTP vor dem ersten TLS-Aufruf (Zertifikatsprüfung).
- Nach jeder Änderung bauen, flashen und im Monitor prüfen, bevor die Aufgabe als erledigt gilt.
