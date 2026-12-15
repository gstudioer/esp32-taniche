#pragma once
// ============================ CONFIGURAZIONE ============================
// Reti WiFi (solo 2,4 GHz). Nomi e password vere stanno in src/secrets.h, che NON va su GitHub
// (e' nel .gitignore): copia secrets.example.h in secrets.h e compilalo. La scheda sceglie da sola
// la rete col segnale migliore tra le due e, se una cade, passa all'altra. Se non ne trova
// nessuna entro circa 30 s crea la rete "GStudio-Tank-Setup" con una pagina per inserirne una nuova.
#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID_1 "NOME_RETE_WIFI"
#define WIFI_PASS_1 "PASSWORD_WIFI"
#define WIFI_SSID_2 ""
#define WIFI_PASS_2 ""
#endif

// Display OLED SSD1306 128x64 della scheda ideaspark (collegato in I2C, indirizzo 0x3C).
// Verificato con scansione I2C: il display risponde su SDA=21 / SCL=22.
// Se resta spento, controlla il messaggio "OLED" nel monitor seriale.
constexpr int OLED_SDA = 21;
constexpr int OLED_SCL = 22;

// PIN di accesso alla pagina (4-8 cifre). Si cambia poi da Impostazioni:
// il nuovo PIN resta salvato nella scheda e questo valore non serve piu'.
#define WEB_PIN_DEFAULT    "6459"

#define HOSTNAME           "taniche"                       // http://taniche.local
#define TZ_INFO            "CET-1CEST,M3.5.0,M10.5.0/3"    // Italia (ora legale automatica)

// Rete creata quando il WiFi non si collega (minimo 8 caratteri per la password).
#define SETUP_AP_SSID      "GStudio-Tank-Setup"
#define SETUP_AP_PASS      "tank1234"

// ESP32 classica (ESP-WROOM-32): pin di ogni HX711. Tanica 1 e 2 stanno su D32/D33 e D25/D26
// (file J2); le predisposte 3 e 4 su RX2/TX2 (16/17) e D5/D4. Si evitano la flash (6-11),
// l'avvio (0, 2, 12, 15), la seriale (1, 3) e l'OLED della scheda ideaspark (21, 22).
constexpr int MAX_TANKS = 4;
constexpr int PIN_DT[MAX_TANKS]  = {32, 25, 16, 5};
constexpr int PIN_SCK[MAX_TANKS] = {33, 26, 17, 4};

// Tre pulsanti verso GND (usano la resistenza interna): selezione tanica, imposta vuota (0%),
// imposta piena (100%). Vuota e piena vanno TENUTI PREMUTI mezzo secondo per evitare errori.
constexpr int PIN_BTN_SEL   = 27;
constexpr int PIN_BTN_EMPTY = 14;
constexpr int PIN_BTN_FULL  = 13;
constexpr uint32_t BTN_HOLD_MS = 1200;
// Blocco dei pulsanti: all'accensione e dopo BTN_LOCK_IDLE_MS senza usare nessun pulsante funziona solo SEL.
// Premendo SEL BTN_UNLOCK_PRESSES volte di fila (al massimo BTN_UNLOCK_GAP_MS tra una pressione e l'altra)
// si sbloccano "imposta vuota" (D14) e "imposta piena" (D13).
constexpr int BTN_UNLOCK_PRESSES = 5;
constexpr uint32_t BTN_UNLOCK_GAP_MS = 2000;
constexpr uint32_t BTN_LOCK_IDLE_MS = 30UL * 60UL * 1000UL;
constexpr uint32_t LEVEL_SHOW_MS = 10000;     // dopo SEL il display mostra il livello per questo tempo

// Suono dei pulsanti: AUDIO_BUZZER = bip con un buzzer PASSIVO su PIN_BUZZER (la tanica N fa N bip,
// "vuota" scende, "piena" sale); AUDIO_VOICE = frasi parlate con amplificatore I2S + altoparlante.
// Con AUDIO_BUZZER le frasi (voci.h) non vengono compilate e il programma e' piu' leggero.
#define AUDIO_VOICE 1
#define AUDIO_BUZZER 2
#ifndef AUDIO_MODE
#define AUDIO_MODE AUDIO_BUZZER
#endif
// Allarme di livello basso: 3 bip brevi quando una tanica scende sotto la soglia impostata nella pagina.
// Il bip ripete ogni ALARM_REPEAT_MIN minuti finche' il livello resta sotto soglia (0 = una volta sola).
// Di notte (ALARM_QUIET_FROM-ALARM_QUIET_TO, ora locale) resta zitto e suona alla fine del silenzio;
// metti i due valori uguali per non avere mai silenzio. Senza ora da internet suona sempre.
constexpr bool ALARM_BEEP = true;
constexpr uint32_t ALARM_REPEAT_MIN = 30;
constexpr int ALARM_QUIET_FROM = 22;
constexpr int ALARM_QUIET_TO = 7;
constexpr bool BUZZER_ACTIVE = false;  // true se il buzzer e' ATTIVO (suona da solo appena alimentato): solo acceso/spento
constexpr int PIN_BUZZER = 23;        // buzzer passivo: + su questo pin, - su GND
// solo AUDIO_VOICE: amplificatore I2S (es. MAX98357A) con altoparlante da 4-8 ohm
constexpr int PIN_I2S_BCLK = 18;
constexpr int PIN_I2S_LRC  = 19;
constexpr int PIN_I2S_DIN  = 23;
constexpr int AUDIO_VOLUME = 35;      // 0-100 (solo voce): parti basso, e' molto forte con un altoparlante piccolo

constexpr float EMA_ALPHA = 0.2f;   // filtro sulla lettura: piu' basso = piu' stabile, piu' lento
