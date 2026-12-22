// The worker's side of pool.js: answers each job with handle(args, setup, report), or with the error it threw. An error
// in an async handler would otherwise never reach the page, and the build would wait forever.

export function serve(handle) {
  let setup;
  const report = (step, note) => postMessage({ step, note });
  globalThis.onmessage = async ({ data }) => {
    if ('setup' in data) { setup = data.setup; return; }
    try {
      const result = await handle(data.args, setup, report);
      postMessage({ result }, result?.buffer instanceof ArrayBuffer ? [result.buffer] : []);
    } catch (error) {
      postMessage({ error: String(error?.message ?? error) });
    }
  };
}
