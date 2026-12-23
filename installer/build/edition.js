// The payload for one edition of the game. The release holds the USA parts, and for another edition the files with that
// edition's addresses (editions/<id>/) and what the game's functions are called there (symbols.json).
import { EDITIONS } from '../core.js';

const SYMBOL_TABLE = 2, HEX = /^[0-9A-F]{8}$/;
const text = (bytes) => new TextDecoder('latin1').decode(bytes);

// A copy of an ELF64 object with its functions' names (sub_XXXXXXXX) changed; they keep their length, so nothing moves.
export function renameSymbols(object, names) {
  const out = object.slice(), view = new DataView(out.buffer);
  const sections = Number(view.getBigUint64(0x28, true)), size = view.getUint16(0x3A, true);
  const count = view.getUint16(0x3C, true) || Number(view.getBigUint64(sections + 0x20, true));
  const header = (i) => sections + size * i;
  let table = 0;
  while (table < count && view.getUint32(header(table) + 4, true) !== SYMBOL_TABLE) table++;
  if (table === count) throw new Error('A prebuilt part of the release is damaged.');
  const strings = header(view.getUint32(header(table) + 40, true));
  const start = Number(view.getBigUint64(strings + 24, true)), end = start + Number(view.getBigUint64(strings + 32, true));
  // Every name ends with a zero byte: look at what stands before each one.
  for (let stop = out.indexOf(0, start); stop >= 0 && stop < end; stop = out.indexOf(0, stop + 1)) {
    if (stop - start < 12 || text(out.subarray(stop - 12, stop - 8)) !== 'sub_') continue;
    const digits = text(out.subarray(stop - 8, stop));
    if (HEX.test(digits) && names[digits]) for (let i = 0; i < 8; i++) out[stop - 8 + i] = names[digits].charCodeAt(i);
  }
  return out;
}

export function editionPayload(payload, id) {
  if (id === 'us') return payload;
  const folder = `editions/${id}/`, names = payload.get(`${folder}symbols.json`);
  if (!names) throw new Error(`This release cannot build the ${EDITIONS[id].name} version yet.`);
  const made = new Map([...payload].filter(([path]) => !path.startsWith('editions/')));
  for (const [path, bytes] of payload) {
    if (path.startsWith(folder) && !path.endsWith('/symbols.json')) made.set(path.slice(folder.length), bytes);
  }
  return made.set('obj/port.o', renameSymbols(payload.get('obj/port.o'), JSON.parse(text(names))));
}
