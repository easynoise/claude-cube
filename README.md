# Claude Cube – Claude-Nutzung auf dem NM-TV-154

Eigene Firmware für den NMMiner **NM-TV-154** (ESP32 + 1,54"-Display 240×240).

<p align="center">
  <img src="docs/cube-cat.gif" width="360" alt="Animation: Eine Katze läuft herein, legt sich vor den Monitor und wird gestreichelt">
</p>
<p align="center">
  <img src="docs/cube-overview.png" width="240" alt="Übersicht mit Session, Weekly und Reset">
  &nbsp;
  <img src="docs/cube-details.png" width="240" alt="Detailseite mit Reset-Zeiten, Status, Quelle und IP">
</p>
<p align="center"><sub>Übersicht und Detailseite, mit Beispielwerten. Die Bilder werden mit
<code>tools/render_preview.py</code> pixelgenau aus der Szenen- und Textlogik erzeugt.</sub></p>

Auf dem Display siehst du:

- oben der Prompt `> claude --usage` mit blinkendem Cursor und dem Status (`[ok]`, `[offline]`, …)
- **session** – Nutzung im 5-Stunden-Fenster als Text-Balken, z. B. `[#########-----] 67%`
- **weekly** – Nutzung im Wochenlimit, ebenso
- **reset_in** – Countdown bis zum Reset der Session
- eine animierte Pixel-Art-Szene (Code wird getippt, Kaffee dampft, Sterne funkeln).
  Nach jeder Abfrage kommt eine Katze vorbei, legt sich vor den Monitor und wird 10 s gestreichelt.
  Solange tippt der Programmierer nicht weiter.

Die Balken werden ab 75 % orange und ab 90 % rot. Schrift: IBM Plex Mono (SIL Open Font License,
siehe `src/fonts/OFL.txt`).

## Bedienung (Touch-Taste oben)

| Aktion | Wirkung |
|---|---|
| kurz tippen | Detailseite: Reset-Uhrzeiten, Status, IP |
| ~1 s halten | Helligkeit durchschalten (5 Stufen) |
| über 6 s halten, dann loslassen | Setup-Portal: WLAN und Token neu eingeben |

## 1. Token besorgen (einmalig)

Claude Code ist in Claude Pro enthalten. Installiere es in PowerShell:

```powershell
irm https://claude.ai/install.ps1 | iex
```

Danach erzeugst du den Token:

```powershell
claude setup-token
```

Der Browser öffnet sich. Melde dich an, dann gibt das Terminal einen Token aus, der mit `sk-ant-oat01-…` beginnt.
Kopiere ihn **sofort**, denn er wird nur einmal angezeigt. Er gilt 1 Jahr.
Behandle ihn wie ein Passwort.

## 2. Firmware flashen (Windows)

1. Installiere **VS Code** und darin die Erweiterung **PlatformIO IDE**.
2. Öffne diesen Ordner (`claude-cube`) in VS Code.
3. Schließe den Würfel per USB-C an. Das Kabel muss Daten übertragen können.
   Falls kein COM-Port erscheint, installiere den CH340- bzw. CP210x-Treiber.
4. Klicke in PlatformIO auf **Upload** (Pfeil in der Statusleiste).
   Wenn der Upload nicht startet: Halte beim Einstecken die BOOT-Taste auf der Platine
   gedrückt, falls dein Gehäuse eine hat.

Die Originalsoftware (NMMiner) wird dabei überschrieben.
Über den Web-Flasher von NMMiner kannst du sie jederzeit wieder aufspielen.

## 3. Einrichten

1. Nach dem Flashen zeigt der Würfel „Einrichtung“ an.
2. Verbinde dich mit dem Handy mit dem WLAN **ClaudeCube-Setup** (Passwort: `claudecube`).
3. Öffne `192.168.4.1` und wähle **Configure WiFi**.
4. Wähle dein WLAN, gib das Passwort ein und füge den **Claude-Token** ein. Dann **Save**.

Danach verbindet sich der Würfel und holt alle 2 Minuten die aktuellen Werte.

## Woher kommen die Daten?

1. **Usage-API** (`api.anthropic.com/api/oauth/usage`): Das ist dieselbe Quelle wie `/usage` in Claude Code.
   Die Abfrage kostet keine Nutzung, wird in der Praxis aber **fast immer mit 429 abgelehnt**
   (aggressives Rate-Limit).
2. **Ausweichweg (in der Praxis der Normalfall):** Ein `setup-token` ist offiziell nur für Inferenz freigegeben.
   Lehnt die Usage-API ihn ab (401/403/429), schaltet der Würfel automatisch um.
   Er schickt dann alle 5 Minuten eine Mini-Anfrage an Haiku (1 Ausgabe-Token) und liest die
   Rate-Limit-Header aus. Das verbraucht einen winzigen Teil deines Limits.
   Auf der Detailseite steht unter „Quelle“, welcher Weg aktiv ist.

Beide Wege sind **nicht offiziell dokumentiert** und können sich ohne Vorwarnung ändern.

## Fehlersuche

| Anzeige oben rechts | Bedeutung |
|---|---|
| `[ok]` | alles in Ordnung |
| `[offline]` | kein WLAN oder Server nicht erreichbar (Detailseite zeigt den Code) |
| `[401]` / `[403]` | Token ungültig oder abgelaufen: über 6 s halten, neuen Token eingeben |
| `[429]` | zu viele Anfragen: der Würfel wartet 10 Minuten |
| `[setup]` | kein Token gespeichert |
| `[err]` oder anderer Code | Antwort nicht lesbar: vermutlich hat sich die API geändert |

- **Farben falsch** (Rot und Blau vertauscht): In `platformio.ini` unter `build_flags`
  die Zeile `-DTFT_RGB_ORDER=TFT_BGR` ergänzen.
- **Farben invertiert:** `-DTFT_INVERSION_OFF=1` ergänzen.
- **Bildschirm bleibt schwarz:** `-DTFT_SPI_MODE=SPI_MODE3` ergänzen.
- **Serielle Ausgabe:** PlatformIO → Monitor (115200 Baud). Dort stehen HTTP-Codes und Prozentwerte.

## Sicherheit

- Der Token liegt im Flash des ESP32 (NVS). Wer den Würfel in die Hände bekommt,
  kann ihn auslesen. Zurückziehen kannst du ihn auf claude.ai.
- Die TLS-Verbindung wird gegen gängige Root-Zertifikate geprüft (`src/roots.h`).
  Es gibt **kein** `setInsecure()`.
- Poste den Token nie in Issues, Screenshots oder Logs. Wenn du ihn versehentlich veröffentlichst, ziehe ihn sofort auf claude.ai zurück.
- Das Setup-WLAN ist mit einem Passwort geschützt. Ändere es bei Bedarf in `main.cpp` (`AP_PASS`).

## Einstellungen in `src/main.cpp`

- `POLL_MS`: Abfrageintervall (Standard: 2 Minuten)
- `TZ_INFO`: Zeitzone (Standard: Europa/Berlin)
- `AP_NAME` / `AP_PASS`: Name und Passwort des Setup-WLANs

## Hinweis

Dies ist ein privates Hobbyprojekt und steht in keiner Verbindung zu Anthropic oder NMMiner.
„Claude“ und „NMMiner“ sind Marken ihrer jeweiligen Inhaber. Die Nutzung erfolgt auf eigene Verantwortung.

## Lizenz

MIT (siehe LICENSE).
