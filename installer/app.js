import { ROOT, bytesEntry, readDisc, readTitleUpdate, writeDirectory, writeZip } from './core.js';
import * as builder from './builder.js';
import { downloadSize, loadRelease } from './release.js';

const $ = (id) => document.getElementById(id);
const state = { release: null, disc: null, update: null, built: null, busy: false };
const canSave = 'showDirectoryPicker' in window && 'showSaveFilePicker' in window;

const gb = (bytes) => (bytes / 1e9).toFixed(1) + ' GB';
const show = (id, on) => { $(id).hidden = !on; };
function fail(where, error) {
  const box = $(where + '-error');
  box.textContent = error ? (error.message || String(error)) : '';
  box.hidden = !error;
}

const builtSize = () => [...(state.built?.values() ?? [])].reduce((sum, bytes) => sum + bytes.length, 0);

function stage() {
  if (state.built) return 4;
  if (state.busy === 'build') return 3;
  if (state.update) return 2;
  if (state.disc) return 1;
  return 0;
}

function refresh() {
  const s = stage();
  const active = [!state.disc, state.disc && !state.update, state.update && !state.built, Boolean(state.built)];
  const finished = [Boolean(state.disc), Boolean(state.update), Boolean(state.built), false];
  ['s1', 's2', 's3', 's4'].forEach((id, i) => {
    const el = $(id);
    el.classList.toggle('active', Boolean(active[i]));
    el.classList.toggle('finished', finished[i]);
    el.classList.toggle('locked', !active[i] && !finished[i]);
  });
  $('spd').textContent = [0, 180, 360, 540, 720][s];
  $('alt').textContent = [0, 1600, 6400, 12400, 24000][s];
  $('build-start').disabled = !state.release || !state.update || Boolean(state.busy) || Boolean(state.built);
  $('write-sd').disabled = $('write-zip').disabled = !state.built || !canSave || Boolean(state.busy);
  if (state.disc) $('out-size').textContent = gb(state.disc.size + builtSize());
}

function picker(kind, read) {
  const drop = $(kind + '-drop');
  const input = $(kind + '-input');
  const take = async (file) => {
    if (!file || state.busy) return;
    fail(kind);
    drop.textContent = 'Checking ' + file.name + '…';
    try {
      await read(file);
    } catch (error) {
      fail(kind, error);
    }
    drop.innerHTML = kind === 'disc'
      ? 'Drop your disc image here, or click to pick it<small>It stays on this computer</small>'
      : 'Drop your title update here, or click to pick it<small>It stays on this computer</small>';
    refresh();
  };
  drop.addEventListener('click', () => input.click());
  drop.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); input.click(); } });
  drop.addEventListener('dragover', (e) => { e.preventDefault(); drop.classList.add('over'); });
  drop.addEventListener('dragleave', () => drop.classList.remove('over'));
  drop.addEventListener('drop', (e) => { e.preventDefault(); drop.classList.remove('over'); take(e.dataTransfer.files[0]); });
  input.addEventListener('change', () => { take(input.files[0]); input.value = ''; });
}

picker('disc', async (file) => {
  const disc = await readDisc(file);
  state.disc = disc;
  forgetBuild();
  if (state.update && state.update.mediaId !== disc.mediaId) state.update = null;
  $('disc-note').textContent = 'Disc image, ' + gb(file.size) + ' · USA · media ID ' + disc.mediaId;
  show('disc-drop', false);
  show('disc-found', true);
  show('tu-found', Boolean(state.update));
  show('tu-drop', !state.update);
});

picker('tu', async (file) => {
  const update = await readTitleUpdate(file, state.disc);
  state.update = update;
  forgetBuild();
  $('tu-note').textContent = file.name + ' · media ID ' + update.mediaId + ' · goes to update/';
  show('tu-drop', false);
  show('tu-found', true);
});

document.querySelectorAll('[data-pick]').forEach((button) => button.addEventListener('click', () => {
  if (state.busy) return;
  const kind = button.dataset.pick;
  show(kind + '-found', false);
  show(kind + '-drop', true);
  $(kind + '-input').click();
}));

function renderTasks(current) {
  $('tasks').replaceChildren(...builder.STAGES.map((name, i) => {
    const li = document.createElement('li');
    const mark = document.createElement('span');
    mark.className = 'state' + (i < current ? ' ok' : i === current ? ' now' : '');
    const note = document.createElement('span');
    note.className = 'note';
    note.textContent = i < current ? 'done' : i === current ? 'working' : '';
    li.append(mark, name, note);
    return li;
  }));
}

let cancelBuild = null;
$('build-cancel').addEventListener('click', () => cancelBuild?.abort());
$('build-start').addEventListener('click', async () => {
  state.busy = 'build';
  cancelBuild = new AbortController();
  fail('build');
  show('build-progress', true);
  show('build-start', false);
  renderTasks(0);
  refresh();
  const started = performance.now();
  try {
    const { files, kept } = await builder.build({
      release: state.release,
      disc: state.disc,
      update: state.update,
      signal: cancelBuild.signal,
      onStage: renderTasks,
      onProgress: (fraction) => {
        const percent = Math.floor(fraction * 100);
        $('bar').style.width = (fraction * 100).toFixed(1) + '%';
        $('bar').parentElement.setAttribute('aria-valuenow', percent);
        $('build-note').textContent = percent + '% done. Keep this tab open.';
      },
    });
    state.built = files;
    const minutes = Math.max(1, Math.round((performance.now() - started) / 60000));
    $('build-title').textContent = kept ? 'Already built in this browser' : 'Built in ' + minutes + (minutes === 1 ? ' minute' : ' minutes');
    $('build-detail').textContent = 'ac6.nro and the shaders, ' + (builtSize() / 1e6).toFixed(1) + ' MB';
    show('build-found', true);
  } catch (error) {
    if (error.name !== 'AbortError') fail('build', error);
    show('build-start', true);
  }
  show('build-progress', false);
  state.busy = false;
  refresh();
});

function entries() {
  return [...state.disc.entries, ...state.update.entries, ...[...state.built].map(([path, bytes]) => bytesEntry(path, bytes)),
    { path: ROOT + 'dlc', directory: true, size: 0 }];
}

async function write(kind) {
  const list = entries();
  const total = list.reduce((sum, item) => sum + item.size, 0);
  let done = 0;
  const controller = new AbortController();
  const onFile = (path) => { $('write-note').textContent = path.slice(ROOT.length); };
  const onBytes = (n) => {
    done += n;
    $('write-bar').style.width = (done / total * 100).toFixed(1) + '%';
  };
  fail('write');
  try {
    if (kind === 'sd') {
      const root = await window.showDirectoryPicker({ id: 'sd', mode: 'readwrite' });
      state.busy = 'write';
      refresh();
      show('write-progress', true);
      await writeDirectory(list, root, controller.signal, onFile, onBytes);
    } else {
      const handle = await window.showSaveFilePicker({ suggestedName: 'gracemeria-nx-sd.zip', types: [{ description: 'Zip', accept: { 'application/zip': ['.zip'] } }] });
      const stream = await handle.createWritable();
      state.busy = 'write';
      refresh();
      show('write-progress', true);
      try {
        await writeZip(list, (data) => stream.write(data), controller.signal, onFile, onBytes);
        await stream.close();
      } catch (error) {
        await stream.abort().catch(() => {});
        throw error;
      }
    }
    $('write-note').textContent = 'Done.';
    show('howto', true);
  } catch (error) {
    if (error.name !== 'AbortError') fail('write', error);
  }
  state.busy = false;
  refresh();
}

$('write-sd').addEventListener('click', () => write('sd'));
$('write-zip').addEventListener('click', () => write('zip'));
window.addEventListener('beforeunload', (e) => { if (state.busy) e.preventDefault(); });

// A new disc or update needs its own build step again.
function forgetBuild() {
  state.built = null;
  show('build-found', false);
  show('build-start', true);
}

show('browser', !canSave);
refresh();
loadRelease(new URL('.', location.href).href).then((release) => {
  state.release = release;
  $('build-state').textContent = 'Version ' + release.version + ' is ready to build. The first build downloads ' +
    Math.ceil(downloadSize(release) / 1e6) + ' MB.';
}, (error) => { $('build-state').textContent = error.message; }).then(refresh);
