// Runs the payload's Python tests that need the browser's Python (Pyodide): node installer/tests/python.test.js
import { readFileSync } from 'node:fs';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { join } from 'node:path';

const repo = fileURLToPath(new URL('../../', import.meta.url));
const pyodide = process.env.PYODIDE ?? join(repo, '../work/pyodide/dist/pyodide');
const { loadPyodide } = await import(pathToFileURL(join(pyodide, 'pyodide.mjs')).href);
const python = await loadPyodide();
python.FS.mkdirTree('/repo/tools/payload');
for (const name of ['shader_package.py', 'check_payload.py', 'test_shader_package.py']) {
  python.FS.writeFile(`/repo/tools/payload/${name}`, readFileSync(join(repo, 'tools/payload', name)));
}
const passed = python.runPython(`
import sys, unittest
sys.path.insert(0, '/repo/tools/payload')
result = unittest.TextTestRunner(sys.stdout).run(unittest.defaultTestLoader.loadTestsFromName('test_shader_package'))
result.wasSuccessful()`);
if (!passed) process.exitCode = 1;
