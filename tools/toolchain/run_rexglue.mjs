// node run_rexglue.mjs <toolchain folder> <app folder> <output folder>: recompiles in WebAssembly, as the browser does
import { readFileSync, readdirSync, statSync, mkdirSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { pathToFileURL } from "node:url";

const [toolchain, app, out] = process.argv.slice(2);
const { default: create } = await import(pathToFileURL(join(toolchain, "rexglue.js")).href);
const lines = [];
const module = await create({
  print: (line) => lines.push(line),
  printErr: (line) => lines.push(line),
  thisProgram: "rexglue",
  preRun: [(m) => { m.ENV.REXGLUE_DUMP_IMAGE = "/out/renut_image.bin"; }],
});
const { FS } = module;

function copyIn(from, to) {
  if (statSync(from).isDirectory()) {
    FS.mkdirTree(to);
    for (const name of readdirSync(from)) copyIn(join(from, name), `${to}/${name}`);
  } else FS.writeFile(to, readFileSync(from));
}
function copyOut(from, to) {
  if (FS.isDir(FS.stat(from).mode)) {
    mkdirSync(to, { recursive: true });
    for (const name of FS.readdir(from)) if (name !== "." && name !== "..") copyOut(`${from}/${name}`, join(to, name));
  } else { mkdirSync(dirname(to), { recursive: true }); writeFileSync(to, FS.readFile(from)); }
}

copyIn(app, "/app");
FS.mkdirTree("/out");
FS.chdir("/app");
const started = performance.now();
const status = module.callMain(["codegen", "--ignore-stamp", "renut_manifest.toml"]);
console.log(lines.join("\n"));
console.log(`status ${status}, ${((performance.now() - started) / 1000).toFixed(1)} s`);
if (status !== 0) process.exit(1);
copyOut("/app/generated", join(out, "generated"));
copyOut("/out/renut_image.bin", join(out, "renut_image.bin"));
