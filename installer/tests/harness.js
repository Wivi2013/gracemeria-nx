// Runs in a page (results in #log, document.title and window.testResults) and in Node.
const inPage = typeof document !== 'undefined';

export async function fixture(name) {
  const url = new URL(`fixtures/${name}`, import.meta.url);
  if (!inPage) return new Uint8Array(await (await import('node:fs/promises')).readFile(url));
  const response = await fetch(url);
  if (!response.ok) throw new Error(`${name}: ${response.status}`);
  return new Uint8Array(await response.arrayBuffer());
}

export async function sha256(bytes) {
  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  return [...digest].map((b) => b.toString(16).padStart(2, '0')).join('');
}

export function equal(actual, expected) {
  if (actual !== expected) throw new Error(`got ${actual}, expected ${expected}`);
}

export function throws(action, message) {
  try { action(); } catch (error) {
    if (error.message.includes(message)) return;
    throw new Error(`threw "${error.message}", expected "${message}"`);
  }
  throw new Error(`did not throw "${message}"`);
}

export async function run(tests) {
  const results = {};
  for (const [name, test] of Object.entries(tests)) {
    try { await test(); results[name] = 'pass'; } catch (error) { results[name] = `FAIL ${error.message}`; }
    const line = `${results[name]}  ${name}`;
    if (inPage) document.getElementById('log').textContent += `${line}\n`; else console.log(line);
  }
  const passed = Object.values(results).every((r) => r === 'pass');
  if (inPage) { window.testResults = results; document.title = passed ? 'PASS' : 'FAIL'; }
  else if (!passed) process.exitCode = 1;
}
