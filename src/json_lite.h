#pragma once
// Mini lettore/scrittore JSON senza dipendenze, per i pochi campi dell'API.
// Legge solo oggetti "piatti" (campi di primo livello con numeri, booleani,
// stringhe e array di questi tipi): basta per la configurazione.
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace jl {

// Racchiude una stringa tra virgolette, con gli escape necessari.
inline std::string quote(const std::string& s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"':  o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
  }
  return o + "\"";
}

inline const char* skipWs(const char* p) {
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
  return p;
}

// Salta una stringa JSON (p punta alla virgoletta di apertura); restituisce il punto dopo la chiusura.
inline const char* skipString(const char* p) {
  p++;
  while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
  return *p ? p + 1 : p;
}

// Salta un valore qualsiasi e restituisce il puntatore subito dopo.
inline const char* skipValue(const char* p) {
  p = skipWs(p);
  if (*p == '"') return skipString(p);
  if (*p == '[' || *p == '{') {
    char open = *p, close = (open == '[') ? ']' : '}';
    int depth = 0;
    while (*p) {
      if (*p == '"') { p = skipString(p); continue; }
      if (*p == open) depth++;
      else if (*p == close && --depth == 0) return p + 1;
      p++;
    }
    return p;
  }
  while (*p && *p != ',' && *p != ']' && *p != '}' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') p++;
  return p;
}

// Cerca la chiave di primo livello e restituisce il puntatore al suo valore (o nullptr).
inline const char* find(const char* json, const char* key) {
  const char* p = skipWs(json);
  if (*p != '{') return nullptr;
  p++;
  const size_t kl = strlen(key);
  for (;;) {
    p = skipWs(p);
    if (*p != '"') return nullptr;
    const char* ks = p + 1;
    const char* ke = skipString(p);          // dopo la virgoletta di chiusura
    if (ke == p + 1 || *(ke - 1) != '"') return nullptr;
    const bool match = (size_t)(ke - 1 - ks) == kl && strncmp(ks, key, kl) == 0;
    p = skipWs(ke);
    if (*p != ':') return nullptr;
    p = skipWs(p + 1);
    if (match) return p;
    p = skipWs(skipValue(p));
    if (*p == ',') p++; else return nullptr;
  }
}

inline void appendUtf8(std::string& o, unsigned cp) {
  if (cp < 0x80) o += (char)cp;
  else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
  else { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
}

inline bool parseStr(const char* v, std::string& out) {
  if (!v || *v != '"') return false;
  out.clear();
  v++;
  while (*v && *v != '"') {
    if (*v == '\\' && v[1]) {
      v++;
      const char c = *v;
      if (c == 'n') out += '\n';
      else if (c == 't') out += '\t';
      else if (c == 'r') out += '\r';
      else if (c == 'u') {
        unsigned cp = 0; int k = 0;
        for (; k < 4 && v[1 + k]; k++) {
          const char h = v[1 + k];
          cp <<= 4;
          if (h >= '0' && h <= '9') cp |= h - '0';
          else if (h >= 'a' && h <= 'f') cp |= h - 'a' + 10;
          else if (h >= 'A' && h <= 'F') cp |= h - 'A' + 10;
          else break;
        }
        v += k;
        appendUtf8(out, cp);
      } else out += c;                     // \" \\ \/ ecc.
      v++;
    } else out += *v++;
  }
  return *v == '"';
}

inline bool parseBool(const char* v, bool def) {
  if (!v) return def;
  if (strncmp(v, "true", 4) == 0) return true;
  if (strncmp(v, "false", 5) == 0) return false;
  return def;
}

inline double parseNum(const char* v, double def) {
  if (!v) return def;
  char* e = nullptr;
  const double d = strtod(v, &e);
  return e == v ? def : d;
}

// Elenca i valori di un array JSON (puntatori all'inizio di ciascun elemento).
inline int parseArray(const char* v, std::vector<const char*>& items) {
  items.clear();
  if (!v || *v != '[') return -1;
  v = skipWs(v + 1);
  if (*v == ']') return 0;
  for (;;) {
    items.push_back(skipWs(v));
    v = skipWs(skipValue(v));
    if (*v == ',') { v = skipWs(v + 1); continue; }
    break;
  }
  return (int)items.size();
}

// ---- lettori per chiave: aggiornano solo cio' che e' presente ----
inline bool getBool(const char* json, const char* key, bool def) { return parseBool(find(json, key), def); }
inline double getNum(const char* json, const char* key, double def) { return parseNum(find(json, key), def); }
inline bool getStr(const char* json, const char* key, std::string& out) { return parseStr(find(json, key), out); }

inline int getBoolArray(const char* json, const char* key, bool* dst, int n) {
  std::vector<const char*> it; int c = parseArray(find(json, key), it);
  for (int i = 0; i < c && i < n; i++) dst[i] = parseBool(it[i], dst[i]);
  return c < 0 ? 0 : (c < n ? c : n);
}
inline int getIntArray(const char* json, const char* key, int* dst, int n) {
  std::vector<const char*> it; int c = parseArray(find(json, key), it);
  for (int i = 0; i < c && i < n; i++) dst[i] = (int)parseNum(it[i], dst[i]);
  return c < 0 ? 0 : (c < n ? c : n);
}
inline int getFloatArray(const char* json, const char* key, float* dst, int n) {
  std::vector<const char*> it; int c = parseArray(find(json, key), it);
  for (int i = 0; i < c && i < n; i++) dst[i] = (float)parseNum(it[i], dst[i]);
  return c < 0 ? 0 : (c < n ? c : n);
}
// Restituisce quante stringhe ha letto; riempie solo dst[0..count).
inline int getStrArray(const char* json, const char* key, std::string* dst, int n) {
  std::vector<const char*> it; int c = parseArray(find(json, key), it);
  int got = 0;
  for (int i = 0; i < c && i < n; i++) { if (parseStr(it[i], dst[i])) got = i + 1; }
  return got;
}

}  // namespace jl
