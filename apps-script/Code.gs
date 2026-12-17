// G-Studio Tank Level - ricevitore dei dati per Google Fogli.
//
// Come si usa (una volta sola):
//  1. Apri il foglio "G-Studio Tank Level - Storico" -> Estensioni -> Apps Script.
//  2. Cancella il codice che c'e' e incolla questo file.
//  3. Cambia CHIAVE qui sotto con una frase lunga e casuale (la stessa va scritta nella pagina della scheda).
//  4. Pubblica: Distribuisci -> Nuova distribuzione -> tipo "App web";
//     "Esegui come": Io;  "Chi ha accesso": Chiunque. Autorizza quando richiesto.
//  5. Copia l'indirizzo dell'app web (finisce con /exec) nelle Impostazioni della pagina, insieme alla chiave.
//
// Lo script crea da solo i fogli Eventi, Livelli e Riempimenti. Chi non conosce la CHIAVE non puo' scrivere.

const CHIAVE = 'SCRIVI-QUI-UNA-CHIAVE-LUNGA-E-CASUALE';
// Chiave di SOLA LETTURA, per la pagina su GitHub: puo' leggere i livelli ma non scrivere. Diversa dalla CHIAVE.
const CHIAVE_LETTURA = 'SCRIVI-QUI-UN-ALTRA-CHIAVE-PER-LA-PAGINA';
const FUSO = 'Europe/Rome';

// Foglio Livelli: true = tiene UNA sola riga per tanica, l'ultima lettura (le precedenti vengono cancellate).
// false = aggiunge una riga a ogni variazione di livello (la scheda manda solo se cambia di almeno 1 punto %).
// Eventi e Riempimenti restano sempre in elenco.
const SOLO_ULTIMA_LETTURA = false;

// Controllo "scheda offline" (vedi installaControlloOffline piu' in basso).
const EMAIL = '';              // vuoto = l'indirizzo di chi possiede il foglio
const MINUTI_OFFLINE = 75;     // nessun contatto da piu' di cosi' = scheda offline (la scheda si fa viva ogni 30 minuti)
const RIPETI_AVVISO_ORE = 24;  // se resta offline, ripete l'avviso ogni tante ore

const FOGLI = {
  Eventi: ['Data', 'Evento', 'Tanica', 'Dettaglio', 'Epoch'],
  Livelli: ['Data', 'Tanica', 'Livello %', 'Epoch'],
  Riempimenti: ['Data', 'Tanica', 'Da %', 'A %', 'Litri', 'Epoch'],
};
const TESTI = { boot: 'Scheda accesa', alarm: 'Allarme livello minimo', rem: 'Tanica sollevata', back: 'Tanica rimessa' };

// Lettura per la pagina su GitHub: GET ...?k=CHIAVE_LETTURA  ->  ultimi livelli, ultimo contatto della scheda, ultimi eventi.
function doGet(e) {
  const k = e && e.parameter ? e.parameter.k : '';
  if (!k || k !== CHIAVE_LETTURA) return risposta_({ ok: true, info: 'G-Studio Tank Level' });
  try {
    const ss = SpreadsheetApp.getActiveSpreadsheet();
    const d = ultimiLivelli_();
    const props = PropertiesService.getScriptProperties();
    const contatto = Number(props.getProperty('contatto') || 0);
    const ev = [];
    const she = ss.getSheetByName('Eventi');
    if (she && she.getLastRow() > 1) {
      const da = Math.max(2, she.getLastRow() - 7);
      she.getRange(da, 1, she.getLastRow() - da + 1, FOGLI.Eventi.length).getValues().reverse().forEach(r => {
        ev.push({ ep: Number(r[4]), evento: String(r[1]), tanica: String(r[2]), dettaglio: String(r[3]) });
      });
    }
    return risposta_({
      ok: true, now: Math.round(Date.now() / 1000), contatto: contatto, minutiOffline: MINUTI_OFFLINE,
      taniche: d ? d.taniche.map(x => ({ nome: x.nome, pct: x.pct, ep: x.ep })) : [], eventi: ev,
    });
  } catch (err) {
    return risposta_({ ok: false, error: String(err) });
  }
}

function doPost(e) {
  const lock = LockService.getScriptLock();
  let preso = false;
  try {
    lock.waitLock(20000);
    preso = true;
    const d = JSON.parse(e.postData.contents);
    if (d.key !== CHIAVE) return risposta_({ ok: false, error: 'chiave errata' });

    const ss = SpreadsheetApp.getActiveSpreadsheet();
    if (ss.getSpreadsheetTimeZone() !== FUSO) ss.setSpreadsheetTimeZone(FUSO);
    const nomi = d.names || [];
    const nome = i => nomi[i] || 'Tanica ' + (Number(i) + 1);
    const fmt = ep => Utilities.formatDate(new Date(ep * 1000), FUSO, 'dd/MM HH:mm');
    const out = { Eventi: [], Livelli: [], Riempimenti: [] };

    (d.rows || []).forEach(r => {
      const tipo = r[0], ep = Number(r[1]), data = new Date(ep * 1000);
      if (tipo === 'E') {
        const boot = r[2] === 'boot';
        out.Eventi.push([data, TESTI[r[2]] || String(r[2]), boot ? '' : nome(r[3]),
          boot && Number(r[3]) ? 'spenta dalle ' + fmt(Number(r[3])) : '', ep]);
      } else if (tipo === 'L') {
        out.Livelli.push([data, nome(r[2]), Number(r[3]), ep]);
      } else if (tipo === 'F') {
        out.Riempimenti.push([data, nome(r[2]), Number(r[3]), Number(r[4]), Number(r[5]), ep]);
      } else if (tipo === 'H') {
        // "sono viva": nessuna riga nel foglio, aggiorna solo l'ultimo contatto
      } else if (tipo === 'T') {
        out.Eventi.push([data, 'Prova di collegamento', '', '', ep]);
      }
    });
    PropertiesService.getScriptProperties().setProperty('contatto', String(Math.round(Date.now() / 1000)));
    Object.keys(out).forEach(n => (n === 'Livelli' && SOLO_ULTIMA_LETTURA) ? ultimaLettura_(ss, out[n]) : accoda_(ss, n, out[n]));
    return risposta_({ ok: true, righe: (d.rows || []).length });
  } catch (err) {
    return risposta_({ ok: false, error: String(err) });
  } finally {
    if (preso) lock.releaseLock();
  }
}

// Restituisce il foglio col nome dato, creandolo (con l'intestazione) se non c'e'.
function foglio_(ss, nome) {
  const colonne = FOGLI[nome].length;
  let sh = ss.getSheetByName(nome);
  if (!sh) {
    const primo = ss.getSheets()[0];
    if (!FOGLI[primo.getName()] && primo.getLastRow() <= 1) { primo.clear(); primo.setName(nome); sh = primo; }
    else sh = ss.insertSheet(nome);
    sh.getRange(1, 1, 1, colonne).setValues([FOGLI[nome]]).setFontWeight('bold');
    sh.setFrozenRows(1);
  }
  return sh;
}

// Aggiunge le righe in fondo al foglio, saltando quelle gia' presenti (la scheda rimanda un gruppo se la risposta si perde).
function accoda_(ss, nome, righe) {
  if (!righe.length) return;
  const colonne = FOGLI[nome].length;
  const sh = foglio_(ss, nome);
  const chiave = r => r[r.length - 1] + '|' + r[1] + '|' + r[2];
  const ultima = sh.getLastRow();
  const visti = {};
  if (ultima > 1) {
    const da = Math.max(2, ultima - 299);
    sh.getRange(da, 1, ultima - da + 1, colonne).getValues().forEach(r => { visti[chiave(r)] = true; });
  }
  const nuove = righe.filter(r => !visti[chiave(r)]);
  if (!nuove.length) return;
  const inizio = Math.max(ultima, 1) + 1;
  sh.getRange(inizio, 1, nuove.length, colonne).setValues(nuove);
  sh.getRange(inizio, 1, nuove.length, 1).setNumberFormat('dd/MM/yyyy HH:mm');
}

// Foglio Livelli con una sola riga per tanica: tiene la lettura piu' recente e cancella le altre.
// Se arriva un gruppo vecchio (la scheda svuota la coda dopo essere stata offline) non sostituisce una lettura piu' recente.
function ultimaLettura_(ss, righe) {
  if (!righe.length) return;
  const colonne = FOGLI.Livelli.length;
  const sh = foglio_(ss, 'Livelli');
  const migliori = {};
  const considera = r => { const k = r[1]; if (!migliori[k] || Number(r[3]) > Number(migliori[k][3])) migliori[k] = r; };
  const ultima = sh.getLastRow();
  if (ultima > 1) sh.getRange(2, 1, ultima - 1, colonne).getValues().forEach(considera);
  righe.forEach(considera);
  const elenco = Object.keys(migliori).sort().map(k => migliori[k]);
  if (ultima > 1) sh.getRange(2, 1, ultima - 1, colonne).clearContent();
  sh.getRange(2, 1, elenco.length, colonne).setValues(elenco);
  sh.getRange(2, 1, elenco.length, 1).setNumberFormat('dd/MM/yyyy HH:mm');
  if (ultima > elenco.length + 1) sh.deleteRows(elenco.length + 2, ultima - elenco.length - 1);   // toglie le righe vuote rimaste
}

function risposta_(o) {
  return ContentService.createTextOutput(JSON.stringify(o)).setMimeType(ContentService.MimeType.JSON);
}

// ---------------------------------------------------------------------------
// Copia settimanale di sicurezza del foglio
//
// Ogni lunedi' verso le 4 del mattino lo script fa una copia di questo foglio nella cartella
// "Backup settimanali" (accanto al foglio) e tiene le ultime 12 copie, buttando nel cestino le piu' vecchie.
// Si attiva UNA VOLTA: scegli "installaCopiaSettimanale" nel menu delle funzioni in alto e premi Esegui
// (Google chiede l'autorizzazione per Drive e per i trigger). Per provarla subito: Esegui "copiaSettimanale".
// ---------------------------------------------------------------------------
const COPIE_DA_TENERE = 12;
const CARTELLA_COPIE = 'Backup settimanali';

function installaCopiaSettimanale() {
  ScriptApp.getProjectTriggers()
    .filter(t => t.getHandlerFunction() === 'copiaSettimanale')
    .forEach(t => ScriptApp.deleteTrigger(t));
  ScriptApp.newTrigger('copiaSettimanale').timeBased().inTimezone(FUSO)
    .onWeekDay(ScriptApp.WeekDay.MONDAY).atHour(4).create();
}

function copiaSettimanale() {
  const ss = SpreadsheetApp.getActiveSpreadsheet();
  const file = DriveApp.getFileById(ss.getId());
  const genitori = file.getParents();
  const cartella = genitori.hasNext() ? genitori.next() : DriveApp.getRootFolder();
  const trovate = cartella.getFoldersByName(CARTELLA_COPIE);
  const backup = trovate.hasNext() ? trovate.next() : cartella.createFolder(CARTELLA_COPIE);

  const nome = ss.getName() + ' - copia ' + Utilities.formatDate(new Date(), FUSO, 'yyyy-MM-dd');
  file.makeCopy(nome, backup);

  // Tiene solo le ultime COPIE_DA_TENERE (le piu' vecchie vanno nel cestino di Drive, non sono cancellate).
  const elenco = [];
  const it = backup.getFiles();
  while (it.hasNext()) elenco.push(it.next());
  elenco.sort((a, b) => b.getDateCreated() - a.getDateCreated());
  elenco.slice(COPIE_DA_TENERE).forEach(f => f.setTrashed(true));
}

// ---------------------------------------------------------------------------
// Controllo "scheda offline"
//
// Ogni ora lo script guarda quando e' arrivata l'ultima lettura. Se sono passati piu' di MINUTI_OFFLINE
// minuti manda una email con le ultime percentuali ricevute; se la scheda e' ancora offline ripete l'avviso
// ogni RIPETI_AVVISO_ORE ore; quando tornano i dati manda una email "tornata online".
// Si attiva UNA VOLTA: scegli "installaControlloOffline" nel menu delle funzioni e premi Esegui
// (Google chiede l'autorizzazione per le email e per i trigger). Per provare la email: Esegui "provaAvvisoOffline".
// ---------------------------------------------------------------------------
function installaControlloOffline() {
  ScriptApp.getProjectTriggers()
    .filter(t => t.getHandlerFunction() === 'controllaScheda')
    .forEach(t => ScriptApp.deleteTrigger(t));
  ScriptApp.newTrigger('controllaScheda').timeBased().everyHours(1).create();
}

// Ultima lettura per tanica, dal foglio Livelli: [{nome, pct, ep}] e l'epoch piu' recente.
function ultimiLivelli_() {
  const sh = SpreadsheetApp.getActiveSpreadsheet().getSheetByName('Livelli');
  if (!sh || sh.getLastRow() < 2) return null;
  const per = {};
  let ultimo = 0;
  const da = Math.max(2, sh.getLastRow() - 399);      // le ultime 400 righe bastano: basta una lettura per tanica
  sh.getRange(da, 1, sh.getLastRow() - da + 1, FOGLI.Livelli.length).getValues().forEach(r => {
    const ep = Number(r[3]);
    if (!ep) return;
    if (!per[r[1]] || ep > per[r[1]].ep) per[r[1]] = { nome: String(r[1]), pct: Number(r[2]), ep: ep };
    if (ep > ultimo) ultimo = ep;
  });
  return { taniche: Object.keys(per).sort().map(k => per[k]), ultimo: ultimo };
}

function testoLivelli_(d) {
  return d.taniche.map(x => x.nome + ': ' + (x.pct < 0 ? 'da tarare' : Math.round(x.pct) + '%')).join('\n');
}

function inviaEmail_(oggetto, corpo) {
  MailApp.sendEmail(EMAIL || Session.getEffectiveUser().getEmail(), oggetto, corpo);
}

function controllaScheda() {
  const d = ultimiLivelli_();
  const props = PropertiesService.getScriptProperties();
  const contatto = Number(props.getProperty('contatto') || 0);
  if (!d || !d.ultimo || !contatto) return;         // nessun dato ancora: niente da controllare
  const minuti = (Date.now() / 1000 - contatto) / 60;
  const avviso = Number(props.getProperty('avvisoOffline') || 0);
  const quando = Utilities.formatDate(new Date(contatto * 1000), FUSO, "dd/MM/yyyy 'alle' HH:mm");
  if (minuti > MINUTI_OFFLINE) {
    if (!avviso || Date.now() - avviso > RIPETI_AVVISO_ORE * 3600000) {
      inviaEmail_('Scheda taniche offline',
        'Dalla scheda non arrivano dati da ' + Math.round(minuti / 60 * 10) / 10 + ' ore.\n' +
        'Ultimo contatto il ' + quando + '. Ultimi livelli noti:\n\n' + testoLivelli_(d) +
        '\n\nControlla che la scheda sia accesa e collegata al WiFi. Sul suo display vedi i livelli anche senza rete.');
      props.setProperty('avvisoOffline', String(Date.now()));
    }
  } else if (avviso) {
    inviaEmail_('Scheda taniche tornata online', 'La scheda ha ripreso a mandare dati (ultimo dato ' + quando + '):\n\n' + testoLivelli_(d));
    props.deleteProperty('avvisoOffline');
  }
}

// Prova: manda subito una email con le ultime percentuali, senza aspettare che la scheda vada offline.
function provaAvvisoOffline() {
  const d = ultimiLivelli_();
  if (!d || !d.ultimo) { inviaEmail_('Prova scheda taniche', 'Nel foglio Livelli non ci sono ancora dati.'); return; }
  inviaEmail_('Prova scheda taniche (email di prova)', 'Ultimo dato ricevuto il ' +
    Utilities.formatDate(new Date(d.ultimo * 1000), FUSO, "dd/MM/yyyy 'alle' HH:mm") + ':\n\n' + testoLivelli_(d));
}
