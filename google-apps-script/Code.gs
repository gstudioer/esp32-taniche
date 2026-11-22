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
const FUSO = 'Europe/Rome';

const FOGLI = {
  Eventi: ['Data', 'Evento', 'Tanica', 'Dettaglio', 'Epoch'],
  Livelli: ['Data', 'Tanica', 'Livello %', 'Epoch'],
  Riempimenti: ['Data', 'Tanica', 'Da %', 'A %', 'Litri', 'Epoch'],
};
const TESTI = { boot: 'Scheda accesa', alarm: 'Allarme livello minimo', rem: 'Tanica sollevata', back: 'Tanica rimessa' };

function doGet() {
  return risposta_({ ok: true, info: 'G-Studio Tank Level' });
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
      } else if (tipo === 'T') {
        out.Eventi.push([data, 'Prova di collegamento', '', '', ep]);
      }
    });
    Object.keys(out).forEach(n => accoda_(ss, n, out[n]));
    return risposta_({ ok: true, righe: (d.rows || []).length });
  } catch (err) {
    return risposta_({ ok: false, error: String(err) });
  } finally {
    if (preso) lock.releaseLock();
  }
}

// Aggiunge le righe in fondo al foglio, saltando quelle gia' presenti (la scheda rimanda un gruppo se la risposta si perde).
function accoda_(ss, nome, righe) {
  if (!righe.length) return;
  const colonne = FOGLI[nome].length;
  let sh = ss.getSheetByName(nome);
  if (!sh) {
    const primo = ss.getSheets()[0];
    if (!FOGLI[primo.getName()] && primo.getLastRow() <= 1) { primo.clear(); primo.setName(nome); sh = primo; }
    else sh = ss.insertSheet(nome);
    sh.getRange(1, 1, 1, colonne).setValues([FOGLI[nome]]).setFontWeight('bold');
    sh.setFrozenRows(1);
  }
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

function risposta_(o) {
  return ContentService.createTextOutput(JSON.stringify(o)).setMimeType(ContentService.MimeType.JSON);
}
