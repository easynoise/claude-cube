// Vorgaben zum Mitkompilieren (freiwillig).
//
// So geht's: diese Datei als "config.h" in denselben Ordner kopieren, ausfuellen, flashen.
// Der Wuerfel uebernimmt die Werte beim ersten Start. Was man spaeter im Browser aendert,
// bleibt erhalten, bis hier etwas anderes steht.
//
// ACHTUNG: config.h und die fertige firmware.bin enthalten dann dein WLAN-Passwort und den Token.
// Beides nicht weitergeben. config.h steht in .gitignore und wird nicht mit hochgeladen.
#pragma once

#define CFG_WIFI_SSID    ""   // Name des WLANs (2,4 GHz)
#define CFG_WIFI_PASS    ""   // Passwort des WLANs
#define CFG_CLAUDE_TOKEN ""   // aus "claude setup-token", beginnt mit sk-ant-oat01-
#define CFG_CODEX        0    // 1 = Codex anzeigen, Anmeldung per Code auf dem Display
#define CFG_VIEW_S       8    // Wechsel zwischen Claude und Codex in Sekunden (3 bis 120)
#define CFG_WEB_PIN      ""   // Passwort der Webseite, leer = zufaellig (steht auf der Detailseite)
