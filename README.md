# G-Studio Tank Level (ESP32)

Monitora fino a **4 taniche d'acqua** (ora 2 attive): ogni tanica sta su un piano con **4 celle di carico half-bridge** collegate a **1 HX711**. Pagina web protetta da PIN con livello in %, tara e "pieno", allarme di livello minimo, registro dei riempimenti e avvisi su Telegram.

## Cosa serve
- 1 × ESP32 classica (ESP-WROOM-32, es. DevKit o ideaspark con OLED), alimentata a 5 V / almeno 1 A con un buon alimentatore USB
- 1 kit DIYmalls (8 celle + 2 HX711) = 2 taniche
- Rete WiFi a 2,4 GHz

## Collegamenti
**Celle del kit** (dalle immagini dell'annuncio): 50 kg, 1 mV/V, alimentazione 3-10 V, tre fili con **rosso = centrale** e bianco/nero = estremi; montate misurano 41 × 42,3 mm e sono alte 17,1 mm (calotta con staffa sotto la piastra superiore, piedino sulla piastra di base). Il collegamento delle 4 celle all'HX711 (fili rossi ai pin, giunzioni W1/W2/K1/K2) è in `piano-4-celle.html`.

HX711 alimentati a **3,3 V** dal pin 3V3 dell'ESP32 (mai a 5 V: l'uscita DT arriverebbe a 5 V). Lo schema delle celle (`piano-4-celle.html`) è nella cartella Drive `LoggerTaniche`.

| Tanica | HX711 DT | HX711 SCK | Stato |
|---|---|---|---|
| 1 | GPIO32 | GPIO33 | attiva |
| 2 | GPIO25 | GPIO26 | attiva |
| 3 | GPIO16 | GPIO17 | predisposta |
| 4 | GPIO5 | GPIO4 | predisposta |

I pin si cambiano in `src/config.h`. Evita 6-11 (flash), 0/2/12/15 (avvio), 1/3 (seriale) e 21/22 (OLED della ideaspark). Altri pin in uso: pulsanti 27, 14, 13 e buzzer 23 (con l'amplificatore: 18, 19, 23). L'HX711 sta sulla piastra, tra le due piastre insieme alle 4 celle: verso la scatola vanno 4 fili (VCC, GND, DT, SCK).

**Tanica sollevata:** se la togli dal piano per riempirla, la lettura scende sotto "vuota" di oltre il 3%: la pagina mostra "tanica rimossa", l'allarme si sospende e, quando la rimetti, il riempimento si registra dal livello che c'era prima di sollevarla. Finché è sollevata, i pulsanti "Imposta vuota" e "Imposta piena" sono disattivati (il firmware rifiuta anche la richiesta).

## Installazione (VS Code + PlatformIO)
1. Apri questa cartella in VS Code con l'estensione PlatformIO.
2. Copia `src/secrets.example.h` in `src/secrets.h` e scrivi le tue reti WiFi (fino a due; puoi anche saltare: vedi "WiFi" sotto). `secrets.h` non va su GitHub.
3. Carica il programma: `pio run -t upload`
4. Carica la pagina web: `pio run -t uploadfs`
5. Apri il monitor seriale (`pio device monitor`) per leggere l'indirizzo, poi vai su `http://taniche.local` oppure all'indirizzo IP indicato.

Accesso: schermata con **PIN** (iniziale `6459`, definito in `src/config.h`). Si cambia da Impostazioni (4-8 cifre) e il nuovo PIN resta salvato nella scheda. Dopo 5 errori di fila si aspetta 60 secondi. Il PIN viaggia in chiaro sulla rete di casa (HTTP): protegge da chi capita sulla pagina, non da chi ascolta la rete.

Per programmare serve un cavo micro-USB **dati** (non di sola ricarica). Se la scheda non si carica, tieni premuto BOOT mentre parte il caricamento.

## WiFi
La scheda conosce fino a **due reti** (in `src/secrets.h`, più una eventuale salvata dalla pagina di configurazione) e le prova **in ordine**: la rete 1 per 6 secondi, poi la rete 2 per 6 secondi, e così via. Se il WiFi cade, riprende lo stesso giro senza fermare le letture.
Se dopo 3 giri (circa 36 secondi) non si è collegata, la scheda **continua a lavorare** (celle, display, seriale, pulsanti) e accende anche la rete **GStudio-Tank-Setup** (password `tank1234`), mentre in sottofondo riprova le reti note. Collegati a quella rete, apri `http://192.168.4.1/wifi`, inserisci SSID e password e salva: si riavvia e si collega. Appena trova una rete nota, la rete di configurazione si spegne da sola.

## Uso
- **Tara e "pieno"**: a tanica vuota premi *Imposta vuota (0%)*, poi riempi e premi *Imposta piena (100%)*. Non servono pesi di taratura.
- **Tara della tanica (Impostazioni → Tara):** valore in % per ogni tanica, da 0 a 60, che indica il **peso della tanica vuota** in percentuale del peso a tanica piena (più la tara è alta, più la tanica pesa rispetto al contenuto). Con la tara impostata la percentuale è **solo quella del contenuto**: 0% = tanica vuota, 100% = tanica piena. In questo caso "Imposta vuota" si fa a **piano senza tanica** e "Imposta piena" a tanica piena; il programma calcola da solo il punto di tanica vuota (`vuota + tara% × (piena − vuota)`). Esempio: piano 1000, piena 11000, tara 10% → tanica vuota a 2000. Con tara 0 non cambia niente rispetto a prima (si imposta "vuota" con la tanica vuota sul piano). Con la tara sotto circa 4% la scheda non riconosce più con certezza una tanica sollevata dal piano.
- **Impostazioni (⚙)**: attiva da 1 a 4 taniche, nomi, **allarme di livello minimo** (con isteresi di 3 punti), capacità in litri, avvisi Telegram, registro e cambio password. Tutto è salvato sull'ESP32.
- **Registro riempimenti**: lo tiene l'ESP32, anche a pagina chiusa. Un riempimento è una salita di almeno 8 punti seguita da 6 secondi di livello fermo; se riempi a più riprese entro 5 minuti la voce è una sola. Tara e "pieno" non vengono contati. Si esporta in CSV (`/api/log.csv`). Le ore arrivano da internet (NTP, fuso Italia): fino alla sincronizzazione compare "ora n/d".

## Telegram (avvisi anche a pagina chiusa)
1. Su Telegram scrivi a **@BotFather**, invia `/newbot` e segui le istruzioni: ti dà il **token**.
2. Scrivi un messaggio al tuo bot, poi apri `https://api.telegram.org/bot<TOKEN>/getUpdates`: nel risultato trovi `"chat":{"id":...}`, che è il **Chat ID** (per un gruppo ha il segno meno).
3. In Impostazioni inserisci token e Chat ID, attiva gli avvisi e premi *Invia messaggio di prova*.

Nota di sicurezza: il token resta sull'ESP32 e non viene mai rimandato alla pagina. La connessione a Telegram è cifrata ma **non verifica il certificato** (`setInsecure`), per non dover aggiornare certificati: va bene per una rete domestica.

## File
- `src/main.cpp`: programma principale (WiFi, server web, API, HX711, Telegram)
- `src/tank_logic.h`: percentuale, allarme e registro dei riempimenti (logica pura)
- `src/json_lite.h`: piccolo lettore JSON, senza librerie esterne
- `src/config.h`: pin, display, fuso orario; `src/secrets.example.h`: modello per le reti WiFi (copialo in `src/secrets.h`)
- `data/index.html`: pagina web (si carica con `uploadfs`)
- `platformio.ini`: scheda ESP32 (esp32dev) e librerie

Schemi, anteprima della pagina, prove sul computer, script Google (`Code.gs`) e storico del progetto non sono più qui: restano nella cartella Drive `LoggerTaniche` e nella cronologia di questo repository.


## Cosa è stato verificato e cosa no
Verificato: la logica (percentuale, allarme, riempimenti, JSON) con le prove sopra; la pagina contro un server che imita l'API; la sintassi di `main.cpp` contro uno stub di Arduino.
**Non verificato**: la compilazione con PlatformIO sulla tua ESP32, l'hardware vero e Telegram. Alla prima compilazione potrebbe servire qualche piccolo aggiustamento; se compare un errore, mandamelo.

## Problemi comuni
- *"index.html mancante"*: non hai eseguito `pio run -t uploadfs`.
- *Letture che oscillano*: alimentatore scadente, cavi lunghi o piano non rigido; aggiungi 100 µF + 100 nF vicino all'HX711.
- *Un angolo del piano fa variare `raw` al contrario*: scambia rosso e nero di quella cella.
- *Tanica 3 o 4 non risponde*: servono altre 4 celle e un HX711 sui pin della tabella.


## Online / offline e logger
- **Pallino verde/rosso** sotto il titolo: verde = la scheda risponde, rosso = offline. Da offline la pagina continua a mostrare **l'ultimo livello** di ogni tanica con l'ora dell'ultimo dato (lo ricorda il browser).
- **Se la pagina è già aperta** quando togli corrente, resta aperta e passa a "Offline" dopo pochi secondi.
- **Se la scheda è spenta e la pagina non è aperta** non può caricarsi dalla scheda. Per vedere l'ultimo livello anche in quel caso, salva `data/index.html` sul computer o sul telefono e aprilo da lì: in Impostazioni scrivi l'indirizzo della scheda (default `http://taniche.local`).
- **Alla riaccensione** la scheda mostra subito l'ultimo livello salvato (segnato "dato memorizzato") finché non ha una lettura nuova.
- **Logger** (pulsante 📈): un punto ogni 15 minuti per tanica (circa 3 settimane di storia), grafico di 24 ore / 7 giorni / tutto, ed elenco di eventi: scheda accesa (con l'ora dell'ultimo segno di vita, quindi quanto è mancata la corrente), allarmi, tanica sollevata e rimessa. Si esporta in CSV. I file sono nella memoria della scheda (`/levels.csv`, `/events.csv`) e si accorciano da soli. L'ora esatta arriva da internet (NTP): senza rete non si scrive il log.
- L'ultimo segno di vita si salva ogni 5 minuti: la durata di uno spegnimento ha quindi un'imprecisione di pochi minuti.
- **Riempimenti riconosciuti dal livello:** quando il livello sale è stata aggiunta acqua. Una salita **oltre il 10%** è un *riempimento* (● sul grafico), tra il **3% e il 10%** un *rabbocco* (○), meno del 3% si ignora come rumore. Compaiono nell'elenco eventi con livello prima/dopo e litri stimati. Il filtro dell'elenco sceglie il periodo (1, 3, 7, 30 giorni o tutti) e il tipo (tutti, solo riempimenti, allarmi e accensioni). L'ora è quella del campione (±15 min); il registro dei riempimenti della scheda resta separato e preciso. Le soglie sono `FILL_PCT` e `TOP_PCT` in `data/index.html`.

## Copia su Google Drive (consigliata)
I dati del logger stanno nella memoria della scheda e si perdono se la scheda si rompe o se ricarichi il filesystem. Per tenerli al sicuro, la scheda li manda a un **foglio Google** tramite uno **script Apps Script**:

1. Il foglio **"G-Studio Tank Level - Storico"** è già nella cartella Drive del progetto.
2. Aprilo, poi **Estensioni → Apps Script**, incolla `Code.gs` (si trova nella cartella Drive `LoggerTaniche`) e cambia `CHIAVE` con una frase lunga e casuale.
3. **Distribuisci → Nuova distribuzione → App web**, "Esegui come: Io", "Chi ha accesso: Chiunque". Autorizza.
4. Nella pagina: Impostazioni → *Copia su Google Drive*: spunta la casella, incolla l'indirizzo dell'app web (finisce con `/exec`) e la stessa chiave, poi **Invia riga di prova**: nella scheda *Eventi* del foglio compare "Prova di collegamento".

Lo script crea i fogli **Eventi** (accensioni, allarmi, tanica sollevata/rimessa), **Livelli** (un punto ogni 15 minuti) e **Riempimenti** (precisi, con litri). Se manca internet o lo script non risponde, le righe restano in `/outbox.csv` sulla scheda (fino a circa 24 KB) e partono appena possibile: una riga esce dal file solo quando lo script risponde "ok". Riprova ogni 30 secondi, poi ogni 1, 2, 4, 8, 16 minuti. Un gruppo rimandato non crea doppioni nel foglio.

Sicurezza: la scheda manda i dati solo a indirizzi `https://script.google.com/macros/s/…`, e lo script rifiuta chi non conosce la chiave. Indirizzo e chiave restano nella scheda e non tornano mai alla pagina. Come per Telegram, la scheda non verifica il certificato (`setInsecure()`): proteggi la chiave come una password.

## Precisione attesa
L'annuncio dà per ogni cella da 50 kg ripetibilità, isteresi e non linearità di 0,3% del fondo scala (fino a circa 150 g per cella). Su una tanica da circa 21 kg il livello può oscillare di qualche punto percentuale, soprattutto subito dopo aver appoggiato la tanica. Se dopo il collaudo compaiono "rabbocchi" finti nel grafico, alza `TOP_PCT` in `data/index.html` (per esempio a 5).

## Letture in tempo reale (monitor seriale)
Con la scheda collegata al PC via USB, `pio device monitor` mostra ogni mezzo secondo una riga per le taniche attive, per esempio `T1 raw=123456 45%  T2 raw=98765 80%`: lettura grezza (filtrata) dell'HX711 e livello. Non dipende dal WiFi ed è il modo più rapido per controllare le celle mentre carichi o scarichi il piano.

## Display OLED (scheda ideaspark)
Il display da 0,96" (SSD1306, I2C) mostra ogni secondo: **nome della rete collegata**, **segnale** in dBm con 4 barre, **minuti e secondi di attività** dall'accensione (i minuti non si fermano a 59: "125 min 07 s") e l'indirizzo IP. Durante l'avvio scrive "Connessione WiFi..." e, se non trova nessuna rete, le istruzioni per la rete di configurazione.
- Pin del display: `OLED_SDA = 21` e `OLED_SCL = 22` in `src/config.h` (**verificati** con una scansione I2C sulla scheda: il display risponde a 0x3C solo su questi pin). Se resta spento, guarda nel monitor seriale la riga "OLED trovato a 0x3C" oppure "OLED non trovato".
- **Due schermate che si alternano ogni 5 secondi:** stato (rete, segnale, tempo di attività, IP) e **celle** (schermo diviso a metà, una tanica per lato: livello in %, lettura grezza dell'HX711 e litri stimati). Quando premi un pulsante resta la schermata di stato con il messaggio.
- Barre: 4 con segnale ≥ -55 dBm, 3 fino a -67, 2 fino a -75, 1 fino a -85.
- Libreria: `olikraus/U8g2` (si installa da sola con PlatformIO). Se il display fosse un SH1106 al posto dell'SSD1306, cambia la riga `U8G2_SSD1306_128X64_NONAME_F_HW_I2C` in `src/main.cpp` con `U8G2_SH1106_128X64_NONAME_F_HW_I2C`.

## Buzzer (o altoparlante) e pulsanti
Tre pulsanti e un buzzer permettono di calibrare senza aprire la pagina. Il suono si sceglie in `src/config.h` con `AUDIO_MODE`: `AUDIO_BUZZER` (predefinito, bip) oppure `AUDIO_VOICE` (frasi parlate, serve un amplificatore I2S).

### Con il buzzer (predefinito)
**Pezzi:** 3 pulsanti normalmente aperti (da pannello o a due fili) e 1 **buzzer passivo** da 3,3 V (senza oscillatore interno: la scheda sceglie la nota). Un buzzer **attivo** suona solo a una nota fissa e i suoni "sale/scende" non si distinguono; un buzzer a 5 V non va collegato direttamente al pin (servirebbe un transistor).

| Funzione | Pin ESP32 | Collegamento |
|---|---|---|
| Selezione tanica | GPIO27 | un contatto al pin, l'altro a GND |
| Imposta vuota (0%) | GPIO14 | un contatto al pin, l'altro a GND |
| Imposta piena (100%) | GPIO13 | un contatto al pin, l'altro a GND |
| Buzzer + | GPIO23 | filo `+` (spesso segnato sul buzzer) |
| Buzzer − | GND | massa comune |

**Segnali sonori**
- **Blocco dei pulsanti:** all'accensione, e dopo **30 minuti senza usare nessun pulsante**, funziona **solo SEL**. Imposta vuota (D14) e Imposta piena (D13) sono ignorati: se li premi il display scrive "Bloccato: 5x SEL". Per sbloccarli premi **SEL 5 volte di fila** (al massimo 2 secondi tra una pressione e l'altra): il display mostra "Sblocco 3/5" e al quinto tocco "Pulsanti sbloccati", con due note di conferma. Ogni uso di un pulsante rimanda il blocco di altri 30 minuti. Si cambia in `src/config.h`: `BTN_UNLOCK_PRESSES`, `BTN_UNLOCK_GAP_MS`, `BTN_LOCK_IDLE_MS`.
- **SEL (sempre attivo):** ogni pressione breve passa alla tanica **attiva** successiva, **alternando** (T1, T2, T1, ...). Il buzzer fa tanti bip quanto è il numero della tanica scelta (1 bip = tanica 1, 2 bip = tanica 2) e il display mostra per **10 secondi** il livello in percentuale, in grande (`LEVEL_SHOW_MS` in `config.h`). Con una sola tanica attiva resta quella.
- **Imposta vuota / Imposta piena (solo sbloccati):** vanno **tenuti premuti circa 1 secondo** (un tocco breve fa solo un "tic"). Assegnano lo 0% o il 100% **alla tanica scelta**, come i pulsanti della pagina. Due note in salita confermano, poi tre note che **scendono** (vuota) o **salgono** (piena).
- **Livello basso (allarme):** 3 bip brevi quando una tanica scende sotto la soglia impostata nella pagina. Si ripetono ogni 30 minuti finché il livello resta sotto soglia e si fermano quando risale (o la tanica viene sollevata). Di notte (dalle 22 alle 7, ora locale) il buzzer resta zitto e suona alla fine del silenzio. Si cambia in `src/config.h`: `ALARM_BEEP` (acceso/spento), `ALARM_REPEAT_MIN` (0 = una volta sola), `ALARM_QUIET_FROM` e `ALARM_QUIET_TO` (valori uguali = mai silenzio). Senza ora da internet suona sempre. Sul display compare per 3 secondi "T1 livello basso".
- **Errore** (tanica sollevata o nessuna lettura): due note basse che calano.
- Le note e le durate sono in `tl::buzzNotes` in `src/tank_logic.h`.

**Se il buzzer non suona o suona solo all'accensione**
- Apri `pio device monitor`: a ogni pressione del pulsante di selezione deve comparire una riga `Suono N`. Se la riga c'è e non senti nulla, il problema è sul buzzer o sul filo; se non c'è, non arriva il comando (controlla il pulsante su D27 e GND).
- **Prova del solo buzzer:** `pio run -e buzzertest -t upload` e poi `pio device monitor`. La scheda suona 5 note in salita ogni 2 secondi senza far partire il resto. Se le senti, buzzer e filo sono a posto; se no, controlla il pin e il collegamento. Dopo la prova ricarica il programma normale con `pio run -t upload`.
- Un buzzer **attivo** (suona da solo con 3,3 V) fa un rumore durante l'avvio, finché il pin non è pilotato (il firmware lo mette a zero subito, ma l'avvio della scheda dura circa un secondo). Se hai un buzzer attivo metti `BUZZER_ACTIVE = true` in `src/config.h`: i bip diventano solo acceso/spento e i suoni "sale/scende" si sentono uguali.
- Un buzzer **passivo** non suona se lo alimenti a corrente continua: serve il PWM, che il firmware genera da solo. Verifica che il `+` sia su D23 e il `−` su GND.

### Con l'altoparlante (AUDIO_MODE = AUDIO_VOICE)
**Pezzi:** modulo amplificatore I2S **MAX98357A**, altoparlante da 4-8 ohm (1-3 W), condensatore da 470 uF vicino all'amplificatore.

| Funzione | Pin ESP32 | Collegamento |
|---|---|---|
| Amplificatore LRC (word select) | GPIO19 | LRC |
| Amplificatore BCLK | GPIO18 | BCLK |
| Amplificatore DIN | GPIO23 | DIN |
| Amplificatore VIN | pin VIN della scheda (5 V) | alimentazione, non i 3,3 V |
| Amplificatore GND | GND | massa comune |
| SD e GAIN dell'amplificatore | non collegati | |

Le frasi dicono "Tanica uno", "Tanica due", "Vuota impostata", "Piena impostata" (sempre il numero, anche se hai dato un nome alla tanica). Volume: `AUDIO_VOLUME` in `src/config.h` (0-100, predefinito 35). Le frasi sono in `src/voci.h` (voce sintetica italiana, 11025 Hz, 8 bit; per cambiarle vedi il commento in cima al file) e occupano circa 73 KB.

**Partizioni:** `platformio.ini` usa lo schema `huge_app.csv` (3 MB per il programma, senza aggiornamenti via WiFi). Dopo il primo caricamento con questo schema fai `pio run -t upload` e poi `pio run -t uploadfs`; la calibrazione salvata resta.

**Non verificato:** il codice dei pulsanti e del suono non è stato compilato con PlatformIO né provato su una scheda vera. Il controllo di sintassi è fatto sul computer con entrambe le modalità e con le due versioni dell'API PWM (core Arduino 2 e 3), e le sequenze di bip e la logica dei pulsanti (selezione, antirimbalzo, pressione lunga) sono provate con test sul computer. Il volume del buzzer non si regola: dipende dal modello.

## Pagina su GitHub Pages e invio solo alle variazioni

- **Invio al foglio**: la scheda manda un livello solo quando cambia di almeno `LOG_DELTA_PCT` (1 punto %, in `config.h`). Ogni `HEARTBEAT_MIN` (30) minuti manda anche un "sono viva" che non aggiunge righe: aggiorna solo l'ultimo contatto.
- **SEND UPDATE**: Impostazioni → *Copia su Google Drive* → pulsante **SEND UPDATE**: manda subito il livello di tutte le taniche.
- **Pagina pubblica** (`docs/index.html`): legge i livelli dal foglio tramite lo script (`apps-script/Code.gs`), quindi li mostra anche con la scheda spenta ("Scheda offline" + ultimi livelli noti). Funziona con la **chiave di sola lettura** (`CHIAVE_LETTURA`), diversa dalla chiave di scrittura.
  1. Nello script imposta `CHIAVE` e `CHIAVE_LETTURA`, poi *Distribuisci → Gestisci distribuzioni → modifica → Nuova versione*.
  2. Su GitHub: *Settings → Pages → Deploy from a branch → main / docs*.
  3. Apri `https://gstudioer.github.io/esp32-taniche/#u=INDIRIZZO_SCRIPT&k=CHIAVE_LETTURA` una volta: restano salvati nel browser.
