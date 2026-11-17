#pragma once
// ============================ CONFIGURAZIONE ============================
// Rete WiFi di partenza (2,4 GHz). Si puo' cambiare anche senza ricompilare:
// se l'ESP32 non riesce a collegarsi entro 20 s, crea la rete
// "GStudio-Tank-Setup" con una pagina per inserire SSID e password.
#define WIFI_SSID_DEFAULT  "NOME_RETE_WIFI"
#define WIFI_PASS_DEFAULT  "PASSWORD_WIFI"

// Accesso alla pagina (la password si cambia poi da Impostazioni).
#define WEB_USER           "admin"
#define WEB_PASS_DEFAULT   "CAMBIAMI"

#define HOSTNAME           "taniche"                       // http://taniche.local
#define TZ_INFO            "CET-1CEST,M3.5.0,M10.5.0/3"    // Italia (ora legale automatica)

// Rete creata quando il WiFi non si collega (minimo 8 caratteri per la password).
#define SETUP_AP_SSID      "GStudio-Tank-Setup"
#define SETUP_AP_PASS      "tank1234"

// ESP32-S3: pin di ogni HX711. Evitano USB (19-20), flash/PSRAM (26-37),
// strapping (0, 3, 45, 46), UART (43-44) e il LED RGB (38, 48).
constexpr int MAX_TANKS = 4;
constexpr int PIN_DT[MAX_TANKS]  = {4, 6, 15, 17};
constexpr int PIN_SCK[MAX_TANKS] = {5, 7, 16, 18};

constexpr float EMA_ALPHA = 0.2f;   // filtro sulla lettura: piu' basso = piu' stabile, piu' lento
