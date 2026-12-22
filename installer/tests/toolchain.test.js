// The WebAssembly tools must write the same bytes as native LLVM 19.1.5 (fixtures/expected.json).
// ?toolchain=<folder> names the unpacked ac6-toolchain.zip.
const base = new URL(new URLSearchParams(location.search).get("toolchain") ?? "../../out/toolchain/", location.href);
const fixtures = new URL("fixtures/", location.href);
const log = document.getElementById("log");

async function get(url) {
  const response = await fetch(url);
  if (!response.ok) throw new Error(`${url.pathname}: ${response.status}`);
  return new Uint8Array(await response.arrayBuffer());
}
const lines = async (name) =>
  new TextDecoder().decode(await get(new URL(name, fixtures))).split(/\r?\n/).filter(Boolean);
const sha256 = async (bytes) =>
  [...new Uint8Array(await crypto.subtle.digest("SHA-256", bytes))].map((b) => b.toString(16).padStart(2, "0")).join("");
function equal(actual, expected, what) {
  if (actual !== expected) throw new Error(`${what}: got ${actual}, expected ${expected}`);
}

async function run(tool, args, files = {}, output = null) {
  const text = [];
  const { default: create } = await import(new URL(`${tool}.js`, base));
  const module = await create({
    noInitialRun: true,
    locateFile: (name) => new URL(name, base).href,
    print: (line) => text.push(line),
    printErr: (line) => text.push(line),
    thisProgram: tool === "lld" ? "ld.lld" : tool,
  });
  for (const [path, bytes] of Object.entries(files)) {
    module.FS.mkdirTree(path.slice(0, path.lastIndexOf("/")) || "/");
    module.FS.writeFile(path, bytes);
  }
  module.FS.mkdirTree("/work");
  module.FS.chdir("/work");
  const status = module.callMain(args);
  if (status !== 0) throw new Error(`${tool} returned ${status}: ${text.join("\n")}`);
  return { text: text.join("\n"), bytes: output && module.FS.readFile(output) };
}

let expected, manifest;
const objects = {};
const tests = {
  async "clang writes native clang's objects"() {
    const headers = {};
    for (const name of Object.keys(manifest.files).filter((n) => n.startsWith("clang-include/")))
      headers[`/resource/include/${name.slice("clang-include/".length)}`] = await get(new URL(name, base));
    for (const name of ["hello", "mix"]) {
      const source = await get(new URL(`${name}.cpp`, fixtures));
      const args = [...(await lines("flags.txt")), "-resource-dir", "/resource", `${name}.cpp`, "-o", `${name}.o`];
      objects[name] = (await run("clang", args, { ...headers, [`/work/${name}.cpp`]: source }, `/work/${name}.o`)).bytes;
      equal(await sha256(objects[name]), expected[`${name}.o`], `${name}.o`);
    }
  },
  async "lld writes native lld's program"() {
    const files = { "/work/hello.o": objects.hello, "/work/mix.o": objects.mix };
    const args = [...(await lines("link.txt")), "hello.o", "mix.o", "-o", "hello.elf"];
    equal(await sha256((await run("lld", args, files, "/work/hello.elf")).bytes), expected["hello.elf"], "hello.elf");
  },
  async "the recompiler starts"() {
    const { text } = await run("rexglue", ["--version"]);
    if (!text.includes(expected.rexglue)) throw new Error(`unexpected text: ${text}`);
  },
  async "the shader tools start"() {
    const { text } = await run("spirv-cross", ["--revision"]);
    if (!text.includes("revision")) throw new Error(`unexpected text: ${text}`);
    await run("xenos-recomp", []);  // its usage text has no line end, so only the status shows
    const cache = await run("shader-cache", ["/in", "/list.txt", "/cache.bin"], {
      "/list.txt": new TextEncoder().encode("vs_0 901=2\n"),
      "/in/vs_0.glsl": new TextEncoder().encode("#version 460\n#ifndef SPIRV_CROSS_CONSTANT_ID_901\n"
        + "#define SPIRV_CROSS_CONSTANT_ID_901 1u\n#endif\n"
        + "void main() { gl_Position = vec4(float(SPIRV_CROSS_CONSTANT_ID_901)); }\n"),
    }, "/cache.bin");
    equal(new TextDecoder().decode(cache.bytes.subarray(0, 4)), "BDKC", "the cache's first bytes");
    equal(new TextDecoder().decode(cache.bytes.subarray(36, 40)), "DKSH", "the first shader's first bytes");
  },
};

const results = {};
try {
  expected = JSON.parse(new TextDecoder().decode(await get(new URL("expected.json", fixtures))));
  manifest = JSON.parse(new TextDecoder().decode(await get(new URL("toolchain.json", base))));
  for (const [name, test] of Object.entries(tests)) {
    const start = performance.now();
    try { await test(); results[name] = "pass"; } catch (error) { results[name] = `FAIL ${error.message}`; }
    log.textContent += `${results[name]}  ${name} (${Math.round(performance.now() - start)} ms)\n`;
  }
} catch (error) {
  results.setup = `FAIL ${error.message}`;
  log.textContent += `${results.setup}\n`;
}
window.testResults = results;
document.title = Object.values(results).every((r) => r === "pass") ? "PASS" : "FAIL";
