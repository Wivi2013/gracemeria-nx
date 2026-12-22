// Runs jobs in Web Workers. A worker gets {setup} once, then {args} per job, and answers {result} or {error}, and
// {step, note} on the way (to onStep).
// Resolves to a Map of job name -> result, in the jobs' order. The first failure or a cancel stops every worker.

export function runJobs(jobs, { createWorker, setup = null, stage, threads, signal, onProgress = () => {},
  onStep = () => {} }) {
  if (signal?.aborted) return Promise.reject(cancelled());
  if (jobs.length === 0) return Promise.resolve(new Map());
  return new Promise((resolve, reject) => {
    const weight = (job) => job.weight ?? 1;
    const queue = [...jobs].sort((a, b) => weight(b) - weight(a));
    const total = jobs.reduce((sum, job) => sum + weight(job), 0);
    const results = new Map();
    const workers = [];
    let done = 0;

    const finish = (settle, value) => {
      signal?.removeEventListener('abort', cancel);
      for (const worker of workers) worker.terminate();
      settle(value);
    };
    const cancel = () => finish(reject, cancelled());
    signal?.addEventListener('abort', cancel);

    for (let i = 0; i < Math.min(threads, jobs.length); i++) {
      const worker = createWorker();
      workers.push(worker);
      let job;
      const next = () => {
        job = queue.shift();
        if (job) worker.postMessage({ args: job.args });
      };
      const fail = (message) => finish(reject, new Error(`${stage}: ${job?.name ?? 'worker'}: ${message}`));
      worker.onerror = (event) => {
        event.preventDefault();
        fail(event.message ?? 'the worker could not start');
      };
      worker.onmessage = ({ data }) => {
        if (data.step !== undefined) { onStep(data.step, data.note); return; }
        if (data.error !== undefined) { fail(data.error); return; }
        results.set(job.name, data.result);
        done += weight(job);
        onProgress(done / total, job.name);
        if (results.size === jobs.length) finish(resolve, new Map(jobs.map(({ name }) => [name, results.get(name)])));
        else next();
      };
      worker.postMessage({ setup });
      next();
    }
  });
}

function cancelled() {
  return new DOMException('The build was cancelled.', 'AbortError');
}
