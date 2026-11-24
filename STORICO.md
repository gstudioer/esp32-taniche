# Storico del progetto G-Studio Tank Level

Cronologia delle scelte e delle modifiche, dalla più recente. (I dati dei livelli registrati dalla scheda non sono qui: stanno nella memoria della scheda e si scaricano dalla pagina, pulsante 📈 → "Esporta livelli".)

## 2026-11-24
- **Scheda ideaspark con OLED**: due reti WiFi (si sceglie quella col segnale migliore, con ripresa automatica), nomi e password in `src/secrets.h` (fuori da GitHub); display con rete, segnale (dBm e barre), minuti e secondi di attività e IP.

## 2026-11-23
- **Kit celle riletto dalle foto dell'annuncio**: il filo **rosso è il centrale**, bianco e nero gli estremi (prima era ipotizzato diverso). Nuovo schema di collegamento (rossi ai pin, giunzioni W1/W2/K1/K2), cella montata 41 × 42,3 × 17,1 mm con la calotta sotto la piastra superiore e il piedino sulla base, HX711 al centro della piastra di base.

## 2026-11-22
- **Copia su Google Drive**: la scheda manda eventi, livelli e riempimenti a un foglio Google tramite uno script Apps Script (`google-apps-script/Code.gs`); coda in `/outbox.csv` se manca internet.
- **Grafico per ogni tanica** nello storico, con marcatori dei riempimenti (● oltre il 10%) e dei rabbocchi (○ tra 3% e 10%). Filtro eventi per periodo (1, 3, 7, 30 giorni, tutti) e per tipo.
- **PIN di accesso** (iniziale 6459) al posto di utente e password; 5 errori = attesa di 60 secondi.
- **Online/offline**: pallino verde/rosso e ultimo livello sempre visibile (memoria del browser). La pagina si può salvare come file sul computer e leggere anche con la scheda spenta.
- **Logger** nella scheda: un punto ogni 15 minuti per tanica, eventi di accensione, allarme, tanica sollevata e rimessa, esportazione CSV.
- **Tanica sollevata** (per riempirla a mano): niente allarme, riempimento registrato dal livello precedente, calibrazione bloccata finché non torna sul piano.
- **Scheda cambiata**: da ESP32-S3 a ESP32 classica (ESP-WROOM-32). Pin: D32/D33, D25/D26, D27/D14, D34/D13.

## 2026-11-17
- Primo caricamento su GitHub: firmware (ESP32-S3, 2 taniche attive e 4 predisposte), pagina web con tanica 3D in scala reale (47 × 33 × 22 cm), allarme di livello minimo, registro dei riempimenti, avvisi Telegram, WiFi con rete di emergenza, ora da NTP.
- Piano di appoggio a 4 celle half-bridge per tanica (kit DIYmalls: 8 celle + 2 HX711 = 2 taniche), schema dei collegamenti e verifica con il multimetro prima di saldare.
- Test della logica sul computer (`test/test_logic.cpp`).

## Scelte di progetto
- 1 HX711 per tanica, montato tra le due piastre insieme alle 4 celle: verso la scatola escono solo 4 fili (VCC, GND, DT, SCK).
- Calibrazione senza pesi: "Imposta vuota (0%)" e "Imposta piena (100%)" per ogni tanica.
- Uso al chiuso, circa 20 °C, alimentazione 5 V ≥ 1 A; HX711 a 3,3 V.

## Non ancora verificato
- Compilazione con PlatformIO e prova su una scheda reale (il firmware è stato controllato solo con test sul computer, stub e simulazione della pagina).
- Soglia di "tanica rimossa" (3% sotto "vuota") e scrittura dei file di log in memoria.
- Schermo OLED della scheda ideaspark: non implementato.
