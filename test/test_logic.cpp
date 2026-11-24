// Prove sul computer della logica pura:   g++ -std=c++17 -Wall -Wextra -Isrc test/test_logic.cpp -o /tmp/test_logic && /tmp/test_logic
#include <assert.h>
#include <stdio.h>
#include "json_lite.h"
#include "tank_logic.h"

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FALLITO riga %d: %s\n", __LINE__, #c); fails++; } } while (0)

// Passa una sequenza di livelli (uno ogni 2 s) e raccoglie i riempimenti finiti.
static std::vector<tl::RefillEvent> run(const std::vector<float>& seq, uint32_t t0 = 0) {
  tl::RefillTracker tr; std::vector<tl::RefillEvent> out; uint32_t t = t0;
  for (float p : seq) { tl::RefillEvent ev; if (tr.update(p, t, ev)) out.push_back(ev); t += 2000; }
  return out;
}

int main() {
  // ---- percentuale ----
  CHECK(tl::percentFromRaw(0, 0, 0, false, false) == -1.0f);
  CHECK(tl::percentFromRaw(50, 0, 100, true, false) == -1.0f);
  CHECK(tl::percentFromRaw(5, 5, 5, true, true) == -1.0f);               // vuoto = pieno: non valido
  CHECK(fabsf(tl::percentFromRaw(50, 0, 100, true, true) - 50.0f) < 1e-4);
  CHECK(fabsf(tl::percentFromRaw(-182340, -300000, -100000, true, true) - 58.83f) < 0.01f);  // celle con verso negativo
  CHECK(tl::percentFromRaw(150, 0, 100, true, true) == 100.0f);          // limitata a 100
  CHECK(tl::percentFromRaw(-20, 0, 100, true, true) == 0.0f);            // e a 0

  // ---- allarme con isteresi ----
  { tl::Alarm a;
    CHECK(!a.update(true, 50, 15) && !a.active);
    CHECK(a.update(true, 15, 15) && a.active);                           // scatta una volta sola
    CHECK(!a.update(true, 10, 15) && a.active);
    CHECK(!a.update(true, 17, 15) && a.active);                          // entro l'isteresi resta acceso
    CHECK(!a.update(true, 19, 15) && !a.active);                         // rientra oltre soglia + 3
    CHECK(a.update(true, 12, 15));                                       // puo' scattare di nuovo
    CHECK(!a.update(false, 5, 15) && !a.active);                         // disattivato
    CHECK(!a.update(true, -1, 15) && !a.active);                         // non tarata: nessun allarme
  }

  // ---- riempimento rapido ----
  { auto r = run({30, 30, 31, 45, 70, 95, 100, 100, 100, 100});
    CHECK(r.size() == 1 && r[0].from == 30 && r[0].to == 100); }
  // ---- salita piccola: nessun riempimento ----
  { auto r = run({20, 20, 24, 26, 27, 27, 27, 27, 27, 27, 27}); CHECK(r.empty()); }
  // ---- consumo normale: nessun riempimento ----
  { auto r = run({80, 79, 78, 77, 76, 75, 74, 73, 72, 71, 70, 69, 68}); CHECK(r.empty()); }
  // ---- falso allarme: sale e ritorna ----
  { auto r = run({10, 10, 20, 12, 12, 12, 12, 12, 12, 12}); CHECK(r.empty()); }
  // ---- rumore +-1 non e' un riempimento ----
  { auto r = run({50, 51, 50, 49, 50, 51, 50, 49, 50, 51, 50}); CHECK(r.empty()); }
  // ---- non tarata: azzera lo stato ----
  { tl::RefillTracker tr; tl::RefillEvent ev;
    tr.update(10, 0, ev); tr.update(40, 2000, ev); CHECK(tr.rising);
    tr.update(-1, 4000, ev); CHECK(!tr.rising && !tr.init); }

  // ---- riempimento a due riprese: una sola voce nel registro ----
  { auto r = run({10, 10, 25, 40, 40, 40, 40, 40, 40, 55, 70, 70, 70, 70, 70, 70});
    CHECK(r.size() == 2);
    tl::RefillLog log; uint32_t t = 0;
    for (auto& ev : r) { log.add(0, ev.from, ev.to, 1000 + t, t); t += 10000; }
    CHECK(log.e.size() == 1 && log.e[0].from == 10 && log.e[0].to == 70); }
  // ---- riempimenti lontani nel tempo o di taniche diverse: voci separate ----
  { tl::RefillLog log;
    log.add(0, 10, 100, 1, 0);
    log.add(1, 10, 100, 2, 1000);                                        // altra tanica
    log.add(0, 20, 100, 3, tl::MERGE_MS + 5000);                         // dopo piu' di 5 minuti
    CHECK(log.e.size() == 3);
    log.add(0, 40, 90, 4, tl::MERGE_MS + 6000);                          // parte da 40: non e' il seguito di 100
    CHECK(log.e.size() == 4); }
  // ---- limite del registro ----
  { tl::RefillLog log;
    for (int i = 0; i < 250; i++) log.add(0, 5, 100, i, (uint32_t)i * 400000u);
    CHECK(log.e.size() == tl::RefillLog::MAX && log.e.front().t == 50 && log.e.back().t == 249); }
  // ---- salvataggio e lettura ----
  { tl::RefillLog a; a.add(0, 8, 100, 1700000100, 0); a.add(1, 12, 95, 1700000200, 500000);
    tl::RefillLog b; b.fromCsv(a.toCsv().c_str());
    CHECK(b.e.size() == 2 && b.e[1].tank == 1 && b.e[1].to == 95 && b.e[0].t == 1700000100u);
    b.fromCsv("1,0,5,100\nrubbish\n2,9,5,100\n3,1,50,60\n");             // righe errate scartate
    CHECK(b.e.size() == 2 && b.e[0].t == 1 && b.e[1].t == 3); }

  // ---- tanica sollevata dal piano ----
  CHECK(!tl::tankRemoved(50, 0, 100, true, true));
  CHECK(!tl::tankRemoved(-2, 0, 100, true, true));                       // rumore sotto lo zero: ancora presente
  CHECK(tl::tankRemoved(-5, 0, 100, true, true));
  CHECK(tl::tankRemoved(-310000, -300000, -100000, true, true));  // celle con verso negativo
  CHECK(!tl::tankRemoved(-299000, -300000, -100000, true, true));
  CHECK(!tl::tankRemoved(-5, 0, 100, false, true) && !tl::tankRemoved(-5, 0, 0, true, true));
  { tl::Presence pr; tl::RefillTracker tr; tl::RefillEvent ev; uint32_t t = 0; bool ok = false;
    // tanica ferma al 20%, poi sollevata (letture in discesa), poi rimessa piena all'85%
    for (int i = 0; i < 4; i++) { pr.update(20, false); tr.update(20, t, ev); t += 2000; }
    CHECK(pr.stable == 20.0f);
    CHECK(pr.update(8, false) == 0);                                     // discesa intermedia: non diventa "fermo"
    CHECK(pr.update(0, true) == 1 && pr.removed); tr.reset();
    CHECK(pr.update(0, true) == 0);
    CHECK(pr.update(85, false) == 2 && !pr.removed && pr.stable == 20.0f);
    tr.seed(pr.stable, t);
    for (int i = 0; i < 6 && !ok; i++) { ok = tr.update(85, t, ev); t += 2000; }
    CHECK(ok && ev.from == 20.0f && ev.to == 85.0f);                     // registro: dal 20%, non dallo 0%
    tl::Presence q; CHECK(q.update(-1, false) == 0 && q.stable == -1.0f); }

  // ---- display: segnale WiFi e tempo di attivita' ----
  CHECK(tl::signalBars(-40) == 4 && tl::signalBars(-55) == 4 && tl::signalBars(-56) == 3 && tl::signalBars(-67) == 3);
  CHECK(tl::signalBars(-70) == 2 && tl::signalBars(-80) == 1 && tl::signalBars(-90) == 0);
  CHECK(std::string(tl::signalLabel(-50)) == "ottimo" && std::string(tl::signalLabel(-90)) == "scarso");
  CHECK(tl::uptimeText(0) == "0 min 00 s" && tl::uptimeText(59) == "0 min 59 s" && tl::uptimeText(60) == "1 min 00 s");
  CHECK(tl::uptimeText(754) == "12 min 34 s" && tl::uptimeText(7507) == "125 min 07 s");
  CHECK(tl::uptimeText(86400ULL * 60) == "86400 min 00 s");                  // 60 giorni: nessun overflow

  // ---- JSON ----
  { const char* j = " { \"active\" : [true,false , true], \"names\":[\"Tanica A\",\"Ba\\\"gno\\n\",\"\\u00e8\\u20ac\"], "
                    "\"amin\":[15, 20.5,5], \"cap\":[20,25.5], \"notify\":true, \"tgchat\":\"-100123\", \"x\":{\"a\":[1,2,{\"b\":\"]\"}]}, \"tgon\":false }";
    bool act[4] = {false, true, false, true};
    CHECK(jl::getBoolArray(j, "active", act, 4) == 3);
    CHECK(act[0] && !act[1] && act[2] && act[3]);                        // il quarto non c'e': resta com'era
    std::string n[4]; n[3] = "old";
    CHECK(jl::getStrArray(j, "names", n, 4) == 3);
    CHECK(n[0] == "Tanica A" && n[1] == "Ba\"gno\n" && n[2] == "\xC3\xA8\xE2\x82\xAC" && n[3] == "old");
    int mn[4] = {1, 1, 1, 1}; jl::getIntArray(j, "amin", mn, 4);
    CHECK(mn[0] == 15 && mn[1] == 20 && mn[2] == 5 && mn[3] == 1);
    float cap[4] = {1, 1, 1, 1}; jl::getFloatArray(j, "cap", cap, 4);
    CHECK(cap[0] == 20.0f && cap[1] == 25.5f && cap[2] == 1.0f);
    CHECK(jl::getBool(j, "notify", false) && !jl::getBool(j, "tgon", true) && jl::getBool(j, "manca", true));
    std::string s; CHECK(jl::getStr(j, "tgchat", s) && s == "-100123"); CHECK(!jl::getStr(j, "manca", s));
    CHECK(jl::getNum(j, "manca", 7) == 7.0);
    CHECK(jl::find(j, "a") == nullptr);                                  // non cerca nei livelli interni
    CHECK(jl::find("", "k") == nullptr && jl::find("[1]", "k") == nullptr && jl::find("{\"k\":", "k") != nullptr);
    CHECK(jl::quote("a\"b\\c\n\x01") == "\"a\\\"b\\\\c\\n\\u0001\""); }

  if (fails) { printf("%d prove FALLITE\n", fails); return 1; }
  printf("tutte le prove superate\n");
  return 0;
}
