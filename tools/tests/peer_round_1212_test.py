#!/usr/bin/env python3
"""Ports 740, 742-748 and 750-752 (N_PLUS-NX, blacklight_reswitch 1.2.1, Project G.E.C.K.; 2026-12-12): the tools' parts by running
them, the rest by the rules their sources must keep. Port 739 has localize_tailcall_r1_test.py, port 741
frame_cap_grid_test.cpp.
  python tools/tests/peer_round_1212_test.py
"""
import json
import os
import re
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import deko3d_host_shader as dhs
import pointer_fixpoint as pf
import post_codegen as pc

bad = []


def check(cond, what):
    if not cond:
        bad.append(what)


def read(*p):
    return open(os.path.join(ROOT, *p), encoding='utf-8', errors='replace').read()


ui = read('app', 'src', 'renut_engine', 'gpu', 'render', 'ui_scale.cpp')
check('if (!p.vs || !p.ps[0]) {' in ui and not re.search(r'if \(!p\.vs\) \{\s*p\.vs = ', ui), '740: the old guard')

lsfg = read('app', 'src', 'renut_engine', 'gpu', 'backend', 'lsfg_present.cpp')
keys = read('app', 'src', 'katamari_keys.cpp')
planned = lsfg[lsfg.index('uint32_t Planned('):lsfg.index('bool Active()')]
check(planned.count('g_renut_lsfg_hold_fps.store(0') == planned.count('return 0;') == 3, '742: a way out keeps the hold')
check('const bool held = hold_ns > 0 && st.gen != nullptr;' in lsfg, '742: held without a generator')
check('held > 0 && (fps <= 0 || fps > held)' in keys, '742: a lower cap must stay')

draw = read('app', 'src', 'renut_engine', 'gpu', 'render', 'draw.cpp')
at = draw.index('const auto answers = [&](const FastPipeline &e)')
rule = draw[at:at + 900]
check('e.provisional && ab_off != 63 && !verify && ProvisionalTicks() - e.made_ticks < ProvisionalKeepTicks()' in rule,
      '743: the keep rule')
check('e.generation == g_fast_pipeline_generation' in rule, '743: the generation')

tune = read('app', 'src', 'renut_engine', 'gpu', 'banjo_renut_tuning.cpp')
check('if (report_seconds <= 0.0 || since < report_seconds)' in tune and '.range(0, 600)' in tune, '744: 0 = no report')
check('bool on = REXCVAR_GET(prototype_report_seconds) > 0;' in draw, '744: the counts')
check('REXCVAR_DEFINE_INT32(banjo_renut_heap_walk_every, 0,' in
      read('app', 'src', 'renut_engine', 'gpu', 'backend', 'memory_report.cpp'), '744: the heap walk')

cm = read('app', 'cmake', 'banjo_renut_gpu.cmake')
check('set(RENUT_SUBMIT_RUN_DRAWS 6 CACHE' in cm, '745: 6 draws by default')
check(re.search(r'option\(RENUT_HOOK_BISECT "[^"]*" OFF\)', cm), '746: off by default')
sel = read('app', 'src', 'renut_engine', 'gpu', 'banjo_renut_select.h')
check('#define BANJO_RENUT_HOOK_RUNS(subroutine) (::banjo::renut_gpu::Active())' in sel and
      sel.count('if (BANJO_RENUT_HOOK_RUNS(subroutine)) {') == 2, '746: the hooks of an ordinary build')

got = dhs.clip_inputs('a = gl_ClipDistance[0][1]; b = gl_in[i].gl_ClipDistance[0]; c = gl_ClipDistance[0]; '
                      'd = x.gl_ClipDistance[1][0];')
check(got == 'a = gl_in[0].gl_ClipDistance[1]; b = gl_in[i].gl_ClipDistance[0]; c = gl_ClipDistance[0]; '
             'd = x.gl_ClipDistance[1][0];', '747: clip_inputs: ' + got)
with tempfile.TemporaryDirectory() as d:
    app = os.path.join(d, 'app')
    os.makedirs(os.path.join(app, 'config'))
    os.makedirs(os.path.join(d, 'scratch'))
    open(os.path.join(app, 'config', 'renut_funcs.toml'), 'w').write('[functions]\n"0x82000100" = { }\n')
    open(os.path.join(app, 'overrides.toml'), 'w').write('[functions]\n"0x82000200" = { end = 0x82000240 }\n')
    saved = pf.APP, pf.OVERRIDES, pf.subprocess.run
    pf.APP, pf.OVERRIDES = app, os.path.join(app, 'overrides.toml')
    pf.subprocess.run = lambda *a, **k: None
    try:
        pf.scratch_codegen('rexglue', os.path.join(d, 'scratch'), {0x82000100, 0x82000200, 0x82000300})
    finally:
        pf.APP, pf.OVERRIDES, pf.subprocess.run = saved
    toml = open(os.path.join(d, 'scratch', 'overrides.toml')).read()
    names = re.findall(r'^"0x([0-9A-F]{8})"', toml, re.M)
    check(sorted(names) == ['82000100', '82000200', '82000300'], '747: pointer_fixpoint writes %s' % names)
    saved = pc.APP
    pc.APP = app
    try:
        open(os.path.join(app, 'config', 'hot_edges.txt'), 'w').write('')
        check(pc.per_game_list('hot_edges.txt', 'x') == os.path.join(app, 'config', 'hot_edges.txt'), '747: a list')
        check(pc.per_game_list('r1_local_choice.json', 'x') is None, '747: a missing list')
    finally:
        pc.APP = saved

table = json.load(open(os.path.join(ROOT, 'tools', 'xdk_2.0.6274_renut_sigs.json'), encoding='utf-8'))
check(len(table) > 250 and all(v['xdk'] == '2.0.6274' and re.fullmatch(r'[0-9a-f]{40}', v['signature'])
                               for v in table.values()), '748: the 2.0.6274 table')
check('if (!root_file || root_file->type() != XObject::Type::File) {' in
      read('sdk', 'src', 'kernel', 'xboxkrnl', 'xboxkrnl_io.cpp'), '748: the folder handle')
check('kLastChunkBytes == 48' in read('app', 'src', 'renut_engine', 'gpu', 'guest', 'command_buffers.cpp'), '748: 48')

dk = read('app', 'thirdparty', 'plume', 'plume_deko3d.cpp')
opt = read('app', 'src', 'renut_engine', 'gpu', 'banjo_renut_deko3d.cpp')
check('qm.maxConcurrentComputeJobs = std::clamp<uint32_t>(g_deko3dOptions.maxComputeJobs, 128u, 4096u);' in dk and
      'REXCVAR_DEFINE_INT32(renut_lsfg_compute_jobs, 512,' in opt and 'options.maxComputeJobs = ' in opt, '750: the jobs')
check('if (plume::Deko3DGetOptions().swapchainCompression) {' in planned, '750: compressed swap images')
check('mode_now == 1 ? 30 : mode_now == 2 ? 25 : mode_now == 3 ? 20 : 0' in lsfg, '750: 30 x2 held by the limiter')

pipe = read('app', 'src', 'renut_engine', 'gpu', 'render', 'pipeline.cpp')
check('kEarlyDepthWord = 34, kEarlyDepthWordBit = 0x20u' in draw and 'key.sasrt_words[34] & 0x20u' in pipe, '751: the bit')
used = 0
for m in re.finditer(r's\.w\[34\] \|= (\d+)u;', draw):
    used |= int(m.group(1))
check(used and not used & 0x20, '751: the bit is another answer\'s too (%x)' % used)
check(draw.count('u32(early_depth) << 30') == 1 and
      'u32((key.sasrt_words[kEarlyDepthWord] & kEarlyDepthWordBit) != 0) << 30' in draw, '751: misc in both paths')
rule = pipe[pipe.index('bool early_listed ='):pipe.index('if (key.pixel_shader && banjo::renut_gpu::EarlyZOn()')]
check(all(x in rule for x in ('key.alpha_func == 8', '!key.blend_skip', '!key.alpha_to_coverage', 'VsKillAndOn()')),
      '751: another discard')

check('REXCVAR_DEFINE_BOOL(renut_ms_resolve_draw, false,' in draw and
      'MsResolveDrawOn() && slice == 0 && z == 0 && dest_level == 0 && exp_bias == 0 &&' in draw, '752: the rule')

print('peer_round_1212_test:', 'PASS' if not bad else 'FAIL: ' + '; '.join(bad))
sys.exit(1 if bad else 0)
