#!/usr/bin/env python3
"""Runs the steps of tools/post_codegen.py, with the ones that work file by file on several shares of the tree at once.

  Groups(root, gen, jobs)  .run(script, *args) runs a step, or holds it back while it can join a group; .flush() runs what is held
  pass_groups.py --steps FILE    (a worker) runs the steps of a JSON list [[script, arg, ...], ...] in this process

A step in SPLIT gives, on a share of the shards and of the hot copies (with every other generated file present), exactly the
text it gives on the whole tree. That was measured on this game's tree, not derived from the steps' code: after a change of a
step, of the configuration or of the game's executable, compare a run with jobs > 1 against one with jobs = 1
(tools/payload/test_recompiler_repro.py). A step that checks the tree
checks only its share. A file outside the shares that comes out different in two shares stops the run.
"""
import concurrent.futures
import gc
import json
import os
import re
import runpy
import shutil
import subprocess
import sys
import time

SPLIT = frozenset(name + '.py' for name in '''
byte_loops card_groups direct_calls dot_merge double_stores fixed_ctx float_loads flush_hoist fma_single
fnm_sign fp_sign_ops frame_traffic guest_cas guest_fences hot_layout indirect_calls interlocked
late_forms leaf_locals loop_barriers loop_locals miss_census near_exact pch_cold_traps pch_neon_shuffles
pch_no_volatile prefetch_ahead r1_full_writes r1_local r1_same_returns ro_constants ro_constants_cfg
silent_stores single_floats single_stores ssasr_float_loose ssasr_loose_barriers ssasr_stale_census
stack_forward stack_vectors store_cards tail_calls unhooked_d3d_check vec_byteswap vec_const_fold
vec_cvt_fixed vec_dcbz_zva vec_dp_merge vec_lane_index vec_lvlx_splat vec_prefetch_line vec_shift_whole
vec_unaligned_loads vec_unaligned_stores vmx_float_macros vperm_one_source vsel_neon vupkd3d_neon
'''.split())
SHARED_OUT = re.compile(r'^(?:\w+_recomp\.\d+\.cpp|hot/n_[0-9A-F]{8}\.(?:h|blocks\.json))$')
TOOLS = os.path.dirname(os.path.abspath(__file__))


def run_steps(steps):
    """The steps one after the other in this process, each with fresh modules of tools/. The cyclic garbage collector is
    off: the steps build millions of small objects that stay alive to their end, and going over them again and again took
    a tenth of their time."""
    gc.disable()
    for script, *args in steps:
        for name, module in list(sys.modules.items()):
            path = getattr(module, '__file__', None)
            if name != '__main__' and path and os.path.dirname(os.path.abspath(path)) == TOOLS:
                del sys.modules[name]
        sys.argv = [script, *args]
        if sys.path[0] != TOOLS:
            sys.path.insert(0, TOOLS)
        start = time.monotonic()
        code = 0
        try:
            runpy.run_path(script, run_name='__main__')
        except SystemExit as e:
            code = e.code
            if isinstance(code, str):
                print(code, file=sys.stderr, flush=True)
        if code:
            sys.exit(f'{os.path.basename(script)} failed ({code})')
        print(f'pass_groups: {os.path.basename(script)} {time.monotonic() - start:.1f} s', flush=True)
        gc.collect()


def content(path):
    with open(path, 'rb') as f:
        return f.read()


def untouched(source, copy):
    """The copy was not written since it was made (shutil.copy2 gives it the source's time)."""
    a, b = os.stat(source), os.stat(copy)
    return a.st_size == b.st_size and a.st_mtime_ns == b.st_mtime_ns


def listing(folder):
    out = {}
    for d, _, names in os.walk(folder):
        for n in names:
            path = os.path.join(d, n)
            out[os.path.relpath(path, folder).replace(os.sep, '/')] = path
    return out


def shares(files, count):
    """`count` lists of the files that are split, about equal in size; a copy and its blocks file stay together."""
    groups = {}
    for rel, path in files.items():
        if SHARED_OUT.match(rel):
            groups.setdefault(re.sub(r'\.(?:h|blocks\.json)$', '', rel), []).append((rel, os.path.getsize(path)))
    bins = [[0, []] for _ in range(count)]
    for key in sorted(groups, key=lambda k: (-sum(s for _, s in groups[k]), k)):
        b = min(bins, key=lambda b: b[0])
        b[0] += sum(s for _, s in groups[key])
        b[1] += [rel for rel, _ in groups[key]]
    return [b[1] for b in bins]


class Groups:
    def __init__(self, root, gen, jobs):
        self.root, self.gen, self.jobs = root, os.path.abspath(gen), jobs
        self.held = []
        self.work = os.path.join(root, 'out', 'post_codegen_shares')

    def run(self, script, *args):
        name = os.path.basename(script)
        on_tree = any(os.path.abspath(a).startswith(self.gen) for a in args if not a.startswith('--'))
        if self.jobs > 1 and name in SPLIT and on_tree:
            self.held.append([script, *args])
            return
        self.flush()
        self.start([[script, *args]], None)

    def start(self, steps, log):
        path = os.path.join(self.root, 'out', 'post_codegen_steps%s.json' % ('' if log is None else log[0]))
        with open(path, 'w', encoding='utf-8') as f:
            json.dump(steps, f)
        out = open(log[1], 'w', encoding='utf-8') if log else None
        try:
            code = subprocess.run([sys.executable, os.path.abspath(__file__), '--steps', path], cwd=self.root, stdout=out,
                                  stderr=subprocess.STDOUT if out else None).returncode
        finally:
            if out:
                out.close()
            os.remove(path)
        if code:
            tail = ''
            if log:
                with open(log[1], encoding='utf-8', errors='replace') as f:
                    tail = f.read()[-3000:]
            sys.exit(f'{tail}\npost_codegen: {", ".join(os.path.basename(s[0]) for s in steps)}: failed ({code})')

    def flush(self):
        steps, self.held = self.held, []
        if not steps:
            return
        start = time.monotonic()
        shutil.rmtree(self.work, ignore_errors=True)
        files = listing(self.gen)
        folders, given = [], []
        split = shares(files, self.jobs)
        for k, mine in enumerate(split):
            folder = os.path.join(self.work, str(k), 'generated')
            take = set(mine) | {rel for rel in files if not SHARED_OUT.match(rel)}
            for rel in take:
                to = os.path.join(folder, rel)
                os.makedirs(os.path.dirname(to), exist_ok=True)
                shutil.copy2(files[rel], to)
            folders.append(folder)
            given.append(take)

        def place(arg, folder):
            path = os.path.abspath(arg)
            inside = not arg.startswith('--') and (path == self.gen or path.startswith(self.gen + os.sep))
            return folder + path[len(self.gen):] if inside else arg

        with concurrent.futures.ThreadPoolExecutor(self.jobs) as pool:
            for job in [pool.submit(self.start, [[s[0], *(place(a, folder) for a in s[1:])] for s in steps],
                                    (k, os.path.join(self.work, '%d.log' % k))) for k, folder in enumerate(folders)]:
                job.result()
        self.merge(files, folders, given, steps)
        print('post_codegen: %d steps on %d shares (%s) %.1f s' % (
            len(steps), len(folders), ', '.join(os.path.basename(s[0])[:-3] for s in steps), time.monotonic() - start), flush=True)
        shutil.rmtree(self.work)

    def merge(self, files, folders, given, steps):
        """The shares' files back into the tree. Everything is checked before the first file is written."""
        results = [listing(folder) for folder in folders]
        final, texts, before, gone = {}, {}, {}, set()
        for take, result in zip(given, results):
            gone |= {rel for rel in take if rel not in result}
            for rel, path in result.items():
                if SHARED_OUT.match(rel) and rel in take:
                    final[rel] = path
                    continue
                written = rel not in files or not untouched(files[rel], path)
                if not written and rel not in before:
                    before[rel] = content(files[rel])
                text = content(path) if written else before[rel]
                if texts.setdefault(rel, text) != text:
                    sys.exit('post_codegen: %s differs between two shares: one of %s does not work file by file any more '
                             '(tools/pass_groups.py, SPLIT)' % (rel, ', '.join(os.path.basename(s[0]) for s in steps)))
                final.setdefault(rel, path)
        if gone & set(final):
            sys.exit('post_codegen: %s: deleted in one share only' % ', '.join(sorted(gone & set(final))[:4]))
        for rel, path in final.items():
            if rel in files and untouched(files[rel], path):
                continue
            to = os.path.join(self.gen, rel)
            os.makedirs(os.path.dirname(to), exist_ok=True)
            os.replace(path, to)
        for rel in gone:
            os.remove(files[rel])


if __name__ == '__main__':
    if len(sys.argv) != 3 or sys.argv[1] != '--steps':
        sys.exit(__doc__)
    run_steps(json.load(open(sys.argv[2], encoding='utf-8')))
