#!/usr/bin/env python3
"""banjo-nx: the post-codegen steps of the optimised codegen (from sa2-nx's tools/post_codegen.py; docs/enhancements.md,
"Build-time"). Run after EVERY codegen: app/CMakeLists.txt appends this script to the generated renut_codegen command,
because the PC build re-runs the generator by itself whenever an input changes (renut_config.toml, the xex, the
generator) and that would otherwise drop the steps silently. Banjo ships only the optimised codegen (one NRO).

The sequence is sa2-nx's (its three CPU rounds of 2026-10-12, docs/enhancements.md "sa2-nx's CPU rounds"), on Banjo's one
flat tree (app/generated), with its localized native copies as the last step (2026-10-13):

  - tools/pch_no_volatile.py + tools/loop_barriers.py (required together: without barriers GCC turns guest polling
    loops into infinite loops);
  - tools/indirect_calls.py: every `bctrl` tagged with its site (PC census) and the sites of
    app/indirect_promotions.txt as guarded direct calls. Before loop_barriers.py (a loop needs no barrier when every
    way round it passes an indirect call, and a promoted call is no longer one) and before direct_calls.py;
  - tools/pch_cold_traps.py: the pch's trap helper out of line and cold;
  - tools/direct_calls.py --redo (calls between unhooked functions become direct, so GCC can inline them);
  - sasrt-nx's steps: tools/guest_cas.py (compare-and-swap without the legacy builtin's trailing `dmb ish` on
    AArch64), tools/flush_mode_flow.py (flush-mode checks the control flow and the callees fix: nothing on the Switch,
    still tested in the PC build; after direct_calls.py, whose --redo can turn a direct call back into a hooked one),
    tools/vec_byteswap.py (guest vector byte reversal without a table lookup on AArch64), tools/pch_neon_shuffles.py;
  - tools/ro_constants.py (loads from the image's read-only data as constants, the XEX's import records excepted
    with --xex; before float_loads.py),
    tools/float_loads.py (a single-precision load straight into a float register), tools/frame_traffic.py (only marks
    prologue statements: its elisions are opt-in and OFF, sa2-nx found them not exact);
  - tools/loop_locals.py (the ctx registers of a call-free loop as locals for the length of the loop), then
    tools/leaf_locals.py (the ctx registers of leaf functions with loops; it renames registers);
  - from sasrt-nx's round of 2026-10-14: tools/fp_sign_ops.py, tools/leaf_dead_stores.py, tools/single_floats.py,
    tools/vperm_one_source.py (a vperm of one vector as a one-register lookup;
    simde_mm_perm1_epi8_ in sdk/include/rex/ppc/intrinsics.h, sdk/tests/vmx_helpers_neon_test.cpp),
    tools/inline_memcalls.py (memcpy / memset of a constant size up to 64 bytes inline; sdk/include/rex/ppc/memcalls.h,
    sdk/tests/memcalls_test.cpp), tools/vec_unaligned_stores.py (stvlx / stvrx as a few stores instead of byte
    loops; sdk/include/rex/ppc/vec_unaligned.h, sdk/tests/vec_unaligned_test.cpp);
  - tools/ro_constants_cfg.py (2026-10-16): the read-only constants over the control-flow graph (after a label);
  - tools/localize_native.py --list: the localized native copies of the hot functions of
    app/src/cpu/hot/localized.txt, into app/generated/hot (app/src/cpu/banjo_hot_guest.cpp includes them);
  - tools/store_cards.py (2026-10-19): every guest store outside the stack also marks its 4 KB page's store card, last
    of all (Renut proves its cached vertex and index copies by the cards; REX_STORE_CARDS_OFF compiles them out);
  - app/generated/codegen_flavor.txt (the build's name in the "[enhancements]" log line).

ro_constants.py and the entry modes of flush_mode_flow.py need the generator's image dump, out/renut_image.bin: the
generator writes it when REXGLUE_DUMP_IMAGE names it (tools/pc_env.bat sets that for every PC build).

Every step takes its own work back out first, so the sequence can run again on a tree these same steps made: the second run
gives the same statements, in a slightly more cautious form in a few dozen files (exact; for a release, one run on fresh
code). Over a tree that OTHER versions of the steps made it warns, at its start and at its end (port 762,
tools/codegen_stamp.py): generate the code again first. RENUT_POST_CODEGEN_STRICT=1 stops there.

  python tools/post_codegen.py [--gen <generated folder>]
"""
import glob
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import codegen_stamp
import pass_groups


def gen_file(gen, suffix):
    """renut-ultimate (2026-11-19, port 186; found by sasrt-nx's sync): the generator names its files after the project
    (<project>_pch.h, <project>_init.cpp, <project>_recomp.N.cpp): renut_ in the base, a port's own name otherwise."""
    for name in sorted(os.listdir(gen)):
        m = re.fullmatch(r'(\w+)_recomp\.\d+\.cpp', name)
        if m:
            return os.path.join(gen, m.group(1) + '_' + suffix)
    return os.path.join(gen, 'renut_' + suffix)


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP = os.path.join(ROOT, 'app')
GEN = os.path.join(APP, 'generated')
IMAGE = os.path.join(ROOT, 'out', 'renut_image.bin')
PROMOTIONS = os.path.join(APP, 'indirect_promotions.txt')
HOOK_TOMLS = [APP, os.path.join(APP, 'config', 'renut_hooks.toml'), os.path.join(APP, 'config', 'renut_gpu_funcs.toml'),
              os.path.join(APP, 'config', 'renut_crt.toml')]


def module_folders(gen, scratch):
    """dmc_devil-nx (DMC-12, its docs/dmc_devil-notes.md: "tools/post_codegen.py omitted app/generated/ntjobcode/ (NTJobCode.xex,
    515 functions running MorphTargetBlending / CPUSkinningJob), leaving all 4,320 non-stack guest stores without store
    cards while Switch banjo_renut_store_cards = true skipped re-uploading mutated morph VBs"): the folders of a game's
    other modules (a manifest's [[modules]], the codegen's dll_targets.cmake). Each has its own <project>_recomp.N.cpp
    files and one <project>_pch.h, so store_cards.py runs on it as on the main tree. Found as gen's subfolders (the
    codegen's usual "generated/<module>") and, on the real tree, as the manifest's out_directory_path of each [[modules]]
    entry. DMC_MODULE_CARDS=0 in the environment: none (as before). Nothing found: nothing changes."""
    if os.environ.get('DMC_MODULE_CARDS', '1') == '0':
        return []
    candidates = [os.path.join(gen, name) for name in sorted(os.listdir(gen)) if name != 'hot']
    if not scratch:
        try:
            text = open(os.path.join(APP, 'renut_manifest.toml'), encoding='utf-8').read()
        except OSError:
            text = ''
        for block in re.split(r'(?m)^\s*\[\[modules\]\]\s*$', text)[1:]:
            block = re.split(r'(?m)^\s*\[', block, maxsplit=1)[0]
            m = re.search(r'(?m)^\s*out_directory_path\s*=\s*"([^"]+)"', block)
            if m:
                candidates.append(os.path.join(APP, m.group(1)))
    found = []
    for folder in candidates:
        folder = os.path.normpath(os.path.abspath(folder))
        if folder in found or not os.path.isdir(folder) or folder == os.path.normpath(os.path.abspath(gen)):
            continue
        if glob.glob(os.path.join(folder, '*_recomp.*.cpp')) and len(glob.glob(os.path.join(folder, '*_pch.h'))) == 1:
            found.append(folder)
    return found


LR_WRITE_SAME_ALL = os.environ.get('RENUT_LR_WRITE_SAME_ALL', '1') != '0'


JOBS = int(os.environ.get('RENUT_POST_CODEGEN_JOBS', '1'))
GROUPS = None
FRESH = False


def run(*args):
    """One step. On freshly generated code there is nothing to take back out: the --restore steps are left out. With
    RENUT_POST_CODEGEN_JOBS=N the steps that work file by file run on N shares of the tree at once (tools/pass_groups.py)."""
    if FRESH and '--restore' in args:
        return
    if GROUPS is not None and os.path.abspath(args[0]) != os.path.abspath(__file__):
        GROUPS.run(*args)
        return
    start = time.monotonic()
    result = subprocess.run([sys.executable, *args], cwd=ROOT)
    print(f'post_codegen: step {os.path.basename(args[0])} {" ".join(a for a in args[1:] if a.startswith("--"))} '
          f'{time.monotonic() - start:.1f} s', flush=True)
    if result.returncode != 0:
        sys.exit(f'post_codegen: {os.path.basename(args[0])} failed ({result.returncode})')


def game_xex():
    """Port 412 (2026-11-30; tekken6-nx v1.0.1's game_xex, github.com/xsaja/tekken6-nx 6b29114e): the executable the
    manifest names (app/renut_manifest.toml's file_path, relative to app/), so a port whose game folder lives outside
    the repository gets it too. Without it ro_constants ran without --xex and folded the loads of the XEX's import
    records into constants (not exact: Tekken 6 counted 478). Hardened: no manifest, no file_path in it, or no file
    there, and it is app/assets/default.xex, as before."""
    fallback = os.path.join(APP, 'assets', 'default.xex')
    try:
        manifest = open(os.path.join(APP, 'renut_manifest.toml'), encoding='utf-8').read()
    except OSError:
        return fallback
    m = re.search(r'^\s*file_path\s*=\s*"([^"]+)"', manifest, re.M)
    if not m:
        return fallback
    path = os.path.normpath(os.path.join(APP, m.group(1)))
    return path if os.path.isfile(path) else fallback


def module_passes():
    """Port 692 (Street12-NX v0.91.0, 2026-11-28): {normcase(module folder): (its image dump, its XEX)} for each [[modules]]
    entry of app/renut_manifest.toml whose dump the generator wrote (out/renut_image.<XEX file stem>.bin, which
    project_recompiler.cpp writes beside the main dump). Hardened: no manifest, a block without out_directory_path or
    file_path, or a dump or XEX that is not there: that module is not in the answer (it gets its store cards only,
    as before)."""
    try:
        text = open(os.path.join(APP, 'renut_manifest.toml'), encoding='utf-8').read()
    except OSError:
        return {}
    found = {}
    for block in re.split(r'(?m)^\s*\[\[modules\]\]\s*$', text)[1:]:
        block = re.split(r'(?m)^\s*\[', block, maxsplit=1)[0]
        out = re.search(r'(?m)^\s*out_directory_path\s*=\s*"([^"]+)"', block)
        path = re.search(r'(?m)^\s*file_path\s*=\s*"([^"]+)"', block)
        if not out or not path:
            continue
        xex = os.path.normpath(os.path.join(APP, path.group(1)))
        stem = os.path.splitext(os.path.basename(xex))[0]
        image = os.path.join(os.path.dirname(IMAGE), 'renut_image.' + stem + '.bin')
        if os.path.isfile(image) and os.path.isfile(xex):
            found[os.path.normcase(os.path.normpath(os.path.abspath(os.path.join(APP, out.group(1)))))] = (image, xex)
    return found


def tool(name):
    return os.path.join(ROOT, 'tools', name)


def per_game_list(name, step):
    """Port 747: app/config/NAME, or None (said once) when this game has none: its step is skipped."""
    path = os.path.join(APP, 'config', name)
    if os.path.isfile(path):
        return path
    print(f'post_codegen: no app/config/{name}: {step} skipped (a list measured per game)', flush=True)
    return None


def finish():
    """Runs the steps still held back: before anything here reads what they write."""
    if GROUPS is not None:
        GROUPS.flush()


def main():
    global IMAGE, GROUPS, FRESH
    gen = sys.argv[sys.argv.index('--gen') + 1] if '--gen' in sys.argv else GEN
    scratch = os.path.abspath(gen) != os.path.abspath(GEN)
    module_run = '--image' in sys.argv
    if module_run:
        IMAGE = os.path.abspath(sys.argv[sys.argv.index('--image') + 1])
    xex_arg = os.path.abspath(sys.argv[sys.argv.index('--xex') + 1]) if '--xex' in sys.argv else None
    pch = gen_file(gen, 'pch.h')
    if not os.path.isfile(IMAGE):
        sys.exit('post_codegen: out/renut_image.bin is missing (the image dump of the code generator): run the PC '
                 'build through tools\\pc_env.bat, which sets REXGLUE_DUMP_IMAGE, or set it for one codegen run')
    xex = xex_arg or game_xex()
    xexp = xex + 'p'
    if os.path.isfile(xexp) and os.path.getmtime(xexp) > os.path.getmtime(IMAGE):
        sys.exit('post_codegen: out/renut_image.bin is older than app/assets/default.xexp: run the code generator with '
                 'REXGLUE_DUMP_IMAGE set (tools\\pc_env.bat does) so it writes the dump of the patched image again')
    if os.path.isfile(xex) and os.path.getmtime(xex) > os.path.getmtime(IMAGE):
        sys.exit('post_codegen: out/renut_image.bin is older than app/assets/default.xex: run the code generator with '
                 'REXGLUE_DUMP_IMAGE set (tools\\pc_env.bat does) so it writes the dump again')
    os.environ.setdefault('REXSDK_DIR', os.path.join(ROOT, 'sdk'))
    tools_now = codegen_stamp.digest(os.path.join(ROOT, 'tools'))
    tree = codegen_stamp.state(gen, tools_now)
    if tree == 'other':
        print(codegen_stamp.WARNING, flush=True)
        if os.environ.get('RENUT_POST_CODEGEN_STRICT') == '1':
            sys.exit(1)
    if codegen_stamp.header(gen, tree) and tree == 'other':
        print('post_codegen: the generated header put back as it was before any step (post_codegen.pch)', flush=True)
    FRESH = tree == 'fresh'
    GROUPS = pass_groups.Groups(ROOT, gen, JOBS)
    run(tool('fixed_ctx.py'), '--gen', gen, '--restore')
    run(tool('stack_vectors.py'), '--gen', gen, '--restore')
    run(tool('tiny_calls.py'), '--gen', gen, '--restore')
    run(tool('late_forms.py'), '--gen', gen, '--restore')
    run(tool('silent_stores.py'), '--gen', gen, '--restore')
    run(tool('interlocked.py'), '--gen', gen, '--restore')
    run(tool('byte_loops.py'), '--gen', gen, '--restore')
    run(tool('prefetch_ahead.py'), '--gen', gen, '--restore')
    run(tool('vec_unaligned_loads.py'), '--gen', gen, '--restore')
    run(tool('dot_merge.py'), '--gen', gen, '--restore')
    run(tool('gen_card_runs.py'), '--gen', gen, '--restore')
    run(tool('tail_calls.py'), '--gen', gen, '--restore')
    run(tool('r1_full_writes.py'), '--gen', gen, '--restore')
    run(tool('double_stores.py'), '--gen', gen, '--restore')
    run(tool('single_stores.py'), '--gen', gen, '--restore')
    run(tool('vec_dcbz_zva.py'), '--gen', gen, '--restore')
    run(tool('store_cards.py'), '--gen', gen, '--restore')
    run(tool('stack_stores.py'), '--gen', gen, '--restore')
    run(tool('switch_goto.py'), '--gen', gen, '--restore')
    run(tool('r1_local.py'), '--gen', gen, '--restore')
    run(tool('lr_preserve.py'), '--gen', gen, '--out', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs'), '--restore')
    run(tool('flush_hoist.py'), '--gen', gen, '--restore')
    run(tool('inline_leaves.py'), '--gen', gen, '--restore')
    run(tool('vsel_neon.py'), '--gen', gen, '--restore')
    run(tool('hot_layout.py'), '--gen', gen, '--restore')
    run(tool('stack_forward.py'), '--gen', gen, '--restore')
    run(tool('call_reloads.py'), '--gen', gen, '--restore')
    run(tool('fnm_sign.py'), '--gen', gen, '--restore')
    run(tool('pch_no_volatile.py'), pch)
    promotions = (os.path.join(APP, 'indirect_promotions.%s.txt' % os.path.basename(os.path.normpath(gen)))
                  if module_run else PROMOTIONS)
    run(tool('indirect_calls.py'), '--gen', gen, '--promote', promotions)
    run(tool('ssasr_loose_barriers.py'), '--gen', gen, '--restore')
    run(tool('ssasr_stale_census.py'), '--gen', gen, '--restore')
    run(tool('loop_barriers.py'), gen)
    run(tool('pch_cold_traps.py'), pch)
    run(tool('direct_calls.py'), '--redo', '--gen', gen)
    run(tool('guest_cas.py'), '--gen', gen)
    run(tool('guest_fences.py'), '--gen', gen)
    run(tool('flush_mode_flow.py'), '--redo', '--gen', gen, '--image', IMAGE, '--tomls', *HOOK_TOMLS)
    run(tool('vec_byteswap.py'), '--gen', gen)
    run(tool('pch_neon_shuffles.py'), pch)
    xex = xex_arg or game_xex()
    run(tool('ro_constants.py'), '--gen', gen, '--image', IMAGE, *(['--xex', xex] if os.path.isfile(xex) else []))
    run(tool('float_loads.py'), '--gen', gen)
    run(tool('frame_traffic.py'), '--gen', gen)
    run(tool('loop_locals.py'), '--gen', gen)
    run(tool('leaf_locals.py'), '--gen', gen)
    run(tool('vperm_one_source.py'), '--gen', gen)
    run(tool('fp_sign_ops.py'), '--gen', gen)
    run(tool('leaf_dead_stores.py'), '--gen', gen, '--image', IMAGE)
    run(tool('single_floats.py'), '--gen', gen)
    run(tool('inline_memcalls.py'), '--gen', gen)
    run(tool('vec_unaligned_stores.py'), '--gen', gen)
    run(tool('vec_lane_index.py'), '--gen', gen)
    run(tool('vec_cvt_fixed.py'), '--gen', gen)
    run(tool('vec_prefetch_line.py'), '--gen', gen)
    run(tool('vec_lvlx_splat.py'), '--gen', gen)
    run(tool('vec_shift_whole.py'), '--gen', gen)
    run(tool('ro_constants_cfg.py'), '--gen', gen, '--image', IMAGE, *(['--xex', xex] if os.path.isfile(xex) else []))
    if os.environ.get('BANJO_DEAD_DEFS_HOLD'):
        print('post_codegen: dead_ctx_defs.py held (BANJO_DEAD_DEFS_HOLD)')
    elif os.environ.get('BANJO_DEAD_DEFS_OFF'):
        run(tool('dead_ctx_defs.py'), '--gen', gen, '--restore-only')
    else:
        run(tool('dead_ctx_defs.py'), '--gen', gen, '--image', IMAGE,
            *([] if os.environ.get('BANJO_DEAD_DEFS_NO_ABI') else ['--abi-indirect']))
    run(tool('flush_hoist.py'), '--gen', gen)
    run(tool('vupkd3d_neon.py'), '--gen', gen)
    run(tool('vmx_float_macros.py'), '--gen', gen)
    run(tool('fma_single.py'), '--gen', gen)
    run(tool('fnm_sign.py'), '--gen', gen)
    run(tool('ssasr_float_loose.py'), '--gen', gen)
    run(tool('stack_forward.py'), '--gen', gen)
    run(tool('float_loads.py'), '--gen', gen, '--any-mode', '--doubles')
    run(tool('near_exact.py'), '--gen', gen)
    if os.environ.get('SSASR_CALL_RELOADS', '1') != '0':
        run(tool('call_reloads.py'), '--gen', gen)
    if not scratch:
        run(tool('stack_stores.py'), '--gen', gen, '--image', IMAGE)
        if LR_WRITE_SAME_ALL:
            run(tool('lr_preserve.py'), '--gen', gen, '--out', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs'),
                '--assume-indirect', '--validate-indirect', IMAGE, '--rewrite')
        run(tool('r1_preserve.py'), '--gen', gen, '--out', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'strict'),
            *(['--out-indirect', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'assumed_early')]
              if os.environ.get('RENUT_LOCALIZE_R1_ASSUMED', '1') != '0' else []))
        run(tool('prefetch_ahead.py'), '--gen', gen)
        run(tool('silent_stores.py'), '--gen', gen, '--mark')
        run(tool('reg_liveness.py'), '--gen', gen, '--image', IMAGE)
        run(tool('hand_live_out.py'), '--gen', gen)
        run(tool('localize_native.py'), '--gen', gen, '--list', '--bulk')
        if os.environ.get('RENUT_PACK2101010_OFF') != '1':
            run(tool('pack2101010_neon.py'), '--hot', os.path.join(gen, 'hot'))
        finish()
        if os.path.isfile(os.path.join(gen, 'hot', 'n_82B6A678.h')):
            run(tool('limiter_lazy_log10.py'), '--hot', os.path.join(gen, 'hot'))
        run(tool('pgo_cold_copies.py'), '--gen', gen)
    finish()
    init_cpp = gen_file(gen, 'init.cpp')
    init_text = open(init_cpp, encoding='utf-8', errors='ignore').read() if os.path.isfile(init_cpp) else ''
    if 'sub_8299D480' in init_text:
        run(tool('switch_goto.py'), '--gen', gen, '--thread', '--only',
            'sub_8299D480,sub_829A75E8,sub_8299E2E8,sub_82C3D4E8,sub_829AA068')
    proofs = os.path.join(ROOT, 'out', 'cpu_aggressive_proofs')
    if not LR_WRITE_SAME_ALL and per_game_list('lr_write_same_choice.json', 'lr_preserve.py'):
        run(tool('lr_preserve.py'), '--gen', gen, '--out', proofs, '--assume-indirect', '--rewrite',
            '--only-file', os.path.join(APP, 'config', 'lr_write_same_choice.json'))
    if os.environ.get('BLUR_NX_R1_ASSUME') == '1':
        run(tool('r1_preserve.py'), '--gen', gen, '--out', os.path.join(proofs, 'strict'))
        run(tool('r1_preserve.py'), '--gen', gen, '--out', os.path.join(proofs, 'assumed'), '--indirect-preserve', '--near-exact')
    else:
        run(tool('r1_preserve.py'), '--gen', gen, '--out', os.path.join(proofs, 'strict'), '--out-indirect', os.path.join(proofs, 'assumed'))
    if per_game_list('r1_local_choice.json', 'r1_local.py'):
        run(tool('r1_local.py'), '--gen', gen, '--proof-strict', os.path.join(proofs, 'strict', 'r1_preserve.json'),
            '--proof-assumed', os.path.join(proofs, 'assumed', 'r1_preserve.json'),
            '--only-file', os.path.join(APP, 'config', 'r1_local_choice.json'))
    run(tool('vsel_neon.py'), '--gen', gen)
    run(tool('hot_layout.py'), '--gen', gen, '--list', os.path.join(APP, 'config', 'hot_functions.txt'))
    hot_edges = per_game_list('hot_edges.txt', 'inline_leaves.py --hot')
    run(tool('inline_leaves.py'), '--gen', gen, *(['--hot', hot_edges] if hot_edges else []))
    run(tool('store_cards.py'), '--gen', gen)
    passes = {}
    if not scratch and not module_run and os.environ.get('STREET12_MODULE_PASSES', '1') != '0':
        passes = module_passes()
    finish()
    for folder in module_folders(gen, scratch):
        known = passes.get(os.path.normcase(folder))
        if known:
            print(f'post_codegen: module {os.path.basename(folder)}: every exact step on its own image {known[0]}')
            run(os.path.abspath(__file__), '--gen', folder, '--image', known[0], '--xex', known[1])
        else:
            run(tool('store_cards.py'), '--gen', folder, '--raw-cas')
    run(tool('card_groups.py'), '--gen', gen)
    run(tool('vec_dp_merge.py'), '--gen', gen)
    run(tool('dot_merge.py'), '--gen', gen)
    run(tool('vec_unaligned_loads.py'), '--gen', gen)
    run(tool('vec_const_fold.py'), '--gen', gen)
    run(tool('vec_dcbz_zva.py'), '--gen', gen)
    run(tool('fp_env_files.py'), '--gen', gen)
    if scratch:
        finish()
        print(f'post_codegen: optimised codegen steps done on {gen}')
        return
    run(tool('ssasr_native_gen.py'), '--list')
    run(tool('ssasr_copy_rewrites.py'))
    run(tool('ssasr_native_reloads.py'), '--gen', gen)
    run(tool('ssasr_memo_census.py'))
    run(tool('ssasr_loose_barriers.py'), '--gen', gen)
    run(tool('ssasr_stale_census.py'), '--gen', gen)
    run(tool('miss_census.py'), '--gen', gen)
    run(tool('r1_full_writes.py'), '--gen', gen)
    run(tool('r1_same_returns.py'), '--hot', os.path.join(gen, 'hot'),
        *(['--proof', os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'assumed_early', 'r1_preserve.json')]
          if os.environ.get('RENUT_LOCALIZE_R1_ASSUMED', '1') != '0' else []))
    run(tool('double_stores.py'), '--gen', gen)
    run(tool('single_stores.py'), '--gen', gen)
    run(tool('tail_calls.py'), '--gen', gen)
    run(tool('gen_card_runs.py'), '--gen', gen)
    run(tool('byte_loops.py'), '--gen', gen)
    run(tool('interlocked.py'), '--gen', gen)
    run(tool('silent_stores.py'), '--gen', gen, '--apply')
    run(tool('late_forms.py'), '--gen', gen)
    run(tool('tiny_calls.py'), '--gen', gen)
    run(tool('unhooked_d3d_check.py'), '--gen', gen)
    run(tool('stack_vectors.py'), '--gen', gen)
    run(tool('fixed_ctx.py'), '--gen', gen)
    finish()
    config = open(os.path.join(APP, 'renut_config.toml'), encoding='utf-8').read()
    extras = [name for key, name in (('non_volatile_as_local', 'non-volatile locals'), ('non_argument_as_local', 'non-argument locals'),
                                     ('fp_mode_lookahead', 'fp mode lookahead'), ('div_inline', 'CPU rounds 1-3'))
              if re.search(r'^\s*' + key + r'\s*=\s*true', config, re.M)]
    text = 'optimised codegen' + (f' ({", ".join(extras)})' if extras else '')
    path = os.path.join(GEN, 'codegen_flavor.txt')
    try:
        old_text = open(path, encoding='utf-8').read()
    except OSError:
        old_text = None
    if old_text != text:
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
    codegen_stamp.note(gen, tools_now, tree)
    keep_unchanged_times(gen)
    print('post_codegen: optimised codegen steps done')
    if tree == 'other':
        print(codegen_stamp.WARNING, flush=True)


def keep_unchanged_times(gen):
    """banjo-nx (2026-10-16): a CMake re-run (any new file under app/src) runs the code generator again, which writes
    every generated file anew; the steps above then give most of them exactly the text they had. A file whose text is
    the one of the last run gets its old modification time back, so ninja does not compile it again (a full rebuild of
    the 213 files is about 20 minutes on the PC). The times and hashes of the last run: app/generated/codegen.times.json."""
    import hashlib
    import json
    record = os.path.join(gen, 'codegen.times.json')
    try:
        old = json.load(open(record, encoding='utf-8'))
    except (OSError, ValueError):
        old = {}
    new = {}
    kept = 0
    inputs = [os.path.join(os.path.dirname(gen), 'renut_config.toml'), game_xex(),
              os.path.join(os.path.dirname(gen), 'config', 'renut_funcs.toml'),
              os.path.join(os.path.dirname(gen), 'config', 'renut_hooks.toml'),
              os.path.join(os.environ.get('REXSDK_DIR', os.path.join(ROOT, 'sdk')), 'out', 'win-amd64', 'rexglue.exe')]
    floor = max([os.stat(p).st_mtime_ns for p in inputs if os.path.isfile(p)] or [0])
    paths = []
    for folder in (gen, os.path.join(gen, 'hot')):
        if not os.path.isdir(folder):
            continue
        for name in sorted(os.listdir(folder)):
            if name.endswith(('.cpp', '.h', '.inc')):
                paths.append(os.path.join(folder, name))
    for path in paths:
        if os.path.isfile(path):
            rel = os.path.relpath(path, gen).replace(os.sep, '/')
            digest = hashlib.blake2b(open(path, 'rb').read(), digest_size=16).hexdigest()
            entry = old.get(rel)
            if entry and entry[0] == digest:
                when = max(entry[1], floor)
                os.utime(path, ns=(when, when))
                kept += 1
                new[rel] = [digest, when]
            else:
                new[rel] = [digest, os.stat(path).st_mtime_ns]
    manifest = os.path.join(os.path.dirname(gen), 'renut_manifest.toml')
    if new and os.path.isfile(manifest):
        oldest = min(os.stat(os.path.join(gen, rel)).st_mtime_ns for rel in new)
        if os.stat(manifest).st_mtime_ns > oldest:
            os.utime(manifest, ns=(oldest, oldest))
    with open(record, 'w', encoding='utf-8') as f:
        json.dump(new, f)
    print(f'post_codegen: {kept} of {len(new)} generated files unchanged since the last run (their old times kept)')


if __name__ == '__main__':
    main()
