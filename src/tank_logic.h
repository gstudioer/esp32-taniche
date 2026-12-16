#pragma once
// Logica pura (senza Arduino): percentuale, allarme di livello minimo e
// registro dei riempimenti.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

// Suoni dei pulsanti: voce (amplificatore) o bip (buzzer passivo).
enum SoundId : uint8_t { SND_T1, SND_T2, SND_T3, SND_T4, SND_VUOTA, SND_PIENA, SND_TICK, SND_OK, SND_ERR, SND_ALARM };

namespace tl {

constexpr float REFILL_MIN = 8.0f;        // punti di salita per iniziare un riempimento
constexpr uint32_t SETTLE_MS = 6000;      // fermo per questo tempo = riempimento finito
constexpr uint32_t MERGE_MS = 300000;     // riempimenti a riprese entro 5 minuti = uno solo
constexpr float ALARM_HYST = 3.0f;        // l'allarme rientra a soglia + 3 punti
constexpr float REMOVED_PCT = 3.0f;       // sotto "vuota" di questi punti = tanica sollevata dal piano

// Livello 0..100 dalla lettura grezza; -1 se la tanica non e' ancora tarata.
inline float percentFromRaw(double raw, long emptyRaw, long fullRaw, bool tared, bool calibrated) {
  if (!tared || !calibrated || fullRaw == emptyRaw) return -1.0f;
  float p = 100.0f * (float)((raw - (double)emptyRaw) / (double)(fullRaw - emptyRaw));
  if (p < 0) p = 0;
  if (p > 100) p = 100;
  return p;
}

// Punto "0% del contenuto" quando e' impostata la tara. emptyRaw e' la lettura a piano senza tanica
// (o con la tanica vuota se la tara e' 0), fullRaw quella a tanica piena; taraPct e' il peso della tanica
// vuota come percentuale dell'intervallo tra le due letture (0..90). Con tara 0 restituisce emptyRaw.
inline long effectiveEmpty(long emptyRaw, long fullRaw, float taraPct) {
  if (taraPct < 0) taraPct = 0;
  if (taraPct > 90) taraPct = 90;
  return emptyRaw + lroundf(taraPct / 100.0f * (float)(fullRaw - emptyRaw));
}

// Vero se la tanica e' stata sollevata dal piano: la lettura scende sotto "vuota"
// di piu' di REMOVED_PCT punti (la piastra da sola pesa meno della tanica vuota).
inline bool tankRemoved(double raw, long emptyRaw, long fullRaw, bool tared, bool calibrated) {
  if (!tared || !calibrated || fullRaw == emptyRaw) return false;
  return 100.0 * (raw - (double)emptyRaw) / (double)(fullRaw - emptyRaw) < -(double)REMOVED_PCT;
}

// Ricorda l'ultimo livello fermo prima che la tanica venga sollevata.
struct Presence {
  bool removed = false;
  float stable = -1, prev = -1;
  // p = livello (-1 se non tarata), rem = tankRemoved(). Restituisce 1 = appena tolta, 2 = appena rimessa.
  int update(float p, bool rem) {
    if (rem) { if (!removed) { removed = true; return 1; } return 0; }
    if (removed) { removed = false; prev = p; return 2; }
    if (p < 0) { prev = -1; stable = -1; return 0; }
    if (prev >= 0 && fabsf(p - prev) < 1.0f) stable = p;
    prev = p;
    return 0;
  }
};

// Allarme con isteresi: update() restituisce true solo nel momento in cui scatta.
struct Alarm {
  bool active = false;
  bool update(bool enabled, float p, float minPct) {
    if (!enabled || p < 0) { active = false; return false; }
    if (!active && p <= minPct) { active = true; return true; }
    if (active && p > minPct + ALARM_HYST) active = false;
    return false;
  }
};

struct RefillEvent { float from = 0, to = 0; };

// Riconosce un riempimento: il livello sale di almeno REFILL_MIN punti e poi resta fermo.
struct RefillTracker {
  bool init = false, rising = false;
  float low = 0, last = 0;
  uint32_t still = 0;
  void reset() { init = false; rising = false; }
  // Riparte dal livello che c'era prima che la tanica fosse tolta (poi riempita a mano).
  void seed(float level, uint32_t nowMs) { init = true; rising = false; low = last = level; still = nowMs; }
  bool update(float p, uint32_t nowMs, RefillEvent& ev) {
    if (p < 0) { reset(); return false; }
    if (!init) { init = true; low = last = p; rising = false; still = nowMs; return false; }
    bool done = false;
    if (!rising) {
      if (p < low) low = p;
      if (p - low >= REFILL_MIN) { rising = true; still = nowMs; }
    } else {
      if (fabsf(p - last) >= 1.0f) still = nowMs;
      if (p < low + REFILL_MIN / 2) { rising = false; low = p; }      // falso allarme: e' tornato giu'
      else if (nowMs - still >= SETTLE_MS) { ev.from = low; ev.to = p; rising = false; low = p; done = true; }
    }
    last = p;
    return done;
  }
};

struct Entry { uint32_t t; uint8_t tank; uint8_t from; uint8_t to; };

class RefillLog {
 public:
  static constexpr size_t MAX = 200;
  std::vector<Entry> e;
  RefillLog() { for (int i = 0; i < 8; i++) { hasLast_[i] = false; lastMs_[i] = 0; } }

  // true = nuova voce; false = unita alla precedente (riempimento fatto a riprese).
  bool add(uint8_t tank, float from, float to, uint32_t epoch, uint32_t nowMs) {
    const uint8_t f = (uint8_t)lroundf(from), t = (uint8_t)lroundf(to);
    if (tank < 8 && hasLast_[tank] && (uint32_t)(nowMs - lastMs_[tank]) < MERGE_MS) {
      for (size_t i = e.size(); i-- > 0;) {
        if (e[i].tank != tank) continue;
        if (fabsf(from - (float)e[i].to) < 3.0f) { e[i].to = t; e[i].t = epoch; lastMs_[tank] = nowMs; return false; }
        break;
      }
    }
    e.push_back({epoch, tank, f, t});
    if (e.size() > MAX) e.erase(e.begin(), e.begin() + (e.size() - MAX));
    if (tank < 8) { hasLast_[tank] = true; lastMs_[tank] = nowMs; }
    return true;
  }
  void clear() { e.clear(); for (int i = 0; i < 8; i++) hasLast_[i] = false; }

  // Persistenza: una riga per voce, "epoch,tanica,da,a".
  std::string toCsv() const {
    std::string s;
    char b[48];
    for (const auto& x : e) { snprintf(b, sizeof b, "%u,%u,%u,%u\n", (unsigned)x.t, x.tank, x.from, x.to); s += b; }
    return s;
  }
  void fromCsv(const char* s) {
    e.clear();
    while (*s) {
      unsigned t, k, f, to;
      if (sscanf(s, "%u,%u,%u,%u", &t, &k, &f, &to) == 4 && k < 8 && f <= 100 && to <= 100)
        e.push_back({t, (uint8_t)k, (uint8_t)f, (uint8_t)to});
      while (*s && *s != '\n') s++;
      if (*s) s++;
    }
    if (e.size() > MAX) e.erase(e.begin(), e.begin() + (e.size() - MAX));
  }

 private:
  bool hasLast_[8];
  uint32_t lastMs_[8];
};

// Segnale WiFi: barre da 0 a 4 e un giudizio a parole (per il display).
inline int signalBars(int rssi) { return rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -75 ? 2 : rssi >= -85 ? 1 : 0; }
inline const char* signalLabel(int rssi) {
  switch (signalBars(rssi)) { case 4: return "ottimo"; case 3: return "buono"; case 2: return "discreto"; case 1: return "debole"; default: return "scarso"; }
}
// Secondi di attivita' -> "12 min 34 s" (i minuti non si fermano a 59).
inline std::string uptimeText(uint64_t s) {
  char b[40];
  snprintf(b, sizeof b, "%llu min %02u s", (unsigned long long)(s / 60), (unsigned)(s % 60));
  return b;
}

// Prossima tanica attiva dopo "cur" (si riparte da capo); -1 se non ce ne sono.
inline int nextActive(int cur, const bool* active, int n) {
  for (int k = 1; k <= n; k++) {
    const int i = (((cur + k) % n) + n) % n;
    if (active[i]) return i;
  }
  return -1;
}

// Pulsante "selezione": se e' passato un po' dall'ultima pressione annuncia la tanica gia' scelta,
// altrimenti passa alla successiva (cosi' due pressioni di fila dicono "Tanica 1", "Tanica 2").
inline int selectStep(int cur, const bool* active, int n, bool advance) {
  if (!advance && cur >= 0 && cur < n && active[cur]) return cur;
  return nextActive(cur, active, n);
}

// Pulsante con antirimbalzo (30 ms) e pressione lunga: update() va chiamato spesso (ogni 10 ms).
struct Button {
  enum Ev { NONE, PRESSED, HELD, RELEASED_SHORT };
  bool state = false, last = false, heldSent = false;
  uint32_t changedMs = 0, pressMs = 0;
  Ev update(bool raw, uint32_t now, uint32_t holdMs) {
    if (raw != last) { last = raw; changedMs = now; }
    if (raw != state && (uint32_t)(now - changedMs) >= 30) {
      state = raw;
      if (state) { pressMs = now; heldSent = false; return PRESSED; }
      return heldSent ? NONE : RELEASED_SHORT;
    }
    if (state && !heldSent && (uint32_t)(now - pressMs) >= holdMs) { heldSent = true; return HELD; }
    return NONE;
  }
};

// Blocco dei pulsanti di calibrazione: all'inizio e dopo un periodo senza uso funziona solo SEL.
// Premendo SEL "need" volte (ognuna entro gapMs dalla precedente) si sbloccano vuota e piena.
// Dopo idleMs senza nessun pulsante tornano bloccati.
struct ButtonLock {
  bool unlocked = false;
  int count = 0;                 // pressioni di SEL di fila mentre e' bloccato
  uint32_t lastSel = 0, lastUse = 0;
  // Pressione di SEL. Restituisce true se QUESTA pressione sblocca.
  bool selPressed(uint32_t now, int need, uint32_t gapMs) {
    if (unlocked) { lastUse = now; return false; }
    if (count > 0 && (uint32_t)(now - lastSel) > gapMs) count = 0;
    count++;
    lastSel = now;
    if (count >= need) { count = 0; unlocked = true; lastUse = now; return true; }
    return false;
  }
  // Uso di un altro pulsante mentre e' sbloccato (rimanda il blocco).
  void used(uint32_t now) { if (unlocked) lastUse = now; }
  // Da chiamare spesso. Restituisce true nel momento in cui torna bloccato.
  bool tick(uint32_t now, uint32_t idleMs) {
    if (unlocked && (uint32_t)(now - lastUse) >= idleMs) { unlocked = false; count = 0; return true; }
    return false;
  }
  // Pressioni gia' fatte verso lo sblocco (0 se sbloccato o se e' passato troppo tempo).
  int progress(uint32_t now, uint32_t gapMs) const {
    return (!unlocked && count > 0 && (uint32_t)(now - lastSel) <= gapMs) ? count : 0;
  }
};

// Sequenza di note per il buzzer passivo (freq 0 = pausa). La tanica N fa N bip,
// "vuota" scende, "piena" sale, l'errore e' una nota bassa che cala.
// Vero se 'hour' (0-23) cade nella fascia di silenzio da fromH a toH (puo' attraversare la mezzanotte).
// fromH == toH vuol dire nessuna fascia di silenzio.
inline bool inQuietHours(int hour, int fromH, int toH) {
  if (fromH == toH) return false;
  return fromH < toH ? (hour >= fromH && hour < toH) : (hour >= fromH || hour < toH);
}

constexpr int BUZZ_MAX_NOTES = 8;
struct Note { uint16_t freq, ms; };
inline int buzzNotes(SoundId id, Note* out) {
  int n = 0;
  auto add = [&](int f, int ms) { out[n].freq = (uint16_t)f; out[n].ms = (uint16_t)ms; n++; };
  switch (id) {
    case SND_T1: case SND_T2: case SND_T3: case SND_T4:
      for (int k = 0; k <= (int)id - (int)SND_T1; k++) { if (k) add(0, 130); add(2600, 140); }
      break;
    case SND_VUOTA: add(2400, 120); add(1700, 120); add(1100, 200); break;
    case SND_PIENA: add(1100, 120); add(1700, 120); add(2400, 200); break;
    case SND_TICK: add(2600, 20); break;
    case SND_OK: add(1200, 80); add(1800, 110); break;
    case SND_ERR: add(700, 220); add(0, 40); add(500, 320); break;
    case SND_ALARM: add(2600, 100); add(0, 100); add(2600, 100); add(0, 100); add(2600, 100); break;   // 3 bip brevi: livello basso
  }
  return n;
}

}  // namespace tl
