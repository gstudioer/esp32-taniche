// G-Studio Tank Level - ESP32 (ESP-WROOM-32)
// Monitora fino a 4 taniche: ognuna su 4 celle di carico half-bridge + 1 HX711.
// Pagina web protetta da PIN, livello in %, tara/"pieno", allarme di livello
// minimo, registro dei riempimenti, logger dei livelli e avvisi su Telegram.
#include <Arduino.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <esp_wifi.h>
#include <HX711.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <esp_timer.h>
#include <esp_ota_ops.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>

#include "config.h"
#include "json_lite.h"
#include "tank_logic.h"
#if AUDIO_MODE == AUDIO_VOICE
#include <driver/i2s.h>
#include "voci.h"
#endif

struct Tank {
  HX711 hx;
  float filtered = 0;             // lettura grezza filtrata (float: si legge e scrive in un colpo solo tra i due processi)
  bool hasValue = false;
  long lastRaw = 0;                // ultima lettura non filtrata (monitor seriale)
  long ring[10] = {0};             // ultime 10 letture grezze (1 s): serve alla taratura
  uint8_t ringN = 0, ringI = 0;
  uint32_t lastReadMs = 0;         // quando e' arrivata l'ultima lettura valida
  uint32_t reads = 0;              // letture riuscite (monitor seriale: se resta fermo l'HX711 non risponde)
  long emptyRaw = 0, fullRaw = 0;  // lettura a tanica vuota e piena
  bool tared = false, calibrated = false;
  tl::Alarm alarm;
  tl::RefillTracker refill;
  tl::Presence presence;           // tanica sollevata dal piano (per riempirla a mano)
};

struct Config {
  bool active[MAX_TANKS] = {true, true, false, false};
  String names[MAX_TANKS];
  bool aon[MAX_TANKS] = {true, true, true, true};
  int amin[MAX_TANKS] = {15, 15, 15, 15};
  float cap[MAX_TANKS] = {20, 20, 20, 20};
  float tara[MAX_TANKS] = {0, 0, 0, 0};   // peso della tanica vuota in % del peso a tanica piena (0 = nessuna tara)
  bool notify = false;             // notifica del browser (solo lato pagina)
  bool tgon = false, tgrefill = true;
  String tgtoken, tgchat;
  bool gdon = false;               // copia su Google Drive
  String gdurl, gdkey;             // indirizzo dello script e chiave segreta (non escono mai verso la pagina)
};

static Tank tanks[MAX_TANKS];
static Config cfg;
static tl::RefillLog refillLog;
static WebServer server(80);
static U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, OLED_SCL, OLED_SDA);
static Preferences prefs;
static SemaphoreHandle_t screenLock = nullptr;   // display e nomi delle taniche sono usati da due processi
static volatile bool otaRunning = false;         // durante l'aggiornamento via WiFi il display mostra solo l'avanzamento
struct ScreenGuard {
  ScreenGuard() { if (screenLock) xSemaphoreTake(screenLock, portMAX_DELAY); }
  ~ScreenGuard() { if (screenLock) xSemaphoreGive(screenLock); }
};
static String webPin;                 // PIN di accesso (4-8 cifre)
static String sessionToken;           // chiave data al browser dopo il PIN; resta valida anche dopo un riavvio
static uint8_t pinFails = 0;
static uint32_t pinLockUntil = 0;

// ----------------------------------------------------------------- utilita'
static String jstr(const String& s) { return String(jl::quote(s.c_str()).c_str()); }

static uint32_t epochNow() {
  time_t t = time(nullptr);
  return t > 1700000000 ? (uint32_t)t : 0;      // 0 = ora non ancora sincronizzata
}

static float tankPercent(int i) {
  const Tank& t = tanks[i];
  if (!t.hasValue) return -1;
  return tl::percentFromRaw(t.filtered, tl::effectiveEmpty(t.emptyRaw, t.fullRaw, cfg.tara[i]), t.fullRaw, t.tared, t.calibrated);
}

// ------------------------------------------------------- memoria permanente
static void saveTank(int i) {
  const Tank& t = tanks[i];
  prefs.putLong(("e" + String(i)).c_str(), t.emptyRaw);
  prefs.putLong(("f" + String(i)).c_str(), t.fullRaw);
  prefs.putBool(("t" + String(i)).c_str(), t.tared);
  prefs.putBool(("c" + String(i)).c_str(), t.calibrated);
}

static void loadTanks() {
  for (int i = 0; i < MAX_TANKS; i++) {
    Tank& t = tanks[i];
    t.emptyRaw = prefs.getLong(("e" + String(i)).c_str(), 0);
    t.fullRaw = prefs.getLong(("f" + String(i)).c_str(), 0);
    t.tared = prefs.getBool(("t" + String(i)).c_str(), false);
    t.calibrated = prefs.getBool(("c" + String(i)).c_str(), false);
  }
}

static String boolList(const bool* a) {
  String s;
  for (int i = 0; i < MAX_TANKS; i++) s += String(i ? "," : "") + (a[i] ? "true" : "false");
  return s;
}
static String intList(const int* a) {
  String s;
  for (int i = 0; i < MAX_TANKS; i++) s += String(i ? "," : "") + String(a[i]);
  return s;
}
static String floatList(const float* a) {
  String s;
  for (int i = 0; i < MAX_TANKS; i++) s += String(i ? "," : "") + String(a[i], 1);
  return s;
}

// Configurazione in JSON (il token di Telegram non esce mai: si indica solo se e' impostato).
static bool gdReady();
static String configJson() {
  String s = "{\"active\":[" + boolList(cfg.active) + "],\"names\":[";
  for (int i = 0; i < MAX_TANKS; i++) s += String(i ? "," : "") + jstr(cfg.names[i]);
  s += "],\"aon\":[" + boolList(cfg.aon) + "],\"amin\":[" + intList(cfg.amin) + "],\"cap\":[" + floatList(cfg.cap) + "],\"tara\":[" + floatList(cfg.tara) + "]";
  s += String(",\"notify\":") + (cfg.notify ? "true" : "false");
  s += String(",\"tgon\":") + (cfg.tgon ? "true" : "false");
  s += String(",\"tgrefill\":") + (cfg.tgrefill ? "true" : "false");
  s += ",\"tgchat\":" + jstr(cfg.tgchat);
  s += String(",\"tgtoken_set\":") + (cfg.tgtoken.length() ? "true" : "false");
  s += String(",\"gdon\":") + (gdReady() ? "true" : "false");
  s += String(",\"gdurl_set\":") + (cfg.gdurl.length() ? "true" : "false");
  s += String(",\"gdkey_set\":") + (cfg.gdkey.length() ? "true" : "false");
  s += ",\"pins\":[";
  for (int i = 0; i < MAX_TANKS; i++) s += String(i ? "," : "") + "[" + String(PIN_DT[i]) + "," + String(PIN_SCK[i]) + "]";
  s += "]}";
  return s;
}

static void applyConfig(const char* j) {
  jl::getBoolArray(j, "active", cfg.active, MAX_TANKS);
  jl::getBoolArray(j, "aon", cfg.aon, MAX_TANKS);
  jl::getIntArray(j, "amin", cfg.amin, MAX_TANKS);
  jl::getFloatArray(j, "cap", cfg.cap, MAX_TANKS);
  jl::getFloatArray(j, "tara", cfg.tara, MAX_TANKS);
  std::string names[MAX_TANKS];
  const int n = jl::getStrArray(j, "names", names, MAX_TANKS);
  for (int i = 0; i < n; i++) {
    String s = String(names[i].c_str());
    s.trim();
    if (s.length()) cfg.names[i] = s.substring(0, 20);
  }
  cfg.notify = jl::getBool(j, "notify", cfg.notify);
  cfg.tgon = jl::getBool(j, "tgon", cfg.tgon);
  cfg.tgrefill = jl::getBool(j, "tgrefill", cfg.tgrefill);
  std::string v;
  if (jl::getStr(j, "tgchat", v)) { cfg.tgchat = String(v.c_str()); cfg.tgchat.trim(); }
  if (jl::getStr(j, "tgtoken", v) && v.size() > 0) { cfg.tgtoken = String(v.c_str()); cfg.tgtoken.trim(); }
  cfg.gdon = jl::getBool(j, "gdon", cfg.gdon);
  if (jl::getStr(j, "gdurl", v) && v.size() > 0) {
    String u = String(v.c_str());
    u.trim();
    if (u.startsWith("https://script.google.com/macros/s/")) cfg.gdurl = u;   // solo script di Google: i dati non vanno altrove
  }
  if (jl::getStr(j, "gdkey", v) && v.size() > 0) { cfg.gdkey = String(v.c_str()); cfg.gdkey.trim(); }
  for (int i = 0; i < MAX_TANKS; i++) {
    cfg.amin[i] = constrain(cfg.amin[i], 1, 90);
    cfg.cap[i] = constrain(cfg.cap[i], 1.0f, 500.0f);
    cfg.tara[i] = constrain(cfg.tara[i], 0.0f, 60.0f);
  }
  bool any = false;
  for (int i = 0; i < MAX_TANKS; i++) any = any || cfg.active[i];
  if (!any) cfg.active[0] = true;                 // serve almeno una tanica attiva
}

static void saveConfig() {
  prefs.putString("cfg", configJson());
  prefs.putString("tgtoken", cfg.tgtoken);
  prefs.putString("gdurl", cfg.gdurl);
  prefs.putString("gdkey", cfg.gdkey);
}

static void loadConfig() {
  for (int i = 0; i < MAX_TANKS; i++) cfg.names[i] = "Tanica " + String(i + 1);
  const String s = prefs.getString("cfg", "");
  if (s.length()) applyConfig(s.c_str());
  cfg.tgtoken = prefs.getString("tgtoken", "");
  cfg.gdurl = prefs.getString("gdurl", "");
  cfg.gdkey = prefs.getString("gdkey", "");
}

static void saveLog() {
  File f = LittleFS.open("/log.csv", "w");
  if (!f) return;
  f.print(refillLog.toCsv().c_str());
  f.close();
}

static void loadLog() {
  File f = LittleFS.open("/log.csv", "r");
  if (!f) return;
  const String s = f.readString();
  f.close();
  refillLog.fromCsv(s.c_str());
}

// ----------------------------------------------------------------- Telegram
static String tgQueue[4];
static int tgCount = 0;
static uint32_t tgLastMs = 0;

static void queueTelegram(const String& text) {
  if (!cfg.tgon || cfg.tgtoken.length() == 0 || cfg.tgchat.length() == 0) return;
  if (tgCount == 4) {                             // coda piena: scarta il messaggio piu' vecchio
    for (int i = 1; i < 4; i++) tgQueue[i - 1] = tgQueue[i];
    tgCount--;
  }
  tgQueue[tgCount++] = text;
}

static bool telegramSend(const String& text) {
  if (cfg.tgtoken.length() == 0 || cfg.tgchat.length() == 0 || WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure client;
  client.setInsecure();                           // niente verifica del certificato (vedi README)
  HTTPClient http;
  http.setConnectTimeout(5000);
  http.setTimeout(5000);
  if (!http.begin(client, "https://api.telegram.org/bot" + cfg.tgtoken + "/sendMessage")) return false;
  http.addHeader("Content-Type", "application/json");
  const String body = "{\"chat_id\":" + jstr(cfg.tgchat) + ",\"text\":" + jstr(text) + "}";
  const int code = http.POST(body);
  http.end();
  return code == 200;
}

static void telegramPump() {
  if (tgCount == 0 || WiFi.status() != WL_CONNECTED || millis() - tgLastMs < 3000) return;
  tgLastMs = millis();
  const String msg = tgQueue[0];
  for (int i = 1; i < 4; i++) tgQueue[i - 1] = tgQueue[i];
  tgCount--;
  if (!telegramSend(msg)) Serial.println("Telegram: invio non riuscito");
}

// ---------------------------------------------------------------- misure
// Se l'HX711 tace o la cella e' scollegata (lettura satura) per piu' di SENSOR_TIMEOUT_MS
// il dato e' "non disponibile": niente percentuale, niente allarmi, niente riempimenti inventati.
constexpr uint32_t SENSOR_TIMEOUT_MS = 3000;
constexpr long HX_SATURATED = 8388607;

static void readSensors() {
  const uint32_t now = millis();
  for (int i = 0; i < MAX_TANKS; i++) {
    if (!cfg.active[i]) continue;
    Tank& t = tanks[i];
    if (t.hx.is_ready()) {
      const long raw = t.hx.read();
      t.lastRaw = raw;
      if (raw < HX_SATURATED && raw > -HX_SATURATED - 1) {   // scarta le letture sature (cella scollegata)
        t.reads++;
        t.ring[t.ringI] = raw; t.ringI = (t.ringI + 1) % 10; if (t.ringN < 10) t.ringN++;
        t.filtered = t.hasValue ? t.filtered + EMA_ALPHA * (raw - t.filtered) : raw;
        t.hasValue = true;
        t.lastReadMs = now;
      }
    }
    if (t.hasValue && now - t.lastReadMs > SENSOR_TIMEOUT_MS) { t.hasValue = false; t.ringN = 0; t.ringI = 0; }   // al ritorno riparte da zero
  }
}

// ----------------------------------------------------------------- logger
// /levels.csv: "epoch,tanica,livello" ogni 15 minuti. /events.csv: "epoch,tipo,argomento"
// (boot = scheda accesa, con l'ora dell'ultimo segno di vita; alarm, rem, back = tanica sollevata/rimessa).
// I file si accorciano da soli (si butta la meta' piu' vecchia) quando superano il limite.
constexpr uint32_t SAMPLE_MS = 15UL * 60UL * 1000UL;
constexpr uint32_t ALIVE_MS = 5UL * 60UL * 1000UL;
constexpr size_t LEVELS_MAX_BYTES = 90000;
constexpr size_t EVENTS_MAX_BYTES = 12000;
static float lastPct[MAX_TANKS] = {-1, -1, -1, -1};   // ultimo livello salvato: si vede subito dopo un riavvio
static uint32_t bootLastAlive = 0;                     // ultimo segno di vita prima di questo avvio (0 = ignoto)
static bool bootEventPending = true;
static uint32_t lastSampleMs = 0, lastAliveMs = 0;
static bool sampledOnce = false, aliveOnce = false;

static void trimFile(const char* path, size_t maxBytes) {
  File f = LittleFS.open(path, "r");
  if (!f) return;
  if ((size_t)f.size() <= maxBytes) { f.close(); return; }
  File o = LittleFS.open("/tmp.csv", "w");
  if (!o) { f.close(); return; }
  f.seek(f.size() / 2);
  f.readStringUntil('\n');                            // salta la riga tagliata a meta'
  uint8_t buf[256];
  int n;
  while ((n = f.read(buf, sizeof buf)) > 0) o.write(buf, n);
  f.close();
  o.close();
  LittleFS.remove(path);
  LittleFS.rename("/tmp.csv", path);
}

// I file del registro sono scritti da piu' processi (letture, ciclo principale, invio al foglio): uno alla volta.
static SemaphoreHandle_t fsLock = nullptr;
struct FsGuard {
  FsGuard() { if (fsLock) xSemaphoreTakeRecursive(fsLock, portMAX_DELAY); }
  ~FsGuard() { if (fsLock) xSemaphoreGiveRecursive(fsLock); }
};

static void appendLine(const char* path, const String& line, size_t maxBytes) {
  FsGuard guard;
  File f = LittleFS.open(path, "a");
  if (!f) return;
  f.print(line);
  f.close();
  trimFile(path, maxBytes);
}

// ------------------------------------------- copia sicura su Google Drive (Apps Script)
// Ogni evento, punto di livello e riempimento finisce in /outbox.csv e da li' parte verso lo script
// (Code.gs, cartella Drive LoggerTaniche), che lo scrive in un foglio Google. Una riga esce dal file solo quando
// lo script risponde "ok": se manca internet le righe aspettano e partono dopo.
constexpr size_t OUTBOX_MAX_BYTES = 24000;
constexpr int OUTBOX_BATCH = 20;
static uint32_t gdNextTryMs = 0;
static int gdFails = 0;
// off / ok / errore: ...  (testo fisso: lo scrive il processo di invio e lo legge la pagina)
static char gdState[96] = "off";
static void setGdState(const String& s) { strlcpy(gdState, s.c_str(), sizeof gdState); }
static SemaphoreHandle_t gdLock = nullptr;            // un solo invio a Google alla volta (TLS usa molta memoria)

static bool gdReady() { return cfg.gdurl.length() > 0 && cfg.gdkey.length() > 0; }   // attiva da sola quando indirizzo e chiave sono salvati

static void outboxAdd(const String& line) {
  if (gdReady()) appendLine("/outbox.csv", line + "\n", OUTBOX_MAX_BYTES);
}

// Toglie dal file le prime n righe (quelle appena spedite).
static void outboxDrop(int n) {
  FsGuard guard;
  File f = LittleFS.open("/outbox.csv", "r");
  if (!f) return;
  File o = LittleFS.open("/tmp.csv", "w");
  if (!o) { f.close(); return; }
  int skipped = 0;
  bool any = false;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    if (skipped < n) { if (line.length()) skipped++; continue; }
    if (!line.length()) continue;
    o.print(line + "\n");
    any = true;
  }
  f.close();
  o.close();
  LittleFS.remove("/outbox.csv");
  if (any) LittleFS.rename("/tmp.csv", "/outbox.csv"); else LittleFS.remove("/tmp.csv");
}

static bool isNumber(const String& s) {
  if (s.length() == 0) return false;
  for (size_t k = 0; k < s.length(); k++) {
    const char c = s[k];
    if (!((c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
  }
  return true;
}

// "E,1700000000,boot,12" -> ["E",1700000000,"boot",12]
static String csvToJsonRow(const String& line) {
  String arr = "[";
  int start = 0;
  for (;;) {
    const int c = line.indexOf(',', start);
    const String fld = c < 0 ? line.substring(start) : line.substring(start, c);
    if (start) arr += ",";
    arr += isNumber(fld) ? fld : jstr(fld);
    if (c < 0) break;
    start = c + 1;
  }
  return arr + "]";
}

// Manda le righe (JSON: [[...],[...]]) allo script. true = lo script ha risposto ok.
static bool gdPostNow(const String& rows, String& err);
static bool gdPost(const String& rows, String& err) {
  if (gdLock) xSemaphoreTake(gdLock, portMAX_DELAY);
  const bool ok = gdPostNow(rows, err);
  if (gdLock) xSemaphoreGive(gdLock);
  return ok;
}
static bool gdPostNow(const String& rows, String& err) {
  if (WiFi.status() != WL_CONNECTED) { err = "WiFi assente"; return false; }
  String names = "[";
  for (int i = 0; i < MAX_TANKS; i++) names += String(i ? "," : "") + jstr(cfg.names[i]);
  names += "]";
  // impostazioni che servono alla pagina su GitHub (taniche attive, allarme, capacita')
  String act = "[", aon = "[", amin = "[", cap = "[", tara = "[";
  for (int i = 0; i < MAX_TANKS; i++) {
    const char* sep = i ? "," : "";
    act += String(sep) + (cfg.active[i] ? "true" : "false");
    aon += String(sep) + (cfg.aon[i] ? "true" : "false");
    amin += String(sep) + String(cfg.amin[i]);
    cap += String(sep) + String(cfg.cap[i], 1);
    tara += String(sep) + String(cfg.tara[i], 1);
  }
  const String conf = "{\"active\":" + act + "],\"aon\":" + aon + "],\"amin\":" + amin + "],\"cap\":" + cap + "],\"tara\":" + tara +
                      "],\"tgon\":" + (cfg.tgon ? "true" : "false") + ",\"tgrefill\":" + (cfg.tgrefill ? "true" : "false") + "}";
  const String body = "{\"key\":" + jstr(cfg.gdkey) + ",\"names\":" + names + ",\"cfg\":" + conf + ",\"rows\":" + rows + "}";

  WiFiClientSecure client;
  client.setInsecure();                           // niente verifica del certificato (vedi README)
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);   // lo script risponde con un reindirizzamento
  static const char* wanted[] = {"Location"};
  http.collectHeaders(wanted, 1);
  if (!http.begin(client, cfg.gdurl)) { err = "indirizzo non valido"; return false; }
  http.addHeader("Content-Type", "text/plain");
  const int code = http.POST(body);
  const String loc = http.header("Location");
  http.end();
  if (code != 302 || loc.length() == 0) {
    err = "risposta " + String(code);
    if (code < 0) {                                  // collegamento non riuscito: perche'?
      char tls[80] = "";
      client.lastError(tls, sizeof tls);
      IPAddress ip;
      const bool dns = WiFi.hostByName("script.google.com", ip) == 1;
      err += String(" (dns ") + (dns ? ip.toString() : String("NO")) + ", memoria libera " + String(ESP.getFreeHeap() / 1024) + " KB, blocco max " +
             String(ESP.getMaxAllocHeap() / 1024) + " KB" + (tls[0] ? String(", tls: ") + tls : String("")) + ")";
    }
    return false;
  }

  // L'esito dello script e' all'indirizzo indicato dal reindirizzamento.
  WiFiClientSecure client2;
  client2.setInsecure();
  HTTPClient h2;
  h2.setConnectTimeout(8000);
  h2.setTimeout(15000);
  if (!h2.begin(client2, loc)) return true;       // la POST e' partita: senza esito si considera consegnata
  const int c2 = h2.GET();
  const String res = c2 == 200 ? h2.getString() : String("");
  h2.end();
  if (c2 != 200) return true;
  if (jl::getBool(res.c_str(), "ok", false)) return true;
  std::string e;
  err = jl::getStr(res.c_str(), "error", e) ? String(e.c_str()) : String("risposta non valida");
  return false;
}

// Ogni 30 s (piu' di rado dopo un errore) spedisce le righe in attesa.
static void gdPump() {
  if (!gdReady()) { setGdState("off"); return; }
  if (millis() < gdNextTryMs || WiFi.status() != WL_CONNECTED) return;
  String rows = "[";
  int n = 0;
  {
    FsGuard guard;
    File f = LittleFS.open("/outbox.csv", "r");
    if (!f) { gdNextTryMs = millis() + SHEET_SEND_MS; return; }
    while (f.available() && n < OUTBOX_BATCH) {
      String line = f.readStringUntil('\n');
      line.trim();
      if (!line.length()) continue;
      rows += String(n ? "," : "") + csvToJsonRow(line);
      n++;
    }
    f.close();
  }
  if (n == 0) { gdNextTryMs = millis() + SHEET_SEND_MS; return; }
  rows += "]";
  String err;
  if (gdPost(rows, err)) {
    outboxDrop(n);
    gdFails = 0;
    setGdState("ok");
    bool more;
    { FsGuard guard; more = LittleFS.exists("/outbox.csv"); }
    gdNextTryMs = millis() + (more ? 3000UL : SHEET_SEND_MS);
  } else {
    if (gdFails < 5) gdFails++;
    setGdState("errore: " + err);
    gdNextTryMs = millis() + 30000UL * (1UL << gdFails);   // 1, 2, 4, 8, 16 minuti
    Serial.println(String("Google Drive: ") + gdState);
  }
}

static void logEvent(const char* kind, long arg) {
  const uint32_t ep = epochNow();
  if (!ep) return;                                     // ora non ancora sincronizzata
  appendLine("/events.csv", String(ep) + "," + kind + "," + String(arg) + "\n", EVENTS_MAX_BYTES);
  outboxAdd("E," + String(ep) + "," + kind + "," + String(arg));
}

static void logSample() {
  const uint32_t ep = epochNow();
  if (!ep) return;
  String lines;
  for (int i = 0; i < MAX_TANKS; i++) {
    const Tank& t = tanks[i];
    if (!cfg.active[i] || !t.hasValue) continue;
    float p = tankPercent(i);
    if (t.presence.removed) p = t.presence.stable;     // tanica sollevata: vale l'ultimo livello noto
    if (p < 0) continue;
    lines += String(ep) + "," + String(i) + "," + String(p, 1) + "\n";
    lastPct[i] = p;
    prefs.putFloat((String("lp") + i).c_str(), p);
  }
  if (lines.length()) appendLine("/levels.csv", lines, LEVELS_MAX_BYTES);
  sampledOnce = true;
  lastSampleMs = millis();
}

// Percentuale da mandare al foglio per la tanica i (la stessa della pagina); negativa = niente da mandare.
static float sheetPercent(int i) {
  if (!cfg.active[i] || !tanks[i].hasValue) return -1.0f;
  return tanks[i].presence.removed ? 0.0f : tankPercent(i);
}

// Al foglio va una riga solo quando il livello si sposta di almeno SHEET_MIN_CHANGE punti dall'ultimo valore mandato.
// L'ultimo valore mandato resta in memoria: un riavvio non crea righe doppie.
static void queueSheetValue(uint32_t ep, int i, float p) {
  outboxAdd("L," + String(ep) + "," + String(i) + "," + String(p, 1));
  prefs.putFloat((String("sp") + i).c_str(), p);
}
// Una riga per tanica solo quando il livello si sposta di almeno SHEET_MIN_CHANGE punti dall'ultimo valore mandato
// e resta li' per SHEET_STABLE_MS. Una tanica sollevata dal piano non conta.
static void queueSheetChanges(uint32_t ep) {
  static float cand[MAX_TANKS] = {-1, -1, -1, -1};
  static uint32_t candMs[MAX_TANKS] = {0, 0, 0, 0};
  if (millis() < 30000) return;                                   // appena accesa aspetta che le celle si assestino
  for (int i = 0; i < MAX_TANKS; i++) {
    const float p = sheetPercent(i);
    if (p < 0 || tanks[i].presence.removed) { cand[i] = -1; continue; }
    const float sent = prefs.getFloat((String("sp") + i).c_str(), -100.0f);
    if (fabsf(p - sent) < SHEET_MIN_CHANGE) { cand[i] = -1; continue; }
    if (cand[i] < 0 || fabsf(p - cand[i]) >= SHEET_MIN_CHANGE) { cand[i] = p; candMs[i] = millis(); continue; }   // si sta ancora muovendo
    if (millis() - candMs[i] >= SHEET_STABLE_MS) { queueSheetValue(ep, i, p); cand[i] = -1; }
  }
}
// Ogni 2 s: scrive il log quando e' ora (e dopo l'avvio, appena c'e' l'ora esatta).
// Uso della memoria dell'ESP32 (byte): RAM (heap), programma (flash) e filesystem. Va alla pagina e, ogni 24 ore, al foglio Google.
struct MemInfo { uint32_t heapUsed, heapTotal, flashUsed, flashTotal, fsUsed, fsTotal; };
static MemInfo memInfo() {
  MemInfo m;
  m.heapTotal = ESP.getHeapSize();
  m.heapUsed = m.heapTotal - ESP.getFreeHeap();
  const esp_partition_t* p = esp_ota_get_running_partition();
  m.flashTotal = p ? p->size : 0;
  m.flashUsed = ESP.getSketchSize();
  m.fsTotal = LittleFS.totalBytes();
  m.fsUsed = LittleFS.usedBytes();
  return m;
}
static String memJson() {
  const MemInfo m = memInfo();
  return "{\"heap\":[" + String(m.heapUsed) + "," + String(m.heapTotal) + "],\"flash\":[" + String(m.flashUsed) + "," + String(m.flashTotal) +
         "],\"fs\":[" + String(m.fsUsed) + "," + String(m.fsTotal) + "]}";
}

constexpr uint32_t MEM_REPORT_S = 24UL * 60UL * 60UL;   // uso della memoria al foglio Google: una volta ogni 24 ore

static void loggerTick() {
  const uint32_t ep = epochNow();
  if (!ep) return;
  const uint32_t now = millis();
  queueSheetChanges(ep);                                    // partono al prossimo controllo (ogni SHEET_SEND_MS)
  if (now > 20000 && gdReady() && ep - prefs.getUInt("memep", 0) >= MEM_REPORT_S) {   // una volta ogni 24 ore, anche attraverso i riavvii
    prefs.putUInt("memep", ep);
    const MemInfo m = memInfo();
    outboxAdd("M," + String(ep) + "," + String(m.heapUsed) + "," + String(m.heapTotal) + "," + String(m.flashUsed) + "," +
              String(m.flashTotal) + "," + String(m.fsUsed) + "," + String(m.fsTotal));
  }
  static uint32_t lastBeatMs = 0;
  if (lastBeatMs == 0 || now - lastBeatMs >= HEARTBEAT_MS) {   // "sono viva": nessuna riga nel foglio, serve alla pagina su GitHub
    lastBeatMs = now ? now : 1;
    outboxAdd("H," + String(ep));
  }
  if (bootEventPending) { bootEventPending = false; logEvent("boot", (long)bootLastAlive); }
  if (!aliveOnce || now - lastAliveMs >= ALIVE_MS) { aliveOnce = true; lastAliveMs = now; prefs.putUInt("alive", ep); }
  if ((!sampledOnce && now > 10000) || (sampledOnce && now - lastSampleMs >= SAMPLE_MS)) logSample();
}

static void sound(SoundId id);
static void setNote(const char* t);

// Bip di livello basso: subito all'allarme, poi ogni ALARM_REPEAT_MIN minuti; zitto nella fascia notturna.
static bool alarmQuietNow() {
  const time_t tt = time(nullptr);
  if (tt < 1700000000) return false;                       // ora non ancora sincronizzata: suona
  struct tm tmv;
  localtime_r(&tt, &tmv);
  return tl::inQuietHours(tmv.tm_hour, ALARM_QUIET_FROM, ALARM_QUIET_TO);
}

// Ogni 2 s: allarmi di livello minimo e riconoscimento dei riempimenti.
static void slowTick() {
  static bool beepPending[MAX_TANKS];
  static uint32_t lastBeepMs[MAX_TANKS];
  const uint32_t now = millis();
  for (int i = 0; i < MAX_TANKS; i++) {
    Tank& t = tanks[i];
    if (!cfg.active[i]) { t.alarm.active = false; t.refill.reset(); beepPending[i] = false; continue; }
    const float p = tankPercent(i);

    // Tanica sollevata dal piano: niente allarme e niente riempimenti finche' non torna.
    const bool rem = t.hasValue && tl::tankRemoved(t.filtered, tl::effectiveEmpty(t.emptyRaw, t.fullRaw, cfg.tara[i]), t.fullRaw, t.tared, t.calibrated);
    const int pe = t.presence.update(p, rem);
    if (pe == 1) { t.refill.reset(); logEvent("rem", i); }
    if (pe == 2) { logEvent("back", i); if (t.presence.stable >= 0) t.refill.seed(t.presence.stable, now); }
    if (rem) { t.alarm.active = false; beepPending[i] = false; continue; }

    if (t.alarm.update(cfg.aon[i], p, (float)cfg.amin[i])) {
      logEvent("alarm", i);
      queueTelegram("⚠ " + cfg.names[i] + ": livello " + String(p, 0) + "% (soglia " + String(cfg.amin[i]) + "%)");
      beepPending[i] = ALARM_BEEP;
      char nb[24];
      snprintf(nb, sizeof nb, "T%d livello basso", i + 1);
      setNote(nb);
    }
    if (!t.alarm.active) beepPending[i] = false;
    else if (ALARM_BEEP && ALARM_REPEAT_MIN > 0 && !beepPending[i] && now - lastBeepMs[i] >= ALARM_REPEAT_MIN * 60000UL) beepPending[i] = true;
    if (beepPending[i] && !alarmQuietNow()) { sound(SND_ALARM); beepPending[i] = false; lastBeepMs[i] = now; }

    tl::RefillEvent ev;
    if (t.refill.update(p, now, ev)) {
      refillLog.add((uint8_t)i, ev.from, ev.to, epochNow(), now);
      saveLog();
      logSample();
      if (epochNow()) outboxAdd("F," + String(epochNow()) + "," + String(i) + "," + String(ev.from, 0) + "," + String(ev.to, 0) + "," + String((ev.to - ev.from) * cfg.cap[i] / 100.0f, 1));
      if (cfg.tgrefill) {
        String lit = String((ev.to - ev.from) * cfg.cap[i] / 100.0f, 1);
        lit.replace(".", ",");
        queueTelegram("✅ " + cfg.names[i] + " riempita: " + String(ev.from, 0) + "% → " + String(ev.to, 0) + "% (+" + lit + " L)");
      }
    }
  }
}

// -------------------------------------------------------------- pagine web
// CORS: serve a chi apre una copia della pagina dal computer (file) invece che dalla scheda.
// Va chiamato una sola volta per risposta (auth() lo fa per tutte le richieste protette).
static void sendCors() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Headers", "X-Token, Content-Type");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
}

static String newToken() {
  char b[33];
  for (int k = 0; k < 4; k++) snprintf(b + k * 8, 9, "%08x", (unsigned)esp_random());
  return String(b);
}

static bool tokenOk() {
  const String t = server.header("X-Token");
  if (t.length() == 0 || t.length() != sessionToken.length()) return false;
  uint8_t diff = 0;
  for (size_t k = 0; k < t.length(); k++) diff |= (uint8_t)(t[k] ^ sessionToken[k]);
  return diff == 0;
}

static bool auth() {
  sendCors();
  if (tokenOk()) return true;
  server.send(401, "application/json", "{\"error\":\"pin\"}");
  return false;
}

static void sendJson(int code, const String& s) { server.send(code, "application/json", s); }

// La pagina si scarica senza PIN (non contiene dati): i dati e i comandi chiedono il PIN.
static void handleRoot() {
  File f = LittleFS.exists("/index.html.gz") ? LittleFS.open("/index.html.gz", "r") : LittleFS.open("/index.html", "r");   // compressa: 1/2 dei dati
  if (!f) {
    server.send(500, "text/plain", "index.html mancante: carica il filesystem con 'pio run -t uploadfs'.");
    return;
  }
  // Il browser tiene la pagina in memoria: alle aperture successive chiede solo se e' cambiata (risposta 304, pochi byte).
  const String etag = "\"" + String((uint32_t)f.size()) + "-" + String((uint32_t)f.getLastWrite()) + "\"";
  server.sendHeader("Cache-Control", "no-cache");
  server.sendHeader("ETag", etag);
  if (server.header("If-None-Match") == etag) { f.close(); server.send(304); return; }
  server.streamFile(f, "text/html");
  f.close();
}

static String statusJson(bool withMem) {
  String s = "{\"t\":" + String(epochNow()) + ",\"rssi\":" + String(WiFi.RSSI()) + ",\"gd\":" + jstr(gdState) + ",\"tanks\":[";
  for (int i = 0; i < MAX_TANKS; i++) {
    const Tank& t = tanks[i];
    float p = cfg.active[i] ? tankPercent(i) : -1.0f;
    const bool rem = cfg.active[i] && t.presence.removed;
    if (rem) p = 0;                       // tanica tolta dal piano: livello 0
    // appena riacceso: la misura non c'e' ancora, si mostra l'ultimo livello salvato
    const bool stale = cfg.active[i] && !t.hasValue && lastPct[i] >= 0;
    if (stale) p = lastPct[i];
    s += String(i ? "," : "") + "{\"percent\":" + String(p < 0 ? -1.0f : roundf(p * 10) / 10, 1);
    s += ",\"raw\":" + String((long)t.filtered);
    s += String(",\"removed\":") + (rem ? "true" : "false");
    s += String(",\"stale\":") + (stale ? "true" : "false");
    s += String(",\"tared\":") + (t.tared ? "true" : "false");
    s += String(",\"calibrated\":") + (t.calibrated ? "true" : "false");
    s += String(",\"alarm\":") + ((cfg.aon[i] && t.alarm.active) ? "true" : "false") + "}";
  }
  s += "]";
  if (withMem) s += ",\"mem\":" + memJson();   // la memoria solo con Impostazioni aperte
  s += "}";
  return s;
}

static void handleStatus() {
  if (!auth()) return;
  sendJson(200, statusJson(server.hasArg("mem")));
}

// ---- aggiornamento in tempo reale (Server-Sent Events) ----
// La pagina apre UNA connessione a /api/stream e la scheda manda lo stato solo quando cambia (e comunque ogni
// STREAM_KEEPALIVE_MS). Cosi' non servono richieste continue. Se non funziona la pagina torna da sola alle richieste
// ogni 5 secondi. LIVE_STREAM 0 in config.h = spento. EventSource non puo' mandare intestazioni: il PIN-chiave va nell'indirizzo (?t=).
#if LIVE_STREAM
static WiFiClient streamClients[STREAM_MAX_CLIENTS];
static String streamLast;
static uint32_t streamLastSendMs = 0;

static bool streamTokenOk() {
  const String t = server.arg("t");
  if (t.length() == 0 || t.length() != sessionToken.length()) return false;
  uint8_t diff = 0;
  for (size_t k = 0; k < (size_t)t.length(); k++) diff |= (uint8_t)(t[k] ^ sessionToken[k]);
  return diff == 0;
}

static void streamSend(WiFiClient& c, const String& json) {
  const String msg = "data: " + json + "\n\n";
  c.write((const uint8_t*)msg.c_str(), msg.length());
}

static void handleStream() {
  if (!streamTokenOk()) { sendCors(); server.send(401, "application/json", "{\"error\":\"pin\"}"); return; }
  int slot = -1;
  for (int k = 0; k < STREAM_MAX_CLIENTS; k++) {
    if (!streamClients[k] || !streamClients[k].connected()) { streamClients[k].stop(); slot = k; break; }
  }
  if (slot < 0) { sendCors(); server.send(503, "text/plain", "troppe pagine aperte"); return; }   // la pagina ripiega sulle richieste normali
  WiFiClient c = server.client();
  c.setTimeout(1);                                     // un telefono che non risponde non deve fermare la scheda
  c.print("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: keep-alive\r\n"
          "Access-Control-Allow-Origin: *\r\nX-Accel-Buffering: no\r\n\r\nretry: 3000\n\n");
  streamClients[slot] = c;
  streamLast = statusJson(false);
  streamLastSendMs = millis();
  streamSend(streamClients[slot], streamLast);          // subito lo stato attuale
}

// Dal ciclo principale: manda lo stato quando cambia, o come segno di vita.
static void streamTick() {
  bool any = false;
  for (int k = 0; k < STREAM_MAX_CLIENTS; k++) {
    if (streamClients[k] && !streamClients[k].connected()) streamClients[k].stop();
    if (streamClients[k]) any = true;
  }
  if (!any) { streamLast = ""; return; }
  const uint32_t now = millis();
  const String cur = statusJson(false);
  // "t" (ora) e "rssi" cambiano di continuo: si confronta il resto
  const int a = cur.indexOf("\"gd\""), b = streamLast.indexOf("\"gd\"");
  const bool changed = a < 0 || b < 0 || cur.substring(a) != streamLast.substring(b);
  if (!changed && now - streamLastSendMs < STREAM_KEEPALIVE_MS) return;
  streamLast = cur;
  streamLastSendMs = now;
  for (int k = 0; k < STREAM_MAX_CLIENTS; k++) if (streamClients[k]) streamSend(streamClients[k], cur);
}
#endif



static void handleConfigGet() {
  if (!auth()) return;
  sendJson(200, configJson());
}

static void handleConfigPost() {
  if (!auth()) return;
  const String body = server.arg("plain");
  if (body.length() == 0) { server.send(400, "text/plain", "vuoto"); return; }
  {
    ScreenGuard guard;                               // il display non legge i nomi mentre cambiano
    applyConfig(body.c_str());
  }
  saveConfig();
  server.send(200, "text/plain", "ok");
}

// Tara (tanica vuota = 0%) o "pieno" (100%): salva la lettura attuale.
// Imposta lo 0% (isTare) o il 100% della tanica i con la lettura di adesso. Serve alla pagina e ai pulsanti.
// Ritorna false e un messaggio breve se non si puo' fare (tanica non valida, nessuna lettura, tanica sollevata).
static bool calibrate(int i, bool isTare, const char** err) {
  if (i < 0 || i >= MAX_TANKS || !cfg.active[i]) { *err = "tanica non valida"; return false; }
  Tank& t = tanks[i];
  if (!t.hasValue) { *err = "nessuna lettura"; return false; }
  // Valore delle due celle (un solo HX711 le somma): media delle ultime 10 letture grezze, non il filtro lento.
  if (t.ringN < 10) { *err = "attendi 1 secondo"; return false; }
  double sum = 0;
  for (int k = 0; k < 10; k++) sum += t.ring[k];
  const double avg = sum / 10.0;
  t.filtered = avg;                                // anche la percentuale parte subito da qui
  if (isTare) { t.emptyRaw = (long)avg; t.tared = true; }
  else        { t.fullRaw = (long)avg; t.calibrated = true; }
  t.presence = tl::Presence();                     // dopo la taratura la tanica e' sul piano
  t.refill.reset();                               // tara e "pieno" non sono riempimenti
  saveTank(i);
  return true;
}

static void handleAction(bool isTare) {
  if (!auth()) return;
  const int i = server.arg("tank").toInt();
  const char* err = "";
  if (calibrate(i, isTare, &err)) { server.send(200, "text/plain", "ok"); return; }
  server.send(strcmp(err, "tanica rimossa") == 0 ? 409 : 400, "text/plain", err);
}

static void handleLogGet() {
  if (!auth()) return;
  String s = "[";
  for (size_t k = 0; k < refillLog.e.size(); k++) {
    const tl::Entry& x = refillLog.e[k];
    s += String(k ? "," : "") + "{\"t\":" + String(x.t) + ",\"i\":" + String(x.tank) + ",\"from\":" + String(x.from) + ",\"to\":" + String(x.to) + "}";
  }
  s += "]";
  sendJson(200, s);
}

static void handleLogCsv() {
  if (!auth()) return;
  String s = "data;tanica;da_%;a_%;litri\n";
  for (const tl::Entry& x : refillLog.e) {
    char when[24] = "n/d";
    if (x.t) {
      time_t tt = x.t;
      struct tm tmv;
      localtime_r(&tt, &tmv);
      strftime(when, sizeof when, "%Y-%m-%d %H:%M", &tmv);
    }
    const int k = x.tank < MAX_TANKS ? x.tank : 0;
    s += String(when) + ";" + cfg.names[k] + ";" + String((int)x.from) + ";" + String((int)x.to) + ";" +
         String((x.to - x.from) * cfg.cap[k] / 100.0f, 1) + "\n";
  }
  server.sendHeader("Content-Disposition", "attachment; filename=riempimenti.csv");
  server.send(200, "text/csv", s);
}

static void handleLogClear() {
  if (!auth()) return;
  refillLog.clear();
  saveLog();
  server.send(200, "text/plain", "ok");
}

static bool allDigits(const std::string& s) {
  if (s.empty()) return false;
  for (char c : s) if (c < '0' || c > '9') return false;
  return true;
}

// Accesso con PIN: dopo 5 errori di fila si aspetta 60 secondi.
static void handleLogin() {
  sendCors();
  const uint32_t now = millis();
  if (pinLockUntil && (int32_t)(pinLockUntil - now) > 0) {
    sendJson(429, "{\"wait\":" + String((pinLockUntil - now) / 1000 + 1) + "}");
    return;
  }
  std::string pin;
  jl::getStr(server.arg("plain").c_str(), "pin", pin);
  if (pin.size() > 0 && String(pin.c_str()) == webPin) {
    pinFails = 0;
    pinLockUntil = 0;
    sendJson(200, "{\"token\":\"" + sessionToken + "\"}");
    return;
  }
  if (++pinFails >= 5) { pinFails = 0; pinLockUntil = now + 60000UL; }
  sendJson(401, "{\"error\":\"pin\"}");
}

// Cambio PIN: serve quello attuale. Il nuovo PIN cambia anche la chiave: gli altri browser devono rifare l'accesso.
static void handlePassword() {
  if (!auth()) return;
  const String body = server.arg("plain");
  std::string oldp, newp;
  jl::getStr(body.c_str(), "old", oldp);
  jl::getStr(body.c_str(), "new", newp);
  if (String(oldp.c_str()) != webPin) { server.send(403, "text/plain", "PIN errato"); return; }
  if (!allDigits(newp) || newp.size() < 4 || newp.size() > 8) { server.send(400, "text/plain", "da 4 a 8 cifre"); return; }
  webPin = String(newp.c_str());
  sessionToken = newToken();
  prefs.putString("pin", webPin);
  prefs.putString("tok", sessionToken);
  sendJson(200, "{\"token\":\"" + sessionToken + "\"}");
}

// Logger: i file si scaricano cosi' come sono (testo CSV).
static void streamCsv(const char* path) {
  if (!auth()) return;
  File f = LittleFS.open(path, "r");
  if (!f) { server.send(200, "text/plain", ""); return; }
  server.streamFile(f, "text/plain");
  f.close();
}

static void handleLoggerClear() {
  if (!auth()) return;
  LittleFS.remove("/levels.csv");
  LittleFS.remove("/events.csv");
  server.send(200, "text/plain", "ok");
}

static void handleGdriveTest() {
  if (!auth()) return;
  if (!gdReady()) { sendJson(200, "{\"ok\":false,\"msg\":\"Attiva il salvataggio e inserisci indirizzo e chiave dello script.\"}"); return; }
  String err;
  const bool ok = gdPost("[[\"T\"," + String(epochNow()) + "]]", err);
  sendJson(200, String("{\"ok\":") + (ok ? "true" : "false") + ",\"msg\":" + jstr(ok ? String("") : err) + "}");
}

// Pulsante SEND VALUES: manda subito al foglio le percentuali di adesso.
static void handleSend() {
  if (!auth()) return;
  const uint32_t ep = epochNow();
  String err, rows;
  int n = 0;
  for (int i = 0; i < MAX_TANKS; i++) {
    const float p = sheetPercent(i);
    if (p < 0) continue;
    rows += String(n++ ? "," : "") + "[\"L\"," + String(ep) + "," + String(i) + "," + String(p, 1) + "]";
  }
  if (!gdReady()) err = "indirizzo o chiave dello script mancanti";
  else if (!ep) err = "ora non ancora sincronizzata";
  else if (!n) err = "nessuna tanica con un valore";
  else if (!gdPost("[" + rows + "]", err)) {               // non partiti: restano in coda
    for (int i = 0; i < MAX_TANKS; i++) if (sheetPercent(i) >= 0) queueSheetValue(ep, i, sheetPercent(i));
  } else {
    for (int i = 0; i < MAX_TANKS; i++) if (sheetPercent(i) >= 0) prefs.putFloat((String("sp") + i).c_str(), sheetPercent(i));
  }
  sendJson(200, String("{\"ok\":") + (err.length() ? "false" : "true") + ",\"n\":" + String(n) + ",\"msg\":" + jstr(err) + "}");
}

static void handleTelegramTest() {
  if (!auth()) return;
  const bool ok = telegramSend("✅ Messaggio di prova da G-Studio Tank Level");
  sendJson(200, String("{\"ok\":") + (ok ? "true" : "false") + "}");
}

// ------------------------------------------------------------------- WiFi
static const char SETUP_PAGE[] =
    "<!doctype html><html lang=it><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Configura WiFi</title><body style='font-family:system-ui;max-width:420px;margin:24px auto;padding:0 16px'>"
    "<h2>G-Studio Tank Level</h2><p>Inserisci la rete WiFi (2,4 GHz) a cui collegare le taniche.</p>"
    "<form method=post action=/save><p><input name=ssid placeholder='Nome rete' style='width:100%;padding:10px'></p>"
    "<p><input name=pass type=password placeholder='Password' style='width:100%;padding:10px'></p>"
    "<p><button style='padding:10px 18px'>Salva e riavvia</button></p></form></body></html>";

static bool apActive = false;                       // rete di configurazione accesa

// ---------------------------------------------------------------- display
static uint64_t uptimeSec() { return (uint64_t)(esp_timer_get_time() / 1000000LL); }

// Fino a 5 righe di testo (font 6x10: 21 caratteri per riga).
static void oledLines(const char* a, const char* b = "", const char* c = "", const char* d = "", const char* e = "") {
  ScreenGuard guard;
  const char* rows[5] = {a, b, c, d, e};
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x10_tf);
  for (int i = 0; i < 5; i++) oled.drawStr(0, 9 + 12 * i, rows[i]);
  oled.sendBuffer();
}

static volatile int selTank = 0;                  // tanica scelta con il pulsante "selezione"
static char oledNote[24] = "";                    // messaggio breve al posto dell'IP (pulsanti)
static volatile uint32_t oledNoteUntil = 0;
static void setNote(const char* t) {
  strncpy(oledNote, t, sizeof oledNote - 1);
  oledNote[sizeof oledNote - 1] = 0;
  oledNoteUntil = millis() + 3000;
}

// Schermata di lavoro: tanica scelta, rete, segnale (dBm e 4 barre), tempo di attivita', indirizzo.
static tl::ButtonLock btnLock;                   // blocco dei pulsanti di calibrazione
static volatile uint32_t oledLevelUntil = 0;      // fino a quando il display mostra il livello (dopo SEL)

// Segnalazione a tutto schermo dei pulsanti: numero della tanica (2 s) oppure "0%" / "100%" lampeggiante (3 s).
constexpr uint32_t SPLASH_TANK_MS = 2000;
constexpr uint32_t SPLASH_PCT_MS = 3000;
constexpr uint32_t SPLASH_BLINK_MS = 250;          // mezzo periodo del lampeggio
constexpr uint32_t SPLASH_FLASH_MS = 2000;         // sblocco: lampeggio veloce dell'azzurro
constexpr uint32_t SPLASH_FLASH_HALF_MS = 70;      // mezzo periodo di quel lampeggio
constexpr uint32_t SPLASH_MSG_MS = 3000;           // "SBLOCCATO" / "BLOCCATO"
static char splashText[12] = "";
static volatile uint32_t splashFlashUntil = 0;
static volatile bool splashBlink = false;          // il testo grande lampeggia (0% / 100%)
static volatile bool splashBand = false;           // la banda gialla lampeggia con "TANICA n" (cambio tanica)
static volatile uint32_t splashUntil = 0;
static volatile bool oledKick = false;             // chiede al ciclo principale di ridisegnare subito
constexpr int OLED_BAND_H = 16;                    // display bicolore: banda gialla in alto (16 righe), azzurro sotto
constexpr uint32_t SPLASH_BAND_MS = 200;           // lampeggio della banda gialla
static char splashLabel[16] = "";                  // scritta fissa nella banda gialla (conto alla rovescia)
static void showSplash(const char* text, uint32_t ms, bool blink, bool band, uint32_t flashMs = 0) {
  strncpy(splashText, text, sizeof splashText - 1);
  splashText[sizeof splashText - 1] = 0;
  splashLabel[0] = 0;
  splashBlink = blink;
  splashBand = band;
  const uint32_t now = millis();
  splashFlashUntil = flashMs ? now + flashMs : 0;
  splashUntil = now + ms;
  oledKick = true;
}
// Il testo grande sta solo nella parte azzurra (sotto la banda gialla).
static void oledSplash() {
  oled.clearBuffer();
  const uint32_t now = millis();
  if (now < splashFlashUntil) {                    // sblocco: tutta la parte azzurra lampeggia veloce
    if ((now / SPLASH_FLASH_HALF_MS) % 2 == 0) oled.drawBox(0, OLED_BAND_H, 128, 64 - OLED_BAND_H);
    oled.sendBuffer();
    return;
  }
  if (splashLabel[0]) {
    oled.setFont(u8g2_font_helvB12_tf);
    oled.drawStr((128 - oled.getStrWidth(splashLabel)) / 2, 13, splashLabel);
  }
  if (splashBand && (now / SPLASH_BAND_MS) % 2 == 0) {
    char b[16];
    snprintf(b, sizeof b, "TANICA %s", splashText);
    oled.setFont(u8g2_font_helvB12_tf);
    oled.drawStr((128 - oled.getStrWidth(b)) / 2, 13, b);
  }
  if (!splashBlink || (now / SPLASH_BLINK_MS) % 2 == 0) {
    const int areaH = 64 - OLED_BAND_H;
    oled.setFont(strlen(splashText) > 4 ? u8g2_font_helvB14_tf : u8g2_font_logisoso42_tf);   // parole: carattere piu' piccolo
    if (oled.getStrWidth(splashText) > 126) oled.setFont(u8g2_font_logisoso34_tf);
    const int h = oled.getAscent();
    oled.drawStr((128 - oled.getStrWidth(splashText)) / 2, OLED_BAND_H + (areaH + h) / 2, splashText);
  }
  oled.sendBuffer();
}

// Schermata del livello: dopo SEL mostra per LEVEL_SHOW_MS la tanica scelta in percentuale, grande.
static void oledLevel() {
  const int sel = selTank;
  char buf[32];
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x10_tf);
  if (sel >= 0 && sel < MAX_TANKS && cfg.names[sel].length()) snprintf(buf, sizeof buf, "T%d %s", sel + 1, cfg.names[sel].c_str());
  else snprintf(buf, sizeof buf, "Tanica %d", sel + 1);
  oled.drawStr(0, 10, buf);
  const float p = (sel >= 0 && sel < MAX_TANKS && cfg.active[sel]) ? tankPercent(sel) : -1.0f;
  if (p >= 0) snprintf(buf, sizeof buf, "%.0f%%", p); else snprintf(buf, sizeof buf, "--");
  oled.setFont(u8g2_font_logisoso24_tf);
  oled.drawStr((128 - oled.getStrWidth(buf)) / 2, 46, buf);
  oled.setFont(u8g2_font_6x10_tf);
  const uint32_t now = millis();
  if (now < oledNoteUntil) snprintf(buf, sizeof buf, "%s", oledNote);
  else if (btnLock.unlocked) snprintf(buf, sizeof buf, "Pulsanti sbloccati");
  else snprintf(buf, sizeof buf, "Bloccato: tieni SEL");
  oled.drawStr(0, 62, buf);
  oled.sendBuffer();
}

static void oledStatus() {
  char l1[32], l2[48], l3[32], l4[48], l5[40];
  const int sel = selTank;
  const float sp = (sel >= 0 && sel < MAX_TANKS && cfg.active[sel]) ? tankPercent(sel) : -1.0f;
  if (sp >= 0) snprintf(l1, sizeof l1, "Sel: Tanica %d  %.0f%%", sel + 1, sp);
  else snprintf(l1, sizeof l1, "Sel: Tanica %d  --", sel + 1);
  const bool ok = WiFi.status() == WL_CONNECTED;
  const int rssi = ok ? WiFi.RSSI() : -100;
  snprintf(l4, sizeof l4, "Attivo: %s", tl::uptimeText(uptimeSec()).c_str());
  if (ok) {
    snprintf(l2, sizeof l2, "Rete: %s", WiFi.SSID().c_str());
    snprintf(l3, sizeof l3, "Segnale %d dBm", rssi);
    snprintf(l5, sizeof l5, "IP %s", WiFi.localIP().toString().c_str());
  } else {
    snprintf(l2, sizeof l2, "Rete: nessuna");
    snprintf(l3, sizeof l3, "Segnale ---");
    snprintf(l5, sizeof l5, apActive ? "Setup 192.168.4.1/wifi" : "Ricerca WiFi...");
  }
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x10_tf);
  if (millis() < oledNoteUntil) snprintf(l5, sizeof l5, "%s", oledNote);   // messaggio dei pulsanti
  oled.drawStr(0, 9, l1);
  oled.drawStr(0, 21, l2);
  oled.drawStr(0, 33, l3);
  oled.drawStr(0, 45, l4);
  oled.drawStr(0, 57, l5);
  const int bars = ok ? tl::signalBars(rssi) : 0;
  for (int k = 0; k < 4; k++) {                    // 4 barre accanto al segnale
    const int h = 3 + 2 * k, x = 100 + 7 * k;
    if (k < bars) oled.drawBox(x, 33 - h, 5, h); else oled.drawFrame(x, 33 - h, 5, h);
  }
  oled.sendBuffer();
}

// Schermata delle celle: schermo diviso in due meta' (sinistra/destra), una per tanica.
// Mostra le prime due taniche attive: livello %, lettura grezza dell'HX711 e litri stimati.
static void oledCells() {
  int idx[2] = {-1, -1};
  for (int i = 0, n = 0; i < MAX_TANKS && n < 2; i++)
    if (cfg.active[i]) idx[n++] = i;
  oled.clearBuffer();
  oled.drawVLine(63, 0, 64);                        // linea di separazione
  for (int h = 0; h < 2; h++) {
    const int x0 = h * 65;                          // 0..62 e 65..127
    char buf[24];
    if (idx[h] < 0) {
      oled.setFont(u8g2_font_6x10_tf);
      oled.drawStr(x0 + 2, 36, "(vuoto)");
      continue;
    }
    const int i = idx[h];
    const Tank& t = tanks[i];
    oled.setFont(u8g2_font_6x10_tf);
    snprintf(buf, sizeof buf, "Tanica %d", i + 1);
    oled.drawStr(x0 + 2, 9, buf);
    const float p = tankPercent(i);
    oled.setFont(u8g2_font_logisoso16_tf);
    if (p >= 0) snprintf(buf, sizeof buf, "%.0f%%", p); else snprintf(buf, sizeof buf, "--");
    oled.drawStr(x0 + 2, 32, buf);
    oled.setFont(u8g2_font_6x10_tf);
    if (t.hasValue) snprintf(buf, sizeof buf, "%ld", (long)t.filtered); else snprintf(buf, sizeof buf, "no dati");
    oled.drawStr(x0 + 2, 46, buf);
    if (p >= 0) snprintf(buf, sizeof buf, "%.1f L", cfg.cap[i] * p / 100.0f); else buf[0] = 0;
    oled.drawStr(x0 + 2, 58, buf);
  }
  oled.sendBuffer();
}

// Monitor seriale: ogni mezzo secondo una riga con lettura grezza e livello delle taniche attive,
// per seguire le celle in tempo reale (pio device monitor).
// "n" = letture arrivate nell'ultimo mezzo secondo (circa 5 con un HX711 che funziona, 0 se non risponde).
static void serialCells() {
  static uint32_t prevReads[MAX_TANKS] = {0};
  String s;
  for (int i = 0; i < MAX_TANKS; i++) {
    if (!cfg.active[i]) continue;
    const Tank& t = tanks[i];
    const float p = tankPercent(i);
    const uint32_t n = t.reads - prevReads[i];
    prevReads[i] = t.reads;
    s += "T" + String(i + 1) + " raw=" + (n ? String(t.lastRaw) : String("--"));
    s += " n=" + String(n);
    s += p >= 0 ? " " + String(p, 0) + "%  " : " --  ";
  }
  if (s.length()) Serial.println(s);
}

// Alterna le due schermate ogni 5 secondi; un messaggio dei pulsanti forza la schermata di stato.
static void oledTick() {
  ScreenGuard guard;
  if (otaRunning) return;
  if (millis() < splashUntil) { oledSplash(); return; }
  if (millis() < oledLevelUntil) { oledLevel(); return; }
  const bool cells = (millis() / 5000UL) % 2 == 1;
  if (cells && millis() >= oledNoteUntil) oledCells(); else oledStatus();
}

// ------------------------------------------------- altoparlante e pulsanti
static QueueHandle_t audioQueue = nullptr;

#if AUDIO_MODE == AUDIO_VOICE
static void audioInit() {
  i2s_config_t c;
  memset(&c, 0, sizeof c);
  c.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  c.sample_rate = VOCE_RATE;
  c.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  c.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;   // la stessa voce su entrambi i canali: volume pieno
  c.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  c.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  c.dma_buf_count = 6;
  c.dma_buf_len = 128;
  c.tx_desc_auto_clear = true;                     // a riposo manda silenzio
  if (i2s_driver_install(I2S_NUM_0, &c, 0, NULL) != ESP_OK) { Serial.println("Audio: I2S non partito"); return; }
  i2s_pin_config_t p;
  memset(&p, 0, sizeof p);
  p.mck_io_num = I2S_PIN_NO_CHANGE;
  p.bck_io_num = PIN_I2S_BCLK;
  p.ws_io_num = PIN_I2S_LRC;
  p.data_out_num = PIN_I2S_DIN;
  p.data_in_num = I2S_PIN_NO_CHANGE;
  i2s_set_pin(I2S_NUM_0, &p);
  i2s_zero_dma_buffer(I2S_NUM_0);
}

// Manda n campioni mono (16 bit) all'amplificatore, ripetuti su sinistra e destra.
static void i2sWriteMono(const int16_t* mono, size_t n) {
  int16_t st[512];
  size_t done = 0;
  while (done < n) {
    size_t chunk = n - done;
    if (chunk > 256) chunk = 256;
    for (size_t k = 0; k < chunk; k++) { st[2 * k] = mono[done + k]; st[2 * k + 1] = mono[done + k]; }
    size_t written = 0;
    i2s_write(I2S_NUM_0, st, chunk * 4, &written, portMAX_DELAY);
    done += chunk;
  }
}

static void playPcm8(const uint8_t* data, uint32_t len) {
  int16_t mono[256];
  for (uint32_t pos = 0; pos < len;) {
    const uint32_t chunk = (len - pos) < 256 ? (len - pos) : 256;
    for (uint32_t k = 0; k < chunk; k++) {
      const int v = (int)pgm_read_byte(data + pos + k) - 128;           // -128..127
      mono[k] = (int16_t)(v * 256 * AUDIO_VOLUME / 100);
    }
    i2sWriteMono(mono, chunk);
    pos += chunk;
  }
}

static void playTone(int freq, int ms) {
  const int n = (int)((uint32_t)VOCE_RATE * ms / 1000);
  const int ramp = VOCE_RATE / 200;                                      // 5 ms dentro e fuori: niente scatti
  int16_t mono[256];
  for (int pos = 0; pos < n;) {
    const int chunk = (n - pos) < 256 ? (n - pos) : 256;
    for (int k = 0; k < chunk; k++) {
      const int idx = pos + k;
      float env = 1.0f;
      if (idx < ramp) env = (float)idx / ramp;
      else if (n - idx < ramp) env = (float)(n - idx) / ramp;
      mono[k] = (int16_t)(sinf(2.0f * 3.14159265f * freq * idx / VOCE_RATE) * 12000.0f * env * AUDIO_VOLUME / 100.0f);
    }
    i2sWriteMono(mono, chunk);
    pos += chunk;
  }
}

static void audioTask(void*) {
  uint8_t id;
  for (;;) {
    if (xQueueReceive(audioQueue, &id, portMAX_DELAY) != pdTRUE) continue;
    switch (id) {
      case SND_T1: playPcm8(VOCE_TANICA_1, VOCE_TANICA_1_LEN); break;
      case SND_T2: playPcm8(VOCE_TANICA_2, VOCE_TANICA_2_LEN); break;
      case SND_T3: playPcm8(VOCE_TANICA_3, VOCE_TANICA_3_LEN); break;
      case SND_T4: playPcm8(VOCE_TANICA_4, VOCE_TANICA_4_LEN); break;
      case SND_VUOTA: playPcm8(VOCE_VUOTA, VOCE_VUOTA_LEN); break;
      case SND_PIENA: playPcm8(VOCE_PIENA, VOCE_PIENA_LEN); break;
      case SND_TICK: playTone(1800, 25); break;
      case SND_OK: playTone(1200, 80); playTone(1800, 110); break;      // due note in salita: fatto
      case SND_ERR: playTone(300, 250); break;                          // nota bassa: non fatto
      case SND_ALARM: for (int k = 0; k < 3; k++) { playTone(2000, 100); playTone(0, 100); } break;   // 3 bip: livello basso
    }
    i2s_zero_dma_buffer(I2S_NUM_0);
  }
}
#else   // AUDIO_DISPLAY: nessun suono, la segnalazione dei pulsanti e' sul display (oledSplash)
static void audioInit() {}
static void audioTask(void*) { vTaskDelete(nullptr); }
#endif

static void sound(SoundId id) {
  Serial.printf("Suono %d\n", (int)id);                    // monitor seriale: si vede che il comando e' partito
#if AUDIO_MODE == AUDIO_VOICE
  if (audioQueue) xQueueSend(audioQueue, &id, 0);
#endif
}

// "Selezione tanica": ogni pressione breve passa alla tanica attiva successiva (alternando) e il display
// mostra il suo livello per LEVEL_SHOW_MS. Tenere premuto SEL BTN_LOCK_HOLD_MS sblocca / blocca vuota e piena.
static void onSelect(uint32_t now) {
  btnLock.used(now);
  const int n = tl::selectStep(selTank, cfg.active, MAX_TANKS, true);
  if (n < 0) { sound(SND_ERR); return; }
  selTank = n;
  oledLevelUntil = now + SPLASH_TANK_MS + LEVEL_SHOW_MS;   // dopo il numero a tutto schermo resta il livello
  char num[4];
  snprintf(num, sizeof num, "%d", n + 1);
  showSplash(num, SPLASH_TANK_MS, false, true);
  sound((SoundId)(SND_T1 + n));
}

// Pressione lunga di SEL: sblocca (2 s di lampeggio veloce dell'azzurro, poi "SBLOCCATO" 3 s) o blocca ("BLOCCATO" 3 s).
static void onLockToggle(uint32_t now) {
  if (btnLock.unlocked) {
    btnLock.unlocked = false;
    btnLock.count = 0;
    showSplash("BLOCCATO", SPLASH_MSG_MS, false, false, 0);
  } else {
    btnLock.unlocked = true;
    btnLock.count = 0;
    btnLock.lastUse = now;
    showSplash("SBLOCCATO", SPLASH_FLASH_MS + SPLASH_MSG_MS, false, false, SPLASH_FLASH_MS);
  }
  oledLevelUntil = 0;
  sound(btnLock.unlocked ? SND_OK : SND_ERR);
}

// "Imposta vuota" / "Imposta piena" tenuti premuti: assegnano 0% o 100% alla tanica scelta.
static void onCalibrate(bool isTare) {
  const int i = selTank;
  const char* err = "";
  if (!calibrate(i, isTare, &err)) { sound(SND_ERR); setNote(err); return; }
  sound(SND_OK);
  sound(isTare ? SND_VUOTA : SND_PIENA);
  showSplash(isTare ? "0%" : "100%", SPLASH_PCT_MS, true, false);
  char b[24];
  snprintf(b, sizeof b, "T%d %s", i + 1, isTare ? "vuota 0%" : "piena 100%");
  setNote(b);
}

static void inputTask(void*) {
  pinMode(PIN_BTN_SEL, INPUT_PULLUP);
  pinMode(PIN_BTN_EMPTY, INPUT_PULLUP);
  pinMode(PIN_BTN_FULL, INPUT_PULLUP);
  tl::Button bSel, bEmpty, bFull;
  bool cdOn = false;                                  // conto alla rovescia di sblocco / blocco in corso
  uint32_t cdStart = 0;
  int cdLast = -1;
  for (;;) {
    const uint32_t now = millis();
    if (selTank < 0 || selTank >= MAX_TANKS || !cfg.active[selTank]) {   // la tanica scelta e' stata disattivata
      const int f = tl::nextActive(MAX_TANKS - 1, cfg.active, MAX_TANKS);
      if (f >= 0) selTank = f;
    }
    const tl::Button::Ev es = bSel.update(digitalRead(PIN_BTN_SEL) == LOW, now, BTN_LOCK_HOLD_MS);
    if (es == tl::Button::RELEASED_SHORT) onSelect(now);          // pressione breve: cambia tanica (al rilascio)
    else if (es == tl::Button::HELD) { cdOn = true; cdStart = now; cdLast = -1; }   // dopo BTN_LOCK_HOLD_MS parte il conto alla rovescia
    if (cdOn) {
      if (!bSel.state) {                                          // rilasciato prima di zero: annulla
        cdOn = false;
        splashUntil = 0;
        oledKick = true;
      } else if (now - cdStart >= BTN_LOCK_COUNTDOWN_MS) {        // zero: sblocca / blocca
        cdOn = false;
        onLockToggle(now);
      } else {
        const int rem = (int)((BTN_LOCK_COUNTDOWN_MS - (now - cdStart) + 999) / 1000);   // 5, 4, 3, 2, 1
        if (rem != cdLast) {
          cdLast = rem;
          char num[4];
          snprintf(num, sizeof num, "%d", rem);
          showSplash(num, BTN_LOCK_COUNTDOWN_MS + 1000, false, false);
          strncpy(splashLabel, btnLock.unlocked ? "BLOCCO TASTI" : "SBLOCCO TASTI", sizeof splashLabel - 1);
          splashLabel[sizeof splashLabel - 1] = 0;
        }
      }
    }
    if (btnLock.tick(now, BTN_LOCK_IDLE_MS)) setNote("Pulsanti bloccati");   // 30 minuti senza usarli
    // Vuota e piena: se sono bloccati le pressioni si ignorano (solo un avviso sul display)
    const tl::Button::Ev e1 = bEmpty.update(digitalRead(PIN_BTN_EMPTY) == LOW, now, BTN_HOLD_MS);
    if (e1 == tl::Button::PRESSED) {
      if (btnLock.unlocked) { btnLock.used(now); sound(SND_TICK); setNote("Tieni premuto: 0%"); }
      else setNote("Bloccato: tieni SEL");
    } else if (e1 == tl::Button::HELD && btnLock.unlocked) { btnLock.used(now); onCalibrate(true); }
    const tl::Button::Ev e2 = bFull.update(digitalRead(PIN_BTN_FULL) == LOW, now, BTN_HOLD_MS);
    if (e2 == tl::Button::PRESSED) {
      if (btnLock.unlocked) { btnLock.used(now); sound(SND_TICK); setNote("Tieni premuto: 100%"); }
      else setNote("Bloccato: tieni SEL");
    } else if (e2 == tl::Button::HELD && btnLock.unlocked) { btnLock.used(now); onCalibrate(false); }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ------------------------------------------------------------------- WiFi
// Reti in ordine di prova: rete 1 e rete 2 di secrets.h, poi quella eventualmente salvata
// dalla pagina di configurazione. Ognuna ha WIFI_TRY_MS per collegarsi, poi si passa alla successiva.
constexpr uint32_t WIFI_TRY_MS = 10000;
constexpr int WIFI_ROUNDS = 3;                      // giri completi prima della rete di configurazione
static String wifiSsid[3], wifiPass[3];
static int wifiCount = 0, wifiIdx = 0;

// Cerca le reti nei dintorni e restituisce la rete nota col segnale migliore (-1 = nessuna in vista).
// Cosi' una rete salvata ma assente (es. quella della sede futura) resta in memoria senza far perdere tempo.
static int wifiBestKnown() {
  WiFi.disconnect();
  const int n = WiFi.scanNetworks();
  int best = -1, bestRssi = -1000;
  for (int k = 0; k < n; k++)
    for (int i = 0; i < wifiCount; i++)
      if (WiFi.SSID(k) == wifiSsid[i] && WiFi.RSSI(k) > bestRssi) { best = i; bestRssi = WiFi.RSSI(k); }
  WiFi.scanDelete();
  Serial.printf("WiFi: scansione, %d reti in vista, %s\n", n < 0 ? 0 : n, best >= 0 ? wifiSsid[best].c_str() : "nessuna nota");
  return best;
}

static void wifiBegin(int i) {
  wifiIdx = i;
  Serial.printf("WiFi: provo %s\n", wifiSsid[i].c_str());
  WiFi.disconnect();
  WiFi.begin(wifiSsid[i].c_str(), wifiPass[i].c_str());
}

static bool connectWifi() {
  WiFi.mode(WIFI_STA);
  // Ricezione: scansione di tutti i canali e scelta del punto di accesso col segnale migliore (utile con ripetitori),
  // banda stretta a 20 MHz (circa 3 dB di sensibilita' in piu' di quella a 40 MHz) e potenza di trasmissione al massimo.
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  WiFi.setSleep(false);                             // senza risparmio energetico del WiFi: la pagina risponde molto piu' in fretta
  WiFi.onEvent([](WiFiEvent_t ev, WiFiEventInfo_t info) {   // monitor seriale: perche' cade il WiFi (motivo 200/201/202/15 = segnale o password)
    if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) Serial.printf("WiFi caduto, motivo %d\n", (int)info.wifi_sta_disconnected.reason);
    if (ev == ARDUINO_EVENT_WIFI_STA_CONNECTED) Serial.printf("WiFi agganciato, canale %d, segnale %d dBm\n", (int)info.wifi_sta_connected.channel, (int)WiFi.RSSI());
  });
  WiFi.setHostname(HOSTNAME);
  WiFi.setAutoReconnect(false);                     // il cambio di rete lo gestiamo noi
  const String saved = prefs.getString("ssid", "");
  if (strlen(WIFI_SSID_1)) { wifiSsid[wifiCount] = WIFI_SSID_1; wifiPass[wifiCount++] = WIFI_PASS_1; }
  if (strlen(WIFI_SSID_2)) { wifiSsid[wifiCount] = WIFI_SSID_2; wifiPass[wifiCount++] = WIFI_PASS_2; }
  if (saved.length()) { wifiSsid[wifiCount] = saved; wifiPass[wifiCount++] = prefs.getString("wpass", ""); }
  Serial.printf("WiFi: %d reti note\n", wifiCount);
  for (int giro = 0; giro < WIFI_ROUNDS; giro++) {
    const int seen = wifiBestKnown();
    for (int i = 0; i < wifiCount; i++) {
      if (seen >= 0 && i != seen) continue;               // si prova solo la rete nota che si vede meglio
      oledLines("G-Studio Tank Level", "Connessione WiFi...", wifiSsid[i].c_str());
      wifiBegin(i);
      const uint32_t t0 = millis();
      while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_TRY_MS) delay(100);
      if (WiFi.status() == WL_CONNECTED) {
        Serial.println("WiFi collegato a " + WiFi.SSID());
        return true;
      }
    }
  }
  return false;
}

// Se il WiFi cade, riprova la stessa rete per 6 s, poi passa alla successiva (senza bloccare).
// Appena si collega spegne la rete di configurazione, se era accesa.
static void wifiKeepAlive() {
  static uint32_t tryStart = 0;
  static bool trying = false;
  if (WiFi.status() == WL_CONNECTED) {
    if (trying) Serial.println("WiFi collegato a " + WiFi.SSID() + " - http://" + WiFi.localIP().toString());
    trying = false;
    if (apActive) { apActive = false; WiFi.softAPdisconnect(true); WiFi.mode(WIFI_STA); }
    return;
  }
  if (wifiCount == 0) return;
  if (!trying || millis() - tryStart >= WIFI_TRY_MS) {
    const bool first = !trying;
    trying = true;
    const int seen = wifiBestKnown();                     // reti assenti saltate; nessuna in vista = giro di tutte
    wifiBegin(seen >= 0 ? seen : first ? wifiIdx : (wifiIdx + 1) % wifiCount);
    tryStart = millis();
  }
}

// Rete di configurazione: serve a inserire SSID e password senza ricompilare.
// Non blocca: la scheda continua a leggere le celle e a riprovare le reti note in sottofondo.
static void setupAccessPoint() {
  Serial.println("WiFi non collegato: rete di configurazione " SETUP_AP_SSID " (http://192.168.4.1/wifi)");
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(SETUP_AP_SSID, SETUP_AP_PASS);
  apActive = true;
  oledLines("WiFi non trovato", "Collegati alla rete:", SETUP_AP_SSID, "poi apri", "192.168.4.1/wifi");
  delay(3000);
}

// ----------------------------------------------- aggiornamento via WiFi (OTA)
// Programma e pagina web si caricano dal PC senza cavo (pio run -e ota). Serve la password di secrets.h.
static void otaSetup() {
#ifdef OTA_PASSWORD
  if (!strlen(OTA_PASSWORD)) return;                  // senza password l'aggiornamento via WiFi resta spento
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.setMdnsEnabled(false);                   // il nome .local lo annuncia gia' il programma
  ArduinoOTA.onStart([] {
    if (ArduinoOTA.getCommand() != U_FLASH) LittleFS.end();   // si riscrive il filesystem
    otaRunning = true;
    oledLines("Aggiornamento WiFi", "Non spegnere");
  });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    static int last = -1;
    const int pc = total ? (int)((uint64_t)done * 100 / total) : 0;
    if (pc / 10 == last) return;                       // ridisegna ogni 10%
    last = pc / 10;
    char b[16];
    snprintf(b, sizeof b, "%d%%", pc);
    oledLines("Aggiornamento WiFi", "Non spegnere", b);
  });
  ArduinoOTA.onError([](ota_error_t e) {
    Serial.printf("OTA: errore %d\n", (int)e);
    LittleFS.begin(true);
    oledLines("Aggiornamento", "non riuscito");
    delay(3000);
    otaRunning = false;
  });
  ArduinoOTA.begin();
#endif
}

// ------------------------------------------------- celle e display in tempo reale
// Processo separato dal ciclo principale: l'invio al foglio Google o a Telegram puo' durare diversi
// secondi e non deve fermare ne' le letture ne' il display.
constexpr uint32_t OLED_REFRESH_MS = 200;

// Invio al foglio Google in un processo a parte (core 0): un invio dura qualche secondo e cosi'
// la pagina della scheda continua a rispondere ogni secondo anche mentre parte. GD_TASK 0 = invio nel ciclo principale.
#ifndef GD_TASK
#define GD_TASK 0
#endif
[[maybe_unused]] static void netTask(void*) {
  for (;;) {
    gdPump();
    vTaskDelay(pdMS_TO_TICKS(250));
  }
}

static void liveTask(void*) {
  uint32_t lastRead = 0, lastOled = 0;
  for (;;) {
    const uint32_t now = millis();
    if (now - lastRead >= 100) { lastRead = now; readSensors(); }
    if (oledKick || now - lastOled >= (now < splashUntil ? 100UL : OLED_REFRESH_MS)) { oledKick = false; lastOled = now; oledTick(); }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ------------------------------------------------------------------- avvio
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\nG-Studio Tank Level");

  screenLock = xSemaphoreCreateMutex();
  fsLock = xSemaphoreCreateRecursiveMutex();
  gdLock = xSemaphoreCreateMutex();
  oled.begin();
  Wire.beginTransmission(0x3C);
  Serial.println(Wire.endTransmission() == 0 ? "OLED trovato a 0x3C" : "OLED non trovato: controlla OLED_SDA e OLED_SCL in config.h");
  oledLines("G-Studio Tank Level", "Avvio...");

  if (!LittleFS.begin(true)) Serial.println("LittleFS: errore");
  prefs.begin("taniche", false);
  webPin = prefs.getString("pin", WEB_PIN_DEFAULT);
  sessionToken = prefs.getString("tok", "");
  if (sessionToken.length() != 32) { sessionToken = newToken(); prefs.putString("tok", sessionToken); }
  bootLastAlive = prefs.getUInt("alive", 0);
  for (int i = 0; i < MAX_TANKS; i++) lastPct[i] = prefs.getFloat((String("lp") + i).c_str(), -1);
  loadConfig();
  loadTanks();
  loadLog();
  for (int i = 0; i < MAX_TANKS; i++) {
    tanks[i].hx.begin(PIN_DT[i], PIN_SCK[i]);
    // La libreria su ESP32 lascia DT senza pull-up: un ingresso senza HX711 resterebbe "in aria"
    // e darebbe numeri a caso. Con il pull-up un HX711 mancante non risulta mai pronto.
    pinMode(PIN_DT[i], INPUT_PULLUP);
  }

  // Altoparlante e pulsanti: partono quando memoria e impostazioni sono pronte.
  audioInit();
  audioQueue = xQueueCreate(8, sizeof(uint8_t));
  xTaskCreate(audioTask, "audio", 6144, nullptr, 1, nullptr);
  xTaskCreate(inputTask, "pulsanti", 6144, nullptr, 2, nullptr);

  if (connectWifi()) {
    Serial.print("Indirizzo: http://");
    Serial.println(WiFi.localIP());
  } else {
    setupAccessPoint();                           // non blocca: si continua a lavorare
  }

  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  MDNS.begin(HOSTNAME);
  otaSetup();

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/status", HTTP_GET, handleStatus);
#if LIVE_STREAM
  server.on("/api/stream", HTTP_GET, handleStream);
#endif
  server.on("/api/config", HTTP_GET, handleConfigGet);
  server.on("/api/config", HTTP_POST, handleConfigPost);
  server.on("/api/tare", HTTP_POST, [] { handleAction(true); });
  server.on("/api/full", HTTP_POST, [] { handleAction(false); });
  server.on("/api/log", HTTP_GET, handleLogGet);
  server.on("/api/log.csv", HTTP_GET, handleLogCsv);
  server.on("/api/log/clear", HTTP_POST, handleLogClear);
  server.on("/api/login", HTTP_POST, handleLogin);
  server.on("/api/password", HTTP_POST, handlePassword);
  server.on("/api/levels", HTTP_GET, [] { streamCsv("/levels.csv"); });
  server.on("/api/events", HTTP_GET, [] { streamCsv("/events.csv"); });
  server.on("/api/logger/clear", HTTP_POST, handleLoggerClear);
  server.on("/api/telegram/test", HTTP_POST, handleTelegramTest);
  server.on("/api/gdrive/test", HTTP_POST, handleGdriveTest);
  server.on("/api/send", HTTP_POST, handleSend);
  server.on("/wifi", HTTP_GET, [] { server.send(200, "text/html", SETUP_PAGE); });
  server.on("/save", HTTP_POST, [] {
    prefs.putString("ssid", server.arg("ssid"));
    prefs.putString("wpass", server.arg("pass"));
    server.send(200, "text/html", "<meta charset=utf-8>Salvato. Riavvio in corso...");
    delay(1500);
    ESP.restart();
  });
  server.onNotFound([] {
    if (server.method() == HTTP_OPTIONS) { sendCors(); server.send(204); return; }   // richiesta preliminare (CORS)
    server.send(404, "text/plain", "Non trovato");
  });
  static const char* wantedHeaders[] = {"X-Token", "If-None-Match"};
  server.collectHeaders(wantedHeaders, 2);
  server.begin();
  xTaskCreatePinnedToCore(liveTask, "display", 8192, nullptr, 1, nullptr, 1);
#if GD_TASK
  xTaskCreatePinnedToCore(netTask, "foglio", 12288, nullptr, 1, nullptr, 0);
#endif
}

void loop() {
  static uint32_t lastSlow = 0;
  server.handleClient();
  ArduinoOTA.handle();
  const uint32_t now = millis();
#if LIVE_STREAM
  { static uint32_t lastStream = 0; if (now - lastStream >= STREAM_CHECK_MS) { lastStream = now; streamTick(); } }
#endif
  if (now - lastSlow >= 2000) { lastSlow = now; slowTick(); loggerTick(); }
  telegramPump();
#if !GD_TASK
  gdPump();
#endif
  wifiKeepAlive();
  static uint32_t lastSerial = 0;
  if (now - lastSerial >= 500) { lastSerial = now; serialCells(); }
}
