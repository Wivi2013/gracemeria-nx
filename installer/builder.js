// The page's build step: the prebuilt parts, then the pipeline, or a build this browser still has.
import * as pipeline from './build/pipeline.js';
import { cacheKey, getCached, putCached } from './cache.js';
import { DISC_XEX, UPDATE_XEXP } from './core.js';
import { downloadParts } from './release.js';
import { extractTitleIcon } from './xex.js';

export const STAGES = ['Downloading the tools', ...pipeline.STAGES];
const DOWNLOAD = 0.03; // of the progress bar

async function iconJpeg(png) {
  const bitmap = await createImageBitmap(new Blob([png], { type: 'image/png' }));
  const canvas = new OffscreenCanvas(256, 256), context = canvas.getContext('2d');
  context.imageSmoothingQuality = 'high';
  context.drawImage(bitmap, 0, 0, 256, 256);
  bitmap.close();
  const blob = await canvas.convertToBlob({ type: 'image/jpeg', quality: 0.92 });
  return new Uint8Array(await blob.arrayBuffer());
}

async function runPipeline({ parts, disc, update, onStage, onProgress, signal }) {
  const files = { xex: disc.xex, xexp: update.xexp, table: disc.table, readPac: disc.readPac };
  const icon = await iconJpeg(await extractTitleIcon(disc.xex));
  return pipeline.build({ ...parts, files, icon, onStage, onProgress, signal });
}

// `release`: loadRelease's, `disc` and `update`: core.js readDisc's and readTitleUpdate's, which take one version only.
// Resolves to {files, kept}: what goes beside the game's files, as a Map of path below switch/gracemeria-nx/ -> bytes,
// and whether it came from an earlier build. The second argument is for the tests.
export async function build({ release, disc, update, onStage = () => {}, onProgress = () => {}, signal },
  { run = runPipeline, fetch } = {}) {
  const key = cacheKey({ payload: release.payload.id, toolchain: release.toolchain.id, xex: DISC_XEX, xexp: UPDATE_XEXP });
  const kept = await getCached(key);
  if (kept) return { files: kept, kept: true };
  if (!('Suspending' in WebAssembly)) throw new Error('This browser is too old for the build. Update Chrome or Edge and try again.');
  onStage(0);
  const parts = await downloadParts(release, { fetch, signal, onProgress: (done) => onProgress(done * DOWNLOAD) });
  const files = await run({ parts, disc, update, signal, onStage: (index) => onStage(index + 1),
    onProgress: (done) => onProgress(DOWNLOAD + done * (1 - DOWNLOAD)) });
  signal?.throwIfAborted();
  await putCached(key, files);
  return { files, kept: false };
}
