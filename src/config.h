#pragma once
// ============================ CONFIGURAZIONE ============================
// Rete WiFi di partenza (2,4 GHz). Si puo' cambiare anche senza ricompilare:
// se l'ESP32 non riesce a collegarsi entro 20 s, crea la rete
// "GStudio-Tank-Setup" con una pagina per inserire SSID e password.
#define WIFI_SSID_DEFAULT  "NOME_RETE_WIFI"
#define WIFI_PASS_DEFAULT  "PASSWORD_WIFI"

// PIN di accesso alla pagina (4-8 cifre). Si cambia poi da Impostazioni:
// il nuovo PIN resta salvato nella scheda e questo valore non serve piu'.
#define WEB_PIN_DEFAULT    "6459"

#define HOSTNAME           "taniche"                       // http://taniche.local
#define TZ_INFO            "CET-1CEST,M3.5.0,M10.5.0/3"    // Italia (ora legale automatica)

// Rete creata quando il WiFi non si collega (minimo 8 caratteri per la password).
#define SETUP_AP_SSID      "GStudio-Tank-Setup"
#define SETUP_AP_PASS      "tank1234"

// ESP32 classica (ESP-WROOM-32): pin di ogni HX711, tutti sulle file di contatti
// D32 D33 D25 D26 D27 D14 D34 D13. Evitano la flash (6-11), l'avvio (0, 2, 12, 15),
// la seriale (1, 3) e l'OLED della scheda ideaspark (4, 5). Il 34 e' solo ingresso:
// va bene per DT (e' l'HX711 che manda i dati), non per SCK.
constexpr int MAX_TANKS = 4;
constexpr int PIN_DT[MAX_TANKS]  = {32, 25, 27, 34};
constexpr int PIN_SCK[MAX_TANKS] = {33, 26, 14, 13};

constexpr float EMA_ALPHA = 0.2f;   // filtro sulla lettura: piu' basso = piu' stabile, piu' lento
