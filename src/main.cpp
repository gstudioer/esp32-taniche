// G-Studio Tank Level - ESP32 (ESP-WROOM-32)
// Monitora fino a 4 taniche: ognuna su 4 celle di carico half-bridge + 1 HX711.
// Pagina web protetta da password, livello in %, tara/"pieno", allarme di livello
// minimo, registro dei riempimenti e avvisi su Telegram.
#include <Arduino.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <HX711.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>

#include "config.h"
#include "json_lite.h"
#include "tank_logic.h"

struct Tank {
  HX711 hx;
  double filtered = 0;            // lettura grezza filtrata
  bool hasValue = false;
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
  bool notify = false;             // notifica del browser (solo lato pagina)
  bool tgon = false, tgrefill = true;
  String tgtoken, tgchat;
};

static Tank tanks[MAX_TANKS];
static Config cfg;
static tl::RefillLog refillLog;
static WebServer server(80);
static Preferences prefs;
static String webPass;

// ----------------------------------------------------------------- utilita'
static String jstr(const String& s) { return String(jl::quote(s.c_str()).c_str()); }

static uint32_t epochNow() {
  time_t t = time(nullptr);
  return t > 1700000000 ? (uint32_t)t : 0;      // 0 = ora non ancora sincronizzata
}

static float tankPercent(int i) {
  const Tank& t = tanks[i];
  if (!t.hasValue) return -1;
  return tl::percentFromRaw(t.filtered, t.emptyRaw, t.fullRaw, t.tared, t.calibrated);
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
static String configJson() {
  String s = "{\"active\":[" + boolList(cfg.active) + "],\"names\":[";
  for (int i = 0; i < MAX_TANKS; i++) s += String(i ? "," : "") + jstr(cfg.names[i]);
  s += "],\"aon\":[" + boolList(cfg.aon) + "],\"amin\":[" + intList(cfg.amin) + "],\"cap\":[" + floatList(cfg.cap) + "]";
  s += String(",\"notify\":") + (cfg.notify ? "true" : "false");
  s += String(",\"tgon\":") + (cfg.tgon ? "true" : "false");
  s += String(",\"tgrefill\":") + (cfg.tgrefill ? "true" : "false");
  s += ",\"tgchat\":" + jstr(cfg.tgchat);
  s += String(",\"tgtoken_set\":") + (cfg.tgtoken.length() ? "true" : "false");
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
  for (int i = 0; i < MAX_TANKS; i++) {
    cfg.amin[i] = constrain(cfg.amin[i], 1, 90);
    cfg.cap[i] = constrain(cfg.cap[i], 1.0f, 500.0f);
  }
  bool any = false;
  for (int i = 0; i < MAX_TANKS; i++) any = any || cfg.active[i];
  if (!any) cfg.active[0] = true;                 // serve almeno una tanica attiva
}

static void saveConfig() {
  prefs.putString("cfg", configJson());
  prefs.putString("tgtoken", cfg.tgtoken);
}

static void loadConfig() {
  for (int i = 0; i < MAX_TANKS; i++) cfg.names[i] = "Tanica " + String(i + 1);
  const String s = prefs.getString("cfg", "");
  if (s.length()) applyConfig(s.c_str());
  cfg.tgtoken = prefs.getString("tgtoken", "");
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
static void readSensors() {
  for (int i = 0; i < MAX_TANKS; i++) {
    if (!cfg.active[i]) continue;
    Tank& t = tanks[i];
    if (!t.hx.is_ready()) continue;
    const long raw = t.hx.read();
    t.filtered = t.hasValue ? t.filtered + EMA_ALPHA * (raw - t.filtered) : raw;
    t.hasValue = true;
  }
}

// Ogni 2 s: allarmi di livello minimo e riconoscimento dei riempimenti.
static void slowTick() {
  const uint32_t now = millis();
  for (int i = 0; i < MAX_TANKS; i++) {
    Tank& t = tanks[i];
    if (!cfg.active[i]) { t.alarm.active = false; t.refill.reset(); continue; }
    const float p = tankPercent(i);

    // Tanica sollevata dal piano: niente allarme e niente riempimenti finche' non torna.
    const bool rem = t.hasValue && tl::tankRemoved(t.filtered, t.emptyRaw, t.fullRaw, t.tared, t.calibrated);
    const int pe = t.presence.update(p, rem);
    if (pe == 1) t.refill.reset();
    if (pe == 2 && t.presence.stable >= 0) t.refill.seed(t.presence.stable, now);
    if (rem) { t.alarm.active = false; continue; }

    if (t.alarm.update(cfg.aon[i], p, (float)cfg.amin[i])) {
      queueTelegram("⚠ " + cfg.names[i] + ": livello " + String(p, 0) + "% (soglia " + String(cfg.amin[i]) + "%)");
    }

    tl::RefillEvent ev;
    if (t.refill.update(p, now, ev)) {
      refillLog.add((uint8_t)i, ev.from, ev.to, epochNow(), now);
      saveLog();
      if (cfg.tgrefill) {
        String lit = String((ev.to - ev.from) * cfg.cap[i] / 100.0f, 1);
        lit.replace(".", ",");
        queueTelegram("✅ " + cfg.names[i] + " riempita: " + String(ev.from, 0) + "% → " + String(ev.to, 0) + "% (+" + lit + " L)");
      }
    }
  }
}

// -------------------------------------------------------------- pagine web
static bool auth() {
  if (server.authenticate(WEB_USER, webPass.c_str())) return true;
  server.requestAuthentication(BASIC_AUTH, "G-Studio Tank Level");
  return false;
}

static void sendJson(int code, const String& s) { server.send(code, "application/json", s); }

static void handleRoot() {
  if (!auth()) return;
  File f = LittleFS.open("/index.html", "r");
  if (!f) {
    server.send(500, "text/plain", "index.html mancante: carica il filesystem con 'pio run -t uploadfs'.");
    return;
  }
  server.streamFile(f, "text/html");
  f.close();
}

static void handleStatus() {
  if (!auth()) return;
  String s = "{\"t\":" + String(epochNow()) + ",\"rssi\":" + String(WiFi.RSSI()) + ",\"tanks\":[";
  for (int i = 0; i < MAX_TANKS; i++) {
    const Tank& t = tanks[i];
    float p = cfg.active[i] ? tankPercent(i) : -1.0f;
    const bool rem = cfg.active[i] && t.presence.removed;
    if (rem) p = t.presence.stable;       // mostra l'ultimo livello noto
    s += String(i ? "," : "") + "{\"percent\":" + String(p < 0 ? -1.0f : roundf(p * 10) / 10, 1);
    s += ",\"raw\":" + String((long)t.filtered);
    s += String(",\"removed\":") + (rem ? "true" : "false");
    s += String(",\"tared\":") + (t.tared ? "true" : "false");
    s += String(",\"calibrated\":") + (t.calibrated ? "true" : "false");
    s += String(",\"alarm\":") + ((cfg.aon[i] && t.alarm.active) ? "true" : "false") + "}";
  }
  s += "]}";
  sendJson(200, s);
}

static void handleConfigGet() {
  if (!auth()) return;
  sendJson(200, configJson());
}

static void handleConfigPost() {
  if (!auth()) return;
  const String body = server.arg("plain");
  if (body.length() == 0) { server.send(400, "text/plain", "vuoto"); return; }
  applyConfig(body.c_str());
  saveConfig();
  server.send(200, "text/plain", "ok");
}

// Tara (tanica vuota = 0%) o "pieno" (100%): salva la lettura attuale.
static void handleAction(bool isTare) {
  if (!auth()) return;
  const int i = server.arg("tank").toInt();
  if (i < 0 || i >= MAX_TANKS || !cfg.active[i] || !tanks[i].hasValue) { server.send(400, "text/plain", "errore"); return; }
  Tank& t = tanks[i];
  // Con la tanica sollevata la lettura e' quella della sola piastra: tara e "pieno" sarebbero sbagliati.
  if (t.presence.removed || tl::tankRemoved(t.filtered, t.emptyRaw, t.fullRaw, t.tared, t.calibrated)) {
    server.send(409, "text/plain", "tanica rimossa");
    return;
  }
  if (isTare) { t.emptyRaw = (long)t.filtered; t.tared = true; }
  else        { t.fullRaw = (long)t.filtered; t.calibrated = true; }
  t.refill.reset();                               // tara e "pieno" non sono riempimenti
  saveTank(i);
  server.send(200, "text/plain", "ok");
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

static void handlePassword() {
  if (!auth()) return;
  const String body = server.arg("plain");
  std::string oldp, newp;
  jl::getStr(body.c_str(), "old", oldp);
  jl::getStr(body.c_str(), "new", newp);
  if (String(oldp.c_str()) != webPass) { server.send(403, "text/plain", "password errata"); return; }
  if (newp.size() < 6 || newp.size() > 64) { server.send(400, "text/plain", "da 6 a 64 caratteri"); return; }
  webPass = String(newp.c_str());
  prefs.putString("pw", webPass);
  server.send(200, "text/plain", "ok");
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

static bool connectWifi() {
  const String ssid = prefs.getString("ssid", WIFI_SSID_DEFAULT);
  const String pass = prefs.getString("wpass", WIFI_PASS_DEFAULT);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), pass.c_str());
  Serial.print("WiFi");
  const uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) { delay(500); Serial.print("."); }
  Serial.println();
  return WiFi.status() == WL_CONNECTED;
}

// Rete di configurazione: serve a inserire SSID e password senza ricompilare.
static void setupAccessPoint() {
  Serial.println("WiFi non collegato: rete di configurazione " SETUP_AP_SSID);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(SETUP_AP_SSID, SETUP_AP_PASS);
  server.on("/", HTTP_GET, [] { server.send(200, "text/html", SETUP_PAGE); });
  server.on("/save", HTTP_POST, [] {
    prefs.putString("ssid", server.arg("ssid"));
    prefs.putString("wpass", server.arg("pass"));
    server.send(200, "text/html", "<meta charset=utf-8>Salvato. Riavvio in corso...");
    delay(1500);
    ESP.restart();
  });
  server.begin();
  for (;;) { server.handleClient(); delay(2); }
}

// ------------------------------------------------------------------- avvio
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\nG-Studio Tank Level");

  if (!LittleFS.begin(true)) Serial.println("LittleFS: errore");
  prefs.begin("taniche", false);
  webPass = prefs.getString("pw", WEB_PASS_DEFAULT);
  loadConfig();
  loadTanks();
  loadLog();
  for (int i = 0; i < MAX_TANKS; i++) tanks[i].hx.begin(PIN_DT[i], PIN_SCK[i]);

  if (!connectWifi()) setupAccessPoint();         // non ritorna
  Serial.print("Indirizzo: http://");
  Serial.println(WiFi.localIP());

  configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  MDNS.begin(HOSTNAME);

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/config", HTTP_GET, handleConfigGet);
  server.on("/api/config", HTTP_POST, handleConfigPost);
  server.on("/api/tare", HTTP_POST, [] { handleAction(true); });
  server.on("/api/full", HTTP_POST, [] { handleAction(false); });
  server.on("/api/log", HTTP_GET, handleLogGet);
  server.on("/api/log.csv", HTTP_GET, handleLogCsv);
  server.on("/api/log/clear", HTTP_POST, handleLogClear);
  server.on("/api/password", HTTP_POST, handlePassword);
  server.on("/api/telegram/test", HTTP_POST, handleTelegramTest);
  server.onNotFound([] { server.send(404, "text/plain", "Non trovato"); });
  server.begin();
}

void loop() {
  static uint32_t lastRead = 0, lastSlow = 0;
  server.handleClient();
  const uint32_t now = millis();
  if (now - lastRead >= 100) { lastRead = now; readSensors(); }
  if (now - lastSlow >= 2000) { lastSlow = now; slowTick(); }
  telegramPump();
}
