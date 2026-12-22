import { equal, run } from './harness.js';
import { runJobs } from '../build/pool.js';

let started = 0, stopped = 0;
const createWorker = () => {
  const worker = new Worker(new URL('fixtures/pool-worker.js', import.meta.url), { type: 'module' });
  const terminate = worker.terminate.bind(worker);
  worker.terminate = () => { stopped += 1; terminate(); };
  started += 1;
  return worker;
};
const pool = (jobs, options = {}) => {
  started = stopped = 0;
  return runJobs(jobs, { createWorker, setup: 'inputs', stage: 'Compiling', threads: 2, ...options });
};
const job = (name, action, value, weight) => ({ name, args: { action, value }, weight });
const text = (bytes) => new TextDecoder().decode(bytes);
const failure = async (promise) => {
  try { await promise; } catch (error) { return error; }
  throw new Error('did not fail');
};

await run({
  'every job returns its result and workers are reused': async () => {
    const results = await pool(['a', 'b', 'c', 'd', 'e'].map((name) => job(name, 'echo', name)));
    equal([...results.keys()].join(), 'a,b,c,d,e');
    for (const [name, bytes] of results) equal(text(bytes).split(':').slice(0, 2).join(), `inputs,${name}`);
    equal(`${started} ${stopped}`, '2 2');
  },
  'no more workers than jobs': async () => {
    await pool([job('only', 'echo', 1)], { threads: 8 });
    equal(`${started} ${stopped}`, '1 1');
  },
  'heavy jobs start first and progress reaches 1': async () => {
    const seen = [];
    await pool([job('light', 'echo', 0, 1), job('heavy', 'echo', 0, 9)],
      { threads: 1, onProgress: (fraction, name) => seen.push(`${name} ${fraction}`) });
    equal(seen.join(), 'heavy 0.9,light 1');
  },
  'a failed job names its stage and file and stops the others': async () => {
    const error = await failure(pool([job('slow.cpp', 'hang'), job('bad.cpp', 'fail', 7)]));
    equal(error.message, 'Compiling: bad.cpp: line 7: expected ;');
    equal(stopped, started);
  },
  'a crashed worker is a failed job': async () => {
    const error = await failure(pool([job('big.cpp', 'die')]));
    equal(error.message.startsWith('Compiling: big.cpp: ') && error.message.includes('out of memory'), true);
    equal(stopped, started);
  },
  'cancelling stops the workers': async () => {
    const control = new AbortController();
    const running = pool([job('a', 'hang'), job('b', 'hang')], { signal: control.signal });
    setTimeout(() => control.abort(), 50);
    equal((await failure(running)).name, 'AbortError');
    equal(stopped, started);
    equal((await failure(pool([job('a', 'echo')], { signal: control.signal }))).name, 'AbortError');
    equal(started, 0);
  },
  'no jobs': async () => equal((await pool([])).size, 0),
});
