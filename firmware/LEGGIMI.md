# Aggiornamento in tempo reale (Server-Sent Events)

Basato sulla versione della cartella Drive del 18/12 (OTA, memoria, invio alle variazioni).
Cambiano 3 file: `src/main.cpp`, `src/config.h`, `data/index.html` (le differenze sono nei file `.diff`).

- La pagina apre una sola connessione `/api/stream`; la scheda manda i livelli appena cambiano e un segno di vita ogni 10 s.
- Se lo stream non parte (3 tentativi) o cade, la pagina torna da sola alle richieste ogni 5 s.
- `LIVE_STREAM 0` in `config.h` lo spegne. `STREAM_MAX_CLIENTS` = quante pagine possono seguire in diretta (2).
- Non compilato con PlatformIO (registro non raggiungibile da qui): provato il pezzo nuovo con un banco di prova e la pagina con un finto server.

Caricamento: `pio run -e ota -t upload` (programma) e `pio run -e ota -t uploadfs` (pagina), oppure via cavo `pio run -t upload` e `pio run -t uploadfs`.
