// A worker for pool.test.js: answers, fails, dies or hangs as each job asks.
import { serve } from '../../build/serve.js';

let jobs = 0;
serve(async ({ action, value }, setup) => {
  jobs += 1;
  if (action === 'fail') throw new Error(`line ${value}: expected ;`);
  if (action === 'die') setTimeout(() => { throw new Error('out of memory'); });
  if (action === 'die' || action === 'hang') await new Promise(() => {});
  return new TextEncoder().encode(`${setup}:${value}:${jobs}`);
});
