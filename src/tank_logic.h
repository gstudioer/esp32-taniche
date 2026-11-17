#pragma once
// Logica pura (senza Arduino): percentuale, allarme di livello minimo e
// registro dei riempimenti. Si prova sul computer con test/test_logic.cpp.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace tl {

constexpr float REFILL_MIN = 8.0f;        // punti di salita per iniziare un riempimento
constexpr uint32_t SETTLE_MS = 6000;      // fermo per questo tempo = riempimento finito
constexpr uint32_t MERGE_MS = 300000;     // riempimenti a riprese entro 5 minuti = uno solo
constexpr float ALARM_HYST = 3.0f;        // l'allarme rientra a soglia + 3 punti

// Livello 0..100 dalla lettura grezza; -1 se la tanica non e' ancora tarata.
inline float percentFromRaw(double raw, long emptyRaw, long fullRaw, bool tared, bool calibrated) {
  if (!tared || !calibrated || fullRaw == emptyRaw) return -1.0f;
  float p = 100.0f * (float)((raw - (double)emptyRaw) / (double)(fullRaw - emptyRaw));
  if (p < 0) p = 0;
  if (p > 100) p = 100;
  return p;
}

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

}  // namespace tl
