// The build's Web Worker: pipeline.js names the task and gives its inputs.
import { serve } from './serve.js';
import { put, readTree, start, toolAt } from './tool.js';
import { localize, localizeShare } from './localize.js';
import { shaderTasks } from './shader_stage.js';

const WORK = '/w';

// `command`: a payload argument file's lines, `values`: what its $NAMES stand for (a list becomes several arguments).
function fill(command, values) {
  return command.flatMap((line) => values[line] ?? line);
}

const tasks = {
  ...shaderTasks,
  // The XEX and its update -> app/generated and the image dump, as a Map of path in the repository -> bytes.
  async recompile({ files, command }, { toolchain }) {
    const { FS, run } = await start(await toolAt(toolchain, 'rexglue'), 'rexglue',
      { environment: { REXGLUE_DUMP_IMAGE: `${WORK}/out/renut_image.bin` } });
    for (const [path, bytes] of files) put(FS, `${WORK}/${path}`, bytes);
    FS.mkdirTree(`${WORK}/out`);
    FS.chdir(`${WORK}/app`);
    run(command);
    const made = new Map([['out/renut_image.bin', FS.readFile(`${WORK}/out/renut_image.bin`)]]);
    for (const [path, bytes] of readTree(FS, `${WORK}/app/generated`)) made.set(`app/generated/${path}`, bytes);
    return made;
  },

  localize,
  localizeShare,

  // One source file -> its object, or the precompiled header.
  async compile({ command, source, output, extra }, { toolchain, files }) {
    const { FS, run } = await start(await toolAt(toolchain, 'clang'), 'clang', { thisProgram: '/bin/clang++' });
    for (const [path, bytes] of files) put(FS, `${WORK}/${path}`, bytes);
    for (const [path, bytes] of extra ?? []) put(FS, `${WORK}/${path}`, bytes);
    FS.chdir(WORK);
    run([...fill(command, { $SRC: source, $OUT: output, $PCH: 'renut_pch.pch' }), '-resource-dir', 'res']);
    return FS.readFile(output);
  },

  async link({ command, files, objects }, { toolchain }) {
    const { FS, run } = await start(await toolAt(toolchain, 'lld'), 'lld', { thisProgram: 'ld.lld' });
    for (const [path, bytes] of files) put(FS, `${WORK}/${path}`, bytes);
    FS.chdir(WORK);
    run(fill(command, { $OUT: 'renut.elf', $GAME_OBJS: objects }));
    return FS.readFile('renut.elf');
  },
};

serve(({ task, ...args }, setup, report) => tasks[task](args, setup, report));
