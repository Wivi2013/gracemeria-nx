// The worker's part of the shader stage: the translated GLSL through the repository's Python passes, and the package.
import { put, toolAt } from './tool.js';
import { describeShaders, shaderCache, toGlsl, toSpirv } from '../shaders.js';

let python;
function passes({ pyodide, scripts }) {
  python ??= (async () => {
    const { loadPyodide } = await import(new URL('pyodide.mjs', pyodide).href);
    const py = await loadPyodide({ indexURL: pyodide });
    for (const [name, bytes] of scripts) put(py.FS, `/tools/${name}`, bytes);
    py.runPython(`
import sys
sys.path.insert(0, '/tools')
import deko3d_glsl, deko3d_glsl_opt, shader_package

def finished(name, text):
    stage = 'frag' if name.startswith('ps_') else 'vert'
    text, _ = deko3d_glsl.convert(text, stage, deko3d_glsl.DEFAULT_UBO_MAP, 'handle')
    return deko3d_glsl_opt.optimise(text, stage=stage, name=name[3:])

def package(shaders, table):
    version1 = shader_package.version1_package({name: bytes(text) for name, text in shaders.to_py().items()})
    return shader_package.installed_package(version1, table)`);
    return py;
  })();
  return python;
}

export const shaderTasks = {
  async describe({ shaders, header }, { toolchain }) {
    return describeShaders(await toolAt(toolchain, 'xenos-recomp'), shaders, header);
  },

  // Some containers -> Map of name -> the finished GLSL.
  async translate({ shaders, header }, setup) {
    const spirv = await toSpirv(await toolAt(setup.toolchain, 'xenos-recomp'), new Map(shaders.entries()), header);
    const glsl = await toGlsl(await toolAt(setup.toolchain, 'spirv-cross'), spirv);
    const finished = (await passes(setup)).globals.get('finished'), encoder = new TextEncoder();
    return new Map([...glsl].map(([name, text]) => [name, encoder.encode(finished(name, text))]));
  },

  async cache({ glsl, lines }, { toolchain }) {
    return shaderCache(await toolAt(toolchain, 'shader-cache'), glsl, lines);
  },

  async package({ glsl, table }, setup) {
    const result = (await passes(setup)).globals.get('package')(glsl, table);
    const bytes = result.toJs();
    result.destroy();
    return bytes;
  },
};
