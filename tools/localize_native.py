#!/usr/bin/env python3
"""banjo-nx: "localized copies" of recompiled guest functions, the native replacements of app/src/cpu/banjo_hot_guest.cpp.

From sa2-nx's tools/localize_native.py (GPL-3.0, the same project family; sa2-nx took the idea from
UnleashedRecomp-NX's switch-localize.py), rewritten for Banjo's generated code and for a guard that needs no
hand-written list of the memory a function writes.

A copy runs the recompiled function's own statements (app/generated/renut_recomp.N.cpp, after every post-codegen step)
with these differences:
  - the guest registers the function keeps in the PPCContext (the volatile ones: r0, r3-r12, f0-f13, v0-v13, and
    whatever else it mentions as ctx.<register>) live in C++ locals: loaded at entry, written back at every return
    (only those the function can have changed) and synchronised around calls (below);
  - direct callees that are small enough come along as copies of their own, in the same header ("the closure"), so the
    compiler can inline them and a call costs no hook and no full register hand-over;
  - a call synchronises only what the callee can reach: before it, the registers this function may have changed that
    the callee (or anything it calls) mentions; after it, the registers the callee (or anything it calls) can have
    changed. A callee whose reach is unknown (an indirect call, a trap, a kernel import, a function an app hook
    replaces, a mid-asm hook) gets every register.

Each function is written three times into app/generated/hot/n_<id>.h:
  f_<name><Fast>     the copy that runs;
  f_<name><Logged>   the same text, every guest store first recorded in a write log (address, length, old bytes);
  o_<name>           the ORIGINAL statements (registers in ctx), stores recorded the same way.
The two logged forms are how the guard learns which guest memory a call writes without a list per function: it runs
both on copies of the registers, rolls the memory back from the log, and then runs the real copy and the real
recompiled function over a snapshot of exactly those bytes (banjo_hot_guest.cpp). A logged form stops at the first
call it cannot repeat (anything outside the closure): that call of the function is then not comparable.
sasrt-nx (2026-11-11, port 81; machine copies in place): the entry, n_<id>::Native, is
written "BANJO_HOT_NATIVE_SPEC inline void Native" (app/src/cpu/banjo_hot_guest.h: [[gnu::noinline]] behind a hook,
nothing with CMake SASRT_HOT_IN_PLACE, where the hook is a bare redirect and the copy may be inlined into its callers).

What cannot be a copy (the tool says why and writes nothing): a function, or a closure member, with setjmp / longjmp,
an atomic compare-and-swap or a memory barrier (state shared with other threads: the guard's roll-back would be seen),
MMIO, the guest time base, a mid-asm hook, or a guest-memory write in a form the tool does not know.

HAND-WRITTEN NATIVES (app/src/cpu/hot/hand.txt, the code in app/src/cpu/hot/banjo_hand_natives.h). A function of
that list has a native version written by hand, banjo::hand::n_<id>::Native(ctx, base, s), which returns false when it
declines a call. Wherever this tool uses the generated copy f_<name> of such a function (as the function of a hook, or
as a callee inside another function's copy) the hand-written native is asked first and the generated copy runs only
when it declines. The original's logged form o_<name> is untouched: the guard still compares against the original's
statements. A hand-written native writes no register; the registers the original changes (this tool reads them from
its statements; hand.txt's exact= names those the native leaves as the original does) are that hook's "skip" set,
written as kSkip into every header whose copy contains the native: the guard does not compare them.

  python tools/localize_native.py --list app/src/cpu/hot/localized.txt      every function of the list (post_codegen.py)
  python tools/localize_native.py --list --bulk                             and the bulk list (post_codegen.py)

BULK (2026-10-22, bejeweled3-nx's method, docs/enhancements.md "Bulk localized copies"): app/src/cpu/hot/
localized_bulk.txt (written by tools/switch_hot_bulk.py from console profiles) lists hundreds more functions. Each is
made the same way; one the tool refuses is left out and named in the output. Their hooks are BANJO_HOT_HOOK_BULK lines
spread over app/generated/hot/banjo_hot_bulk_<k>.inc by the size of their headers, each compiled by its own
app/src/cpu/banjo_hot_shard_<k>.cpp, so the copies compile in parallel. One master key, banjo_cpu_native_bulk,
switches them all (each also has its own key).
  python tools/localize_native.py --survey sub_82949790 [more ...]         what a copy of each would look like
"""
import argparse
import functools
import glob
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import reg_liveness as reg_liveness_mod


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
OUT = os.path.join(GEN, 'hot')
IMAGE = os.path.join(ROOT, 'out', 'renut_image.bin')
INDEX = os.path.join(ROOT, 'out', 'localize_index.json')
LIST = os.path.join(APP, 'src', 'cpu', 'hot', 'localized.txt')
BULK = os.path.join(APP, 'src', 'cpu', 'hot', 'localized_bulk.txt')


def shard_count():
    """pokersmash-nx (2026-11-25; its 60 shards): app/CMakeLists.txt's `set(BANJO_HOT_SHARD_COUNT N)`, the one place
    the number is set (CMake compiles app/src/cpu/banjo_hot_shard_<k>.cpp for k < N); 12 without the line, the count
    before."""
    try:
        text = open(os.path.join(APP, 'CMakeLists.txt'), encoding='utf-8', errors='replace').read()
    except OSError:
        return 12
    m = re.search(r'^\s*set\(BANJO_HOT_SHARD_COUNT\s+(\d+)\s*\)', text, re.M)
    n = int(m.group(1)) if m else 12
    if not 1 <= n <= 256:
        sys.exit(f'localize_native: app/CMakeLists.txt sets BANJO_HOT_SHARD_COUNT {n}: 1 to 256')
    return n


SHARDS = shard_count()
LIVE_OUT = os.environ.get('SASRT_LOCALIZE_LIVE_OUT', '1') != '0'
LIVE_OUT_JSON = os.path.join(ROOT, 'out', 'leaf_live_out.json')
_live_out = None
LIVE_OUT_DROPPED = [0]
CALL_LIVENESS = os.environ.get('SASRT_LOCALIZE_CALL_LIVENESS', '1') != '0'
REG_LIVENESS_JSON = os.path.join(ROOT, 'out', 'reg_liveness.json')
XER_LIVE = os.environ.get('RENUT_LOCALIZE_XER_LIVE', '1') != '0'
REG_ALL = reg_liveness_mod.ALL
_reg_liveness = None
CALL_SKIPPED = [0, 0, 0, 0, 0, 0]
CLOSED_CALL_LIVENESS = os.environ.get('RENUT_LOCALIZE_CLOSED_CALL_LIVENESS', '1') != '0'


EXTRA_TARGETS = os.environ.get('RENUT_LOCALIZE_EXTRA_TARGETS', '1') != '0'
EXTRA_TARGETS_STATS = [0]


def site_row(function, callee, site):
    """(callee, skip mask, after mask) of the call of `callee` at instruction `site` of `function` (addresses), or None."""
    row = reg_liveness()['sites'].get(function, {}).get(site)
    if row and row[0] == callee:
        return row
    row = reg_liveness().get('extra', {}).get((function, site, callee))
    EXTRA_TARGETS_STATS[0] += row is not None
    return row


def reg_liveness():
    """{'live_out': {address: mask}, 'sites': {address: {instruction index: (callee address, mask)}}} of this tree."""
    global _reg_liveness
    if _reg_liveness is None:
        _reg_liveness = {'live_out': {}, 'sites': {}, 'indirect': {}, 'exit_abi': set()}
        if CALL_LIVENESS:
            try:
                data = json.load(open(REG_LIVENESS_JSON))
                if os.path.normcase(os.path.abspath(data.get('gen', ''))) != os.path.normcase(os.path.abspath(GEN)):
                    raise ValueError('another tree')
                if data.get('stamp') != reg_liveness_mod.tree_stamp(GEN):
                    raise ValueError('the tree changed since the analysis')
                _reg_liveness = {
                    'live_out': {int(k, 16): int(v, 16) for k, v in data['live_out'].items()},
                    'sites': {int(k, 16): {row[0]: (int(row[1], 16), int(row[2], 16),
                                                    int(row[3], 16) if len(row) > 3 else None) for row in rows}
                              for k, rows in data['sites'].items()},
                    'extra': {(int(k, 16), row[0], int(row[1], 16)): (int(row[1], 16), int(row[2], 16), int(row[3], 16))
                              for k, rows in data.get('extra', {}).items() for row in rows} if EXTRA_TARGETS else {},
                    'indirect': {int(k, 16): {row[0]: int(row[1], 16) for row in rows}
                                 for k, rows in data.get('indirect', {}).items()},
                    'exit_abi': {int(k, 16) for k in data.get('exit_abi', ())},
                    'cr_ctr': bool(data.get('cr_ctr')),
                    'xer': bool(data.get('xer'))}
            except (OSError, ValueError, KeyError, AttributeError, TypeError):
                _reg_liveness = {'live_out': {}, 'sites': {}, 'indirect': {}, 'exit_abi': set()}
    return _reg_liveness


def reg_bit(reg):
    """The bit of a register name in tools/reg_liveness.py's masks (None: not a general, float or vector register,
    nor (game-code idea 89) a CR field or CTR the masks hold)."""
    k = re.match(r'^([rfv])(\d+)$', reg)
    if not k:
        if CR_CTR_LIVE and reg_liveness().get('cr_ctr'):
            c = re.match(r'^cr([0-7])$', reg)
            if c:
                return 192 + int(c.group(1))
            if reg == 'ctr':
                return 200
            if reg == 'xer' and XER_LIVE and reg_liveness().get('xer'):
                return 201
        return None
    n = int(k.group(2))
    return n if k.group(1) == 'r' else 32 + n if k.group(1) == 'f' else 64 + n


def live_out_keep(name):
    """None (keep every register) or a predicate on register names for the function's return write-backs."""
    global _live_out
    if not LIVE_OUT:
        return None
    if _live_out is None:
        try:
            data = json.load(open(LIVE_OUT_JSON))
            if os.path.normcase(os.path.abspath(data.get('gen', ''))) != os.path.normcase(os.path.abspath(GEN)):
                raise ValueError('another tree')
            _live_out = {int(k, 16): v for k, v in data['live_out'].items()}
        except (OSError, ValueError, KeyError, AttributeError):
            _live_out = {}
    m = re.match(r'^(?:__imp__)?sub_([0-9A-F]{8})$', name)
    mask = _live_out.get(int(m.group(1), 16)) if m else None
    vmask = reg_liveness()['live_out'].get(int(m.group(1), 16)) if m else None
    if vmask == (REG_ALL if reg_liveness().get('cr_ctr') else (1 << 192) - 1):
        vmask = None
    if mask == (1 << 64) - 1:
        mask = None
    exit_abi = EXIT_ABI_CR and m is not None and int(m.group(1), 16) in reg_liveness().get('exit_abi', ())
    if mask is None and vmask is None and not exit_abi:
        return None

    def keep(reg):
        if reg.startswith('v') and reg[1:].isdigit():
            return True if vmask is None else bool(vmask >> (64 + int(reg[1:])) & 1)
        k = re.match(r'^([rf])(\d+)$', reg)
        if not k:
            if exit_abi and reg in EXIT_ABI_CR_REGS:
                return False
            b = reg_bit(reg)
            return True if (b is None or vmask is None) else bool(vmask >> b & 1)
        n = int(k.group(2))
        if k.group(1) == 'r':
            if n in (1, 2, 13) or n > 12 or (n == 3 and not RESULTS_LIVE_OUT):
                return True
            return (mask is None or bool(mask >> n & 1)) and (vmask is None or bool(vmask >> n & 1))
        if n > 13 or (n == 1 and not RESULTS_LIVE_OUT):
            return True
        return (mask is None or bool(mask >> (32 + n) & 1)) and (vmask is None or bool(vmask >> (32 + n) & 1))
    return functools.lru_cache(maxsize=None)(keep)


BULK_SLOT = 9999
HAND = os.path.join(APP, 'src', 'cpu', 'hot', 'hand.txt')
IMAGE_BASE = 0x82000000
INDEX_FORMAT = 14
PROMOTED_MEMBERS = os.environ.get('BLUR_LOCALIZE_PROMOTED_MEMBERS', '0') == '1'
ABI_TRUST = os.environ.get('BLUR_LOCALIZE_ABI_TRUST', '0') == '1'
NONVOLATILE = frozenset(['r%d' % i for i in range(14, 32)] + ['f%d' % i for i in range(14, 32)] +
                        ['v%d' % i for i in list(range(14, 32)) + list(range(64, 128))] + ['cr2', 'cr3', 'cr4'])
ABI_SKIPPED = [0, 0]
MEMBER_REFS = os.environ.get('SSASR_MEMBER_REFS', '1') == '1'
MEMBER_REFS_STATS = [0, 0]
MEMBER_REFS_WHY = {}
MEMBER_REFS_HAND = os.environ.get('SSASR_MEMBER_REFS_HAND', '1') == '1'
MEMBER_REFS_NATIVES = os.environ.get('SSASR_MEMBER_REFS_NATIVES', '1') == '1'


def generated_natives():
    """The functions whose native tools/ssasr_native_gen.py makes from the copy (ssasr_natives.txt), as sub_XXXXXXXX."""
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'app', 'src', 'cpu', 'hot',
                        'ssasr_natives.txt')
    out = set()
    if os.path.isfile(path):
        for line in open(path, encoding='utf-8', errors='replace'):
            t = line.split('#')[0].split()
            if t and re.fullmatch(r'[0-9A-Fa-f]{8}', t[0]):
                out.add('sub_' + t[0].upper())
    return out


GENERATED_NATIVES = generated_natives()
PROMOTED_SITE = re.compile(r'^\tif \(REX_PROMOTED_IS\(')

REG = re.compile(r'\bctx\.(r\d+|f\d+|v\d+|cr\d|ctr|xer|reserved)\b')
DEF = re.compile(r'^DEFINE_REX_FUNC\((\w+)\) \{$')
CALL = re.compile(r'\b([A-Za-z_]\w*)\(ctx, base\);|\bREX_CALL_INDIRECT_FUNC(?:_AT(?:_NC)?)?\([^;]*\);|\bppc_trap\(ctx, base[^;]*\);')
PROMOTED = re.compile(r'\bREX_PROMOTED_CALL\(0x[0-9A-F]{8}, (\w+)\)')
LEAF_REG = re.compile(r'\bREX_LEAF_LOCAL\(\w+, l_\w+, (\w+)\)')
RETURN = re.compile(r'\breturn;')
LABEL = re.compile(r'^loc_[0-9A-F]{8}:\s*$')
GOTO = re.compile(r'\bgoto loc_[0-9A-F]{8};')
NAME = re.compile(r'([A-Za-z_][A-Za-z0-9_:]*(?:<[A-Za-z0-9_ ]+>)?)\s*\(')
KNOWN = re.compile(r'^(?:REX_\w+|simde_\w+|__builtin_\w+|rex::ppc::\w+|rex::ppc::exact::\w+|std::fma|std::bit_cast<\w+>|double|float|sqrt|'
                   r'memset|if|for|switch|sizeof|u?int(?:8|16|32|64)_t|u(?:8|16|32|64)|size_t|int|short|char|'
                   r'static_cast<[A-Za-z0-9_ ]+>|compare(?:<\w+>)?|setFromMask|(?:en|dis)ableFlushMode(?:Unconditional)?|'
                   r'flushModeIs(?:On|Off)|ppc_trap|simde__m128i?|'
                   r'rex_spin_hint)$')
SPECIAL = re.compile(r'\b(REX_GUEST_CAS|reserved|REX_MM_(?:STORE|LOAD)_\w+|ppc_setjmp|ppc_longjmp|REX_ENTER_GLOBAL_LOCK|'
                     r'REX_LEAVE_GLOBAL_LOCK|REX_CHECK_GLOBAL_LOCK|REX_QUERY_TIMEBASE|REX_UNIMPLEMENTED|'
                     r'std::atomic_thread_fence|REX_GUEST_SYNC|REX_GUEST_LWSYNC|REX_GUEST_EIEIO|storeFromGuest|'
                     r'loadFromHost|log2f)\b')
RAW_VECTOR_STORE = re.compile(r'^\t(?:REX_CARD\([^()]*\), )?simde_mm_store_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(')
RAW_MEMSET = re.compile(r'^\tmemset\(\(void\*\)REX_RAW_ADDR\((.*)\), (\w+), (\d+)\);$')
RAW_LOAD = re.compile(r'^\tsimde_mm_store_si128\(\(simde__m128i\*\)\w+(?:\.\w+)+, .*REX_RAW_ADDR\(')
ATOMICS = os.environ.get('SASRT_LOCALIZE_ATOMICS', '1') != '0'
ATOMIC_SPECIAL = {'reserved', 'REX_GUEST_CAS', 'std::atomic_thread_fence', 'REX_GUEST_SYNC', 'REX_GUEST_LWSYNC',
                  'REX_GUEST_EIEIO', 'log2f'}
ATOMIC_HOST = {'std::atomic_thread_fence', 'log2f'}
TIMEBASE = os.environ.get('RENUT_LOCALIZE_TIMEBASE', '1') != '0'
TIMEBASE_READ = re.compile(r'^\t+[\w.]+\.u64 = REX_QUERY_TIMEBASE\(\);$')
MMIO_COPIES = os.environ.get('RENUT_LOCALIZE_MMIO', '1') != '0'
MMIO_LINE = re.compile(r'^\t+(?:(?:[\w.]+\.u(?:8|16|32|64) = (?:__builtin_bswap\d+\()?REX_MM_LOAD_U\d+\([^;]*\)\)?;)|'
                       r'(?:REX_MM_STORE_U\d+(?:_C)?\([^;]*\);))$')
MMIO_STATS = [0]
ATOMIC_LOAD = re.compile(r'^\t+reserved\.u(?:32|64) = \*\(uint(?:32|64)_t\*\)REX_RAW_ADDR\(ea\);$')
ATOMIC_CAS = re.compile(r'^\t+[\w.]+\.eq = REX_GUEST_CAS(?:_C)?\((?:ea, )?reinterpret_cast<uint(?:32|64)_t\*>\(REX_RAW_ADDR\(ea\)\), '
                        r'reserved\.s(?:32|64), __builtin_bswap(?:32|64)\([\w.]+\.s(?:32|64)\)\);$')
ATOMIC_FENCE = re.compile(r'^\t+(?:std::atomic_thread_fence\(std::memory_order_\w+\)|REX_GUEST_(?:SYNC|LWSYNC|EIEIO)\(\));$')


CARD_RUNS = os.environ.get('SASRT_LOCALIZE_CARD_RUNS', '1') != '0'
PREFETCH = os.environ.get('SASRT_LOCALIZE_PREFETCH', '1') != '0'
CHASE_SRC = re.compile(r'^\t((?:ctx\.)?r\d+|ll_r\d+)\.u64 = REX_LOAD_D_U32\(\1\.u32, -?\d+\);$')
CHASE = re.compile(r'^\t(l{1,2}_r\d+|r\d+)\.u64 = REX_LOAD_D_U32\(\1\.u32, -?\d+\);$')
COUNTED_NO_BARRIER = os.environ.get('SASRT_LOCALIZE_COUNTED_BARRIERS', '0') != '1'
LOOP_LABEL = re.compile(r'^(loc_[0-9A-F]+):\s*$')
CTR_DEC = re.compile(r'^\t--(?:ctx\.)?ctr\.u64;$')
CTR_BACK = re.compile(r'^\tif \((?:ctx\.)?ctr\.u32 != 0\) goto (loc_[0-9A-F]+);$')
CTR_WRITE = re.compile(r'\b(?:ctx\.)?ctr\.(?:u|s)(?:32|64) = ')
LOOP_STATS = [0, 0, 0]
PREFETCH_RULES_FILE = os.path.join(APP, 'src', 'cpu', 'hot', 'prefetch_rules.txt')


def load_prefetch_rules():
    rules = {}
    if not os.path.isfile(PREFETCH_RULES_FILE):
        return rules
    for number, raw in enumerate(open(PREFETCH_RULES_FILE, encoding='utf-8'), 1):
        line = raw.strip()
        if not line or line.startswith('#'):
            continue
        parts = line.split(None, 2)
        if len(parts) != 3 or not re.fullmatch(r'(?:sub_)?[0-9A-Fa-f]{8}', parts[0]) or \
                not re.fullmatch(r'loc_[0-9A-F]{8}', parts[1]) or not parts[2].endswith(('}', ';')):
            sys.exit(f'localize_native: prefetch_rules.txt:{number}: not `<function> <label> <statement>`: {line}')
        name = parts[0] if parts[0].startswith('sub_') else 'sub_' + parts[0].upper()
        rules.setdefault(name, {}).setdefault(parts[1], []).append(parts[2])
    return rules


PREFETCH_RULES = load_prefetch_rules() if PREFETCH else {}
CONST_ARGS = os.environ.get('SASRT_LOCALIZE_CONST_ARGS', '1') != '0'
CONST_ARG_FORCED = [0]


def loop_info(lines):
    """(indices of loop-carried pointer loads, indices of the barrier lines of straight counted loops) of one function's lines."""
    labels = {}
    for i, l in enumerate(lines):
        m = LOOP_LABEL.match(l)
        if m:
            labels.setdefault(m.group(1), i)
    inside, drop, chase = set(), set(), set()
    backs = {}
    for j, l in enumerate(lines):
        for lab in re.findall(r'goto (loc_[0-9A-F]+);', l):
            if lab in labels and labels[lab] < j:
                backs.setdefault(lab, []).append(j)
    for lab, js in backs.items():
        i, end = labels[lab], max(js)
        inside.update(range(i, end + 1))
        for k in range(i, end + 1):
            mc = CHASE_SRC.match(lines[k])
            if not mc:
                continue
            reg = mc.group(1)
            defs = [q for q in range(i, end + 1) if re.match(r'^\t' + re.escape(reg) + r'\.[us](?:8|16|32|64) = ', lines[q])]
            if all(CHASE_SRC.match(lines[q]) and CHASE_SRC.match(lines[q]).group(1) == reg for q in defs):
                chase.add(k)
        if not COUNTED_NO_BARRIER:
            continue
        if i + 1 >= len(lines) or lines[i + 1].strip() != 'REX_LOOP_BARRIER();':
            continue
        bar = i + 1
        ok = all(CTR_BACK.match(lines[j]) and j > 0 and CTR_DEC.match(lines[j - 1]) for j in js)
        for k in range(i + 1, end + 1):
            if not ok:
                break
            l = lines[k]
            if CTR_BACK.match(l) and CTR_BACK.match(l).group(1) == lab:
                continue
            if CTR_DEC.match(l):
                continue
            if 'goto ' in l or re.search(r'\breturn\b', l) or CALL.search(l) or 'switch (' in l or CTR_WRITE.search(l):
                ok = False
        if ok:
            drop.add(bar)
    return chase, drop


CARD_FLUSH = 'REX_CARD_FLUSH(); ' if CARD_RUNS else ''


MUSTTAIL = os.environ.get('RENUT_LOCALIZE_MUSTTAIL', '1') != '0'
TAIL_REFS = os.environ.get('RENUT_LOCALIZE_TAIL_REFS', '1') != '0'
INDIRECT_MEMBERS = os.environ.get('RENUT_LOCALIZE_INDIRECT_MEMBERS', '1') != '0'
TAIL_REFS_STATS = [0]
MEMBER_TEMPS_LIVE = os.environ.get('RENUT_LOCALIZE_MEMBER_TEMPS_LIVE', '1') != '0'
MEMBER_TEMPS_STATS = [0, 0, 0, 0]
TEMP_DEAD_STORE = os.environ.get('RENUT_LOCALIZE_TEMP_DEAD_STORE', '1') != '0'


def member_temp(reg, type_name, changed, skip_mask, after_mask=None):
    """Game-code idea 104: (the statement before the call, the statement after it) of a by-reference member's temporary
    of a register its caller keeps no local for. changed: the member's tree can change the register. skip_mask: the call
    site's mask (tools/reg_liveness.py: a set bit is a register the callee's tree does not read before writing and
    nothing reads after the call), 0 when unknown."""
    MEMBER_TEMPS_STATS[2] += 1
    b = reg_bit(reg)
    if MEMBER_TEMPS_LIVE and skip_mask and b is not None and skip_mask >> b & 1:
        MEMBER_TEMPS_STATS[1] += 1
        return f'{type_name} t_{reg}; ', ''
    if changed and TEMP_DEAD_STORE and after_mask is not None and b is not None and not (after_mask >> b & 1):
        MEMBER_TEMPS_STATS[3] += 1
        return f'{type_name} t_{reg} = ctx.{reg}; ', ''
    return f'{type_name} t_{reg} = ctx.{reg}; ', (f'ctx.{reg} = t_{reg}; ' if changed else '')
CLOSURE_WHY = {}
CLOSURE_LEFT = []
GUARD_SKIP_ALL_DEAD = os.environ.get('RENUT_GUARD_SKIP_ALL_DEAD', '1') != '0'
GUARD_REGS = (['r%d' % k for k in range(32)] + ['f%d' % k for k in range(32)] + ['v%d' % k for k in range(128)] +
              ['cr%d' % k for k in range(8)] + ['ctr', 'xer'])
COLD_REGS = os.environ.get('RENUT_LOCALIZE_COLD_REGS', '1') != '0'
HOT_INSNS_JSON = os.path.join(ROOT, 'out', 'hot_insns.json')
HOT_ENTRIES_JSON = os.path.join(ROOT, 'out', 'hot_entries.json')
ACTIVITY_FILL = os.environ.get('RENUT_LOCALIZE_ACTIVITY_FILL', '1') != '0'
ACTIVITY_FILL_STATS = [0]
_hot_insns = None
COLD_STATS = [0, 0]  # (functions with a register left in ctx, registers)
# renut-ultimate (2026-12-10, game-code idea 118; the batch ledger's "H", never built by the peers): a block that runs
# straight to a return and that several paths enter (a shared exit) wrote back every register any of them left dirty,
# so a path that changed only r3 also loaded r5-r10 at entry to store them back unchanged (sub_824B3340, the bit
# reader: its fast path paid two ldp and two stp a call for its refill path's registers). Now the return writes back
# what every edge leaves dirty and what the block itself writes, and each edge writes back its own others just before it
# enters (a goto as `{ ctx.X = l_X; goto L; }`, a fall-through after its last statement); those values do not change
# after that. 1,876 such exits with two or more gotos in the hot copies (pass 4). RENUT_LOCALIZE_SHARED_RETURNS=0: as
# before.
SHARED_RETURNS = os.environ.get('RENUT_LOCALIZE_SHARED_RETURNS', '1') != '0'
SHARED_RETURN_STATS = [0, 0]  # (returns written back per edge, edges given their own write-backs)
# renut-ultimate (2026-12-10, game-code idea 120; docs/game-code-ideas.md): idea 118's rule at a join that runs straight
# into a call: the call handed over every register any incoming path left dirty, so a path that had not changed one
# needed it loaded at entry to store it again. Now a register the call hands over that only some edges leave dirty is
# stored on those edges (a forward goto as `{ ctx.X = l_X; goto L; }`, the fall-through after its last statement), its
# final value: nothing between the join and the call writes it. RENUT_LOCALIZE_CALL_JOINS=0: as before.
CALL_JOINS = os.environ.get('RENUT_LOCALIZE_CALL_JOINS', '1') != '0'
CALL_JOIN_STATS = [0, 0]
REFS_WITH_CTX = os.environ.get('RENUT_LOCALIZE_REFS_WITH_CTX', '1') != '0'
REFS_WITH_CTX_STATS = [0, 0]
MEMBER_RUN_FLUSH = os.environ.get('RENUT_LOCALIZE_MEMBER_RUN_FLUSH', '0') == '1'
MEMBER_RUN_FLUSH_STATS = [0]
MEMBER_ENTRY_DIRTY = os.environ.get('RENUT_LOCALIZE_MEMBER_ENTRY_DIRTY', '1') != '0'
MEMBER_ENTRY_STATS = [0, 0, 0]
MEMBER_SITE_KEEP = os.environ.get('RENUT_LOCALIZE_MEMBER_SITE_KEEP', '1') != '0'
MEMBER_SITE_STATS = [0, 0]


def site_after_union(index, members, member_set):
    """Game-code idea 119: {member: union of what is live after each of its call sites in this closure, or None}."""
    out = {}
    for f in members:
        fm = re.match(r'^sub_([0-9A-F]{8})$', f)
        info = index.funcs[f]
        raw = index.files.get(info['file']) or []
        a0 = info['at'][0]
        node_at = reg_liveness_mod.node_of_lines(raw[a0:info['at'][1]]) if raw else []
        for number, l in index.body(f):
            for cm in CALL.finditer(l):
                b_ = base_name(cm.group(1)) if cm.group(1) else None
                if b_ not in member_set or b_ == f or out.get(b_, 0) is None:
                    continue
                site = node_at[number - 1 - a0] if 0 <= number - 1 - a0 < len(node_at) else None
                bm_ = re.match(r'^sub_([0-9A-F]{8})$', b_)
                row = site_row(int(fm.group(1), 16), int(bm_.group(1), 16), site) if site is not None and fm and bm_ else None
                if row is None or row[2] is None:
                    out[b_] = None
                else:
                    out[b_] = out.get(b_, 0) | row[2]
    return out
GUEST_COMMENT = re.compile(r'^\t// ')


HOT_INLINE = os.environ.get('RENUT_LOCALIZE_HOT_INLINE', '0') == '1'
HOT_INLINE_MIN = int(os.environ.get('RENUT_LOCALIZE_HOT_INLINE_MIN', '1000000'))
HOT_INLINE_SITES = int(os.environ.get('RENUT_LOCALIZE_HOT_INLINE_SITES', '4'))
HOT_INLINE_FACTOR = int(os.environ.get('RENUT_LOCALIZE_HOT_INLINE_FACTOR', '4'))
HOT_INLINE_STATS = [0, 0]
INLINED_CAP = int(os.environ.get('RENUT_LOCALIZE_INLINED_CAP', '11000'))
INLINED_CAP_STATS = [0, 0, 0, 0]
_hot_entries = None


def hot_entries():
    """{sub_X: entries in the last counted PC run} (tools/hot_insns.py's out/hot_entries.json); {} without one."""
    global _hot_entries
    if _hot_entries is None:
        try:
            _hot_entries = {k: int(v) for k, v in json.load(open(HOT_ENTRIES_JSON)).items()}
        except (OSError, ValueError, AttributeError, TypeError):
            _hot_entries = {}
    return _hot_entries


def hot_insns():
    """{function: set of executed guest instruction numbers} of the last counted run (empty without the file)."""
    global _hot_insns
    if _hot_insns is None:
        _hot_insns = {}
        if COLD_REGS and os.path.isfile(HOT_INSNS_JSON):
            try:
                _hot_insns = {k: set(v) for k, v in json.load(open(HOT_INSNS_JSON)).items()}
            except (OSError, ValueError):
                _hot_insns = {}
    return _hot_insns


_insn_of_line = {}


def insn_of_line(path):
    """{line number: (function, guest instruction number)} of a generated file (tools/hot_insns.py's numbering: a line
    belongs to the instruction whose comment is the last one above it), cached."""
    if path not in _insn_of_line:
        import hot_insns as hot_insns_tool
        _insn_of_line[path] = hot_insns_tool.line_insns(path)
    return _insn_of_line[path]


def cold_registers(name, numbered, regs, executed, refs_of, where):
    """Game-code idea 113: the registers of `regs` that no line of an executed guest instruction names, directly or
    through a by-reference member's call there (refs_of: member -> the registers it takes). numbered: the function's
    (generated file line number, text) pairs; where: insn_of_line of its file. Nothing when a line's place is unknown."""
    used = set()
    for number, l in numbered:
        w = where.get(number)
        if w is None or w[0] != name:
            return set()
        if w[1] not in executed:
            continue
        used.update(m.group(1) for m in REG.finditer(l))
        for m in CALL.finditer(l):
            b_ = base_name(m.group(1)) if m.group(1) else None
            if b_ in refs_of:
                used |= set(refs_of[b_])
    return {r for r in regs if r not in used and r not in ('r1', 'r2', 'r13')}
MUSTTAIL_RETURN = re.compile(r'\bREX_MUSTTAIL return ([^;]+;)')


def untail(l):
    """Port 623: `REX_MUSTTAIL return f(ctx, base);` as `{ f(ctx, base); return; }` (the rest of the line kept)."""
    if not MUSTTAIL or 'REX_MUSTTAIL return ' not in l:
        return l
    return MUSTTAIL_RETURN.sub(r'{ \1 return; }', l)


def atomic_stop(l):
    """A reservation load, compare-and-swap or fence, with the guard's stop in front (see ATOMICS)."""
    if MMIO_COPIES and 'REX_MM_' in l and MMIO_LINE.match(l):
        stripped = l.lstrip('\t')
        MMIO_STATS[0] += 1
        return l[:len(l) - len(stripped)] + '{ if (s.Open()) return; ' + CARD_FLUSH + stripped + ' }'
    if TIMEBASE and TIMEBASE_READ.match(l):
        stripped = l.lstrip('\t')
        return l[:len(l) - len(stripped)] + '{ if (s.Open()) return; ' + stripped + ' }'
    if not ATOMICS or not (ATOMIC_LOAD.match(l) or ATOMIC_CAS.match(l) or ATOMIC_FENCE.match(l)):
        return l
    stripped = l.lstrip('\t')
    flush = CARD_FLUSH if ATOMIC_FENCE.match(l) else ''
    return l[:len(l) - len(stripped)] + '{ if (s.Open()) return; ' + flush + stripped + ' }'


ALL = None


@functools.lru_cache(maxsize=None)
def order(reg):
    return (re.sub(r'\d', '', reg), int(re.sub(r'\D', '', reg) or 0))


def type_of(reg):
    if reg.startswith('cr'):
        return 'PPCCRRegister'
    if reg == 'xer':
        return 'PPCXERRegister'
    if reg.startswith('v'):
        return 'PPCVRegister'
    return 'PPCRegister'


MEMCALL_WRAP = re.compile(r'\bREX_MEM(?:CPY|SET)_CONST\(\d+, ((?:__imp__)?sub_[0-9A-F]{8}\(ctx, base\))\);')


INLINE_LEAF = re.compile(r'\b(?:REX_INL\((sub_[0-9A-F]{8})\)|inl_(sub_[0-9A-F]{8}))\(ctx, base\)')


R1_LOCAL_DECL = re.compile(r'^\s*REX_R1_LOCAL\(\);\s*$')
R1_SYNC = re.compile(r'\s*REX_R1_(?:SYNC|KEEP|RELOAD|ASSUMED)\(\);')
R1_MIRROR = re.compile(r'\br1l\b')


def plain_r1(line):
    if 'REX_R1_' not in line and 'r1l' not in line:
        return line
    if R1_LOCAL_DECL.match(line):
        return ''
    return R1_MIRROR.sub('ctx.r1', R1_SYNC.sub('', line))


def plain_calls(line):
    line = plain_r1(line)
    if 'REX_MEM' in line:
        line = MEMCALL_WRAP.sub(r'\1;', line)
    if 'REX_INL(' in line or 'inl_sub_' in line:
        line = INLINE_LEAF.sub(lambda m: (m.group(1) or m.group(2)) + '(ctx, base)', line)
    return line


def unleaf(lines):
    """A function's lines as they were before tools/leaf_locals.py: ctx.<register> again, without the declarations and
    the stores before the returns (from sa2-nx's tool). This tool then makes its own locals of them."""
    return [text for _, text in unleaf_numbered(list(enumerate(lines)))]


def unleaf_numbered(pairs):
    """unleaf() on (line number, text) pairs: the lines that stay keep their numbers."""
    text = '\n'.join(l for _, l in pairs)
    regs = LEAF_REG.findall(text)
    if not regs:
        return pairs
    names = re.compile(r'\bl_(%s)\b' % '|'.join(re.escape(r) for r in regs))
    out = []
    for n, l in pairs:
        if re.match(r'\tREX_LEAF_LOCAL\(', l) or re.match(r'\t(?:REX_LEAF_(?:STORE|DEAD_R|DEAD_F)\(l_\w+, \w+\);\s?)+$', l):
            continue
        l = re.sub(r'\{ (?:REX_LEAF_(?:STORE|DEAD_R|DEAD_F)\(l_\w+, \w+\); )+return; \}', 'return;', l)
        out.append((n, names.sub(lambda m: 'ctx.' + m.group(1), l)))
    if 'REX_LEAF_' in '\n'.join(l for _, l in out):
        sys.exit('localize_native: a leaf-local form this tool does not know (tools/leaf_locals.py changed?)')
    return out


RF_MENTION = re.compile(r'\bctx\.([rf]\d+)\b(\.\w+)?(\s*(?:[-+*/|&^%]|<<|>>)?=(?!=))?')
RF_ADDRESS = re.compile(r'&\s*ctx\.([rf]\d+)\b')


def written_registers(regs, text):
    """The registers a function can have changed (tools/leaf_locals.py's rule for r and f; vectors by their forms)."""
    written = []
    changed = {r for r, field, assign in RF_MENTION.findall(text) if assign or not field}
    changed.update(RF_ADDRESS.findall(text))
    for r in regs:
        if r[0] in 'rf' and r[1:].isdigit():
            if r not in changed:
                continue
        elif r[0] == 'v' and r[1:].isdigit():
            only_read = True
            for m in re.finditer(r'\bctx\.' + r + r'\b', text):
                before = text[max(0, m.start() - 48):m.start()]
                after = text[m.end():m.end() + 80]
                if re.search(r'simde_mm_load_(?:si128\(\(simde__m128i\*\)|ps\()$', before):
                    continue
                a = re.match(r'\.\w+\[[^\]]*\](\s*(?:[-+*/|&^%]|<<|>>)?=(?!=))?', after)
                if a and not a.group(1):
                    continue
                only_read = False
                break
            if only_read:
                continue
        written.append(r)
    return written


def summarise(name, lines):
    """What the index keeps of a function (its code lines without comments, in ctx form)."""
    text = '\n'.join(lines)
    regs = sorted({m.group(1) for m in REG.finditer(text)}, key=order)
    callees = []
    unknown = 0
    traps = 0
    promoted = 0
    plain_callees = set()
    for l in lines:
        promoted_line = bool(PROMOTED_SITE.match(l))
        for m in CALL.finditer(l):
            if m.group(1) is None:
                if m.group(0).startswith('ppc_trap('):
                    traps += 1
                else:
                    unknown += 1
                    if promoted_line:
                        promoted += 1
            else:
                if m.group(1) not in callees:
                    callees.append(m.group(1))
                if not promoted_line:
                    plain_callees.add(m.group(1))
    if traps:
        regs = sorted(set(regs) | {'r3', 'r4'}, key=order)
    special = sorted({m.group(1) for m in SPECIAL.finditer(text)} - (ATOMIC_SPECIAL if ATOMICS else set())
                     - ({'REX_QUERY_TIMEBASE'} if TIMEBASE else set()))
    if MMIO_COPIES and any(x.startswith('REX_MM_') for x in special):
        if all(MMIO_LINE.match(l) for l in lines if 'REX_MM_' in l):
            special = [x for x in special if not x.startswith('REX_MM_')]
    for l in lines:
        for m in NAME.finditer(l):
            n = m.group(1)
            if KNOWN.match(n) or l[m.end():].startswith('ctx, base)'):
                continue
            if ATOMICS and n in ATOMIC_HOST:
                continue
            special.append('host function ' + n)
        if 'REX_RAW_ADDR(' in l and not (RAW_VECTOR_STORE.match(l) or RAW_MEMSET.match(l) or RAW_LOAD.match(l) or
                                         (ATOMICS and (ATOMIC_LOAD.match(l) or ATOMIC_CAS.match(l)))):
            special.append('raw guest access')
    return {'regs': regs, 'written': written_registers(regs, text), 'callees': callees, 'unknown': unknown,
            'promoted': promoted, 'traps': traps, 'special': sorted(set(special)), 'lines': len(lines),
            'promoted_only': sorted(set(callees) - plain_callees)}


class Index:
    """Every generated function: where its body is and its summary (cached by the files' modification times)."""

    def __init__(self, gen):
        self.gen = gen
        self.files = {}
        paths = sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp')))
        if not paths:
            sys.exit('localize_native: no *_recomp.N.cpp in ' + gen)
        stamp = [[os.path.basename(p), os.path.getmtime(p), os.path.getsize(p)] for p in paths]
        me = f'{INDEX_FORMAT}-atomics{int(ATOMICS)}'
        try:
            cached = json.load(open(INDEX, encoding='utf-8'))
            if cached.get('stamp') == stamp and cached.get('gen') == os.path.abspath(gen) and cached.get('tool') == me:
                self.funcs = cached['funcs']
                return
        except (OSError, ValueError):
            pass
        self.funcs = {}
        for p in paths:
            lines = open(p, encoding='utf-8', errors='replace').read().split('\n')
            i = 0
            while i < len(lines):
                m = DEF.match(lines[i])
                if not m:
                    i += 1
                    continue
                j = i + 1
                while j < len(lines) and lines[j] != '}':
                    j += 1
                code = unleaf([plain_calls(l) for l in lines[i + 1:j] if not l.lstrip().startswith('//')])
                s = summarise(m.group(1), code)
                s['file'] = os.path.basename(p)
                s['at'] = [i + 1, j]
                self.funcs[m.group(1)] = s
                i = j + 1
        os.makedirs(os.path.dirname(INDEX), exist_ok=True)
        with open(INDEX, 'w', encoding='utf-8') as f:
            f.write(json.dumps({'gen': os.path.abspath(gen), 'stamp': stamp, 'tool': me, 'funcs': self.funcs}))

    def body(self, name):
        f = self.funcs[name]
        if f['file'] not in self.files:
            self.files[f['file']] = open(os.path.join(self.gen, f['file']), encoding='utf-8',
                                         errors='replace').read().split('\n')
        a, b = f['at']
        lines = self.files[f['file']]
        return unleaf_numbered([(k + 1, plain_calls(lines[k])) for k in range(a, b)
                                if not lines[k].lstrip().startswith('//')])


def strip_comments(text, toml=False):
    if toml:
        return re.sub(r'#[^\n]*', ' ', text)
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    return re.sub(r'//[^\n]*', ' ', text)


def list_entries(path=LIST):
    """The functions of app/src/cpu/hot/localized.txt: [name, options, what]."""
    out = []
    if not os.path.isfile(path):
        return out
    for line in open(path, encoding='utf-8'):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        parts = line.split()
        name = parts[0] if not re.fullmatch(r'[0-9A-Fa-f]{8}', parts[0]) else 'sub_' + parts[0].upper()
        opts = {}
        k = 1
        while k < len(parts) and re.fullmatch(r'[a-z_]+(=\S+)?', parts[k]) and parts[k].split('=')[0] in (
                'off', 'replaced', 'key', 'closure', 'member', 'inline'):
            key, _, value = parts[k].partition('=')
            opts[key] = value or True
            k += 1
        out.append([name, opts, ' '.join(parts[k:])])
    return out


def hand_entries(path=HAND):
    """The hand-written natives of app/src/cpu/hot/hand.txt: {generated name: {'id': namespace suffix, 'exact': set}}."""
    out = {}
    if not os.path.isfile(path):
        return out
    for line in open(path, encoding='utf-8'):
        line = line.split('#')[0].strip()
        if not line:
            continue
        parts = line.split()
        name = parts[0] if not re.fullmatch(r'[0-9A-Fa-f]{8}', parts[0]) else 'sub_' + parts[0].upper()
        entry = {'id': identifier(name), 'exact': set(), 'calls': []}
        for part in parts[1:]:
            key, _, value = part.partition('=')
            if key == 'exact':
                entry['exact'] = set(value.split(','))
            elif key == 'id':
                entry['id'] = value
            elif key == 'inexact':
                entry['inexact'] = True
            elif key == 'prefetch':
                entry['inexact'] = True
                entry['prefetch'] = True
            elif key == 'calls':
                entry['calls'] = ['sub_' + c.upper() if re.fullmatch(r'[0-9A-Fa-f]{8}', c) else c
                                  for c in value.split(',') if c]
            else:
                sys.exit(f'localize_native: hand.txt: {part!r} in the line of {name}')
        out[name] = entry
    return out


def native_call(entry):
    """The call of a hand-written native: `::banjo::hand::n_<id>::Native` with, for one that calls guest functions
    (hand.txt calls=), the header's struct of those calls as its first template argument."""
    if entry.get('calls'):
        return '::banjo::hand::n_%s::Native<Calls_%s>' % (entry['id'], entry['id'])
    return '::banjo::hand::n_%s::Native' % entry['id']


def calls_struct(entry, member_set, externs, hand, refs=()):
    """blur-nx (2026-11-16, the 15 ms batch): the guest calls of a hand-written native (hand.txt calls=), for one copy
    header. A native that calls guest functions gets this struct as its template argument C and calls C::sub_X(ctx,
    base, s) with the callee's arguments in ctx, as the guest code would; then `if (s.Stopped()) return true;`.
      - A callee in this header's closure runs as its copy f_sub_X (any form: the guard's logged run follows it, its
        stores recorded).
      - Any other callee is a real call of the generated function (the in-place copy on the Switch); in the guard's
        logged forms Open() stops the run there (the call is then not compared), as for the copies' own real calls.
    The native hands over registers through ctx itself (it holds none of the guest's), and sets ctx.r1 to the frame its
    original allocates, so the callees' frames land where they would."""
    lines = ['struct Calls_%s {' % entry['id']]
    for c in entry['calls']:
        if c in member_set and c in refs and c not in hand:
            lines.append('  template <class S, class... R>')
            lines.append('  [[gnu::always_inline]] static inline void %s(PPCContext& __restrict ctx, uint8_t* base, '
                         'S& s, R&... r) { f_%s(ctx, base, s, r...); }' % (c, c))
            continue
        lines.append('  template <class S>')
        if c in member_set and c in hand:
            lines.append('  [[gnu::always_inline]] static inline void %s(PPCContext& __restrict ctx, uint8_t* base, '
                         'S& s) { if (!%s(ctx, base, s)) f_%s(ctx, base, s); }' % (c, native_call(hand[c]), c))
        elif c in member_set:
            lines.append('  [[gnu::always_inline]] static inline void %s(PPCContext& __restrict ctx, uint8_t* base, '
                         'S& s) { f_%s(ctx, base, s); }' % (c, c))
        else:
            externs.add(c)
            lines.append('  [[gnu::always_inline]] static inline void %s(PPCContext& __restrict ctx, uint8_t* base, '
                         'S& s) { if (s.Open()) return; ::%s(ctx, base); }' % (c, c))
    lines.append('};')
    return lines


def skip_literal(regs):
    """The guard's RegSkip of banjo_hot_common.h for a set of register names."""
    gpr = fpr = cr = 0
    vr = [0, 0]
    ctr = xer = False
    for r in regs:
        if r == 'ctr':
            ctr = True
        elif r == 'xer':
            xer = True
        elif r.startswith('cr'):
            cr |= 1 << int(r[2:])
        elif r.startswith('r') and r[1:].isdigit():
            gpr |= 1 << int(r[1:])
        elif r.startswith('f'):
            fpr |= 1 << int(r[1:])
        elif r.startswith('v'):
            n = int(r[1:])
            vr[n >> 6] |= 1 << (n & 63)
        else:
            sys.exit(f'localize_native: no skip bit for register {r}')
    return ('{0x%08Xu, 0x%08Xu, {0x%016Xull, 0x%016Xull}, 0x%02Xu, %s, %s}'
            % (gpr, fpr, vr[0], vr[1], cr, 'true' if ctr else 'false', 'true' if xer else 'false'))


def strip_windows_only(text):
    """blur-nx (2026-11-13, M-28 of docs/cpu-moonshots-50-1113.md): the text without its Windows-only branches (#if
    defined(_WIN32) / #ifdef _WIN32 up to the matching #else, #elif or #endif; an #else branch is kept, the Switch
    compiles it). Code the Switch never compiles hooks nothing there. In Blur only blur_write_watch.cpp/.h has such
    branches naming guest addresses: a PC diagnostic that wraps sub_8216AE98, sub_8216CA28 and sub_8256D6D8 through the
    indirect-call table (SetFunction) and calls their __imp__ originals, which a copy leaves as they are; it kept those
    three out of the copies (0.1-0.2 ms a frame)."""
    out, skip_depth, depth = [], None, 0
    for line in text.split('\n'):
        d = re.match(r'\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)', line)
        if d:
            kind, rest = d.group(1), d.group(2)
            if kind in ('if', 'ifdef', 'ifndef'):
                depth += 1
                windows = (kind == 'ifdef' and rest.strip() == '_WIN32') or \
                          (kind == 'if' and re.fullmatch(r'\s*defined\s*\(?\s*_WIN32\s*\)?\s*(//.*)?', rest))
                if skip_depth is None and windows:
                    skip_depth = depth
                    continue
            elif kind in ('else', 'elif') and skip_depth == depth:
                skip_depth = None
                continue
            elif kind == 'endif':
                depth -= 1
                if skip_depth is not None and depth < skip_depth:
                    skip_depth = None
                    continue
        if skip_depth is None:
            out.append(line)
    return '\n'.join(out)


class Hooks:
    """What an app or SDK hook may replace: every 82xxxxxx (83xxxxxx: port 144) address and every identifier their sources' code mentions
    (comments and __imp__ references left out, as in sa2-nx's tool: a comment hooks nothing and __imp__sub_X is the
    original). The functions of localized.txt are not in it: a copy touches no more than its original."""

    def __init__(self, natives):
        self.addresses = set()
        self.words = set()
        addr_re = r'(?<![0-9A-Fa-f])(82[0-9A-Fa-f]{6})(?![0-9A-Fa-f])'
        for p in glob.glob(os.path.join(GEN, '*_init.cpp')):
            if re.search(r'\{ 0x83[0-9A-Fa-f]{6},', open(p, encoding='utf-8', errors='ignore').read()):
                addr_re = r'(?<![0-9A-Fa-f])(8[23][0-9A-Fa-f]{6})(?![0-9A-Fa-f])'
        roots = [os.path.join(APP, 'src'), os.path.join(ROOT, 'sdk', 'src'), os.path.join(ROOT, 'sdk', 'include')]
        tomls = [os.path.join(APP, 'config', 'renut_hooks.toml'),
                 os.path.join(APP, 'renut_config.toml'), os.path.join(APP, 'renut_manifest.toml')]
        paths = [(p, True) for p in tomls if os.path.isfile(p)]
        for root in roots:
            for d, _, fs in os.walk(root):
                if os.path.abspath(d).startswith(os.path.abspath(os.path.join(APP, 'src', 'cpu', 'hot'))):
                    continue
                for fn in fs:
                    if fn.endswith(('.cpp', '.h', '.inc', '.hpp', '.c')):
                        paths.append((os.path.join(d, fn), False))
        for path, toml in paths:
            try:
                text = open(path, encoding='utf-8', errors='ignore').read()
            except OSError:
                continue
            text = strip_comments(text, toml)
            if toml and os.environ.get('SSASR_COPIES_ARRAYS_AS_HOOKS', '0') != '1':
                for key in ('non_volatile_as_local_exclude', 'non_argument_as_local_keep', 'non_volatile_as_local_keep'):
                    m = re.search(r'^' + key + r'\s*=\s*\[', text, re.M)
                    if not m:
                        continue
                    depth, j = 0, m.end() - 1
                    while j < len(text):
                        if text[j] == '[':
                            depth += 1
                        elif text[j] == ']':
                            depth -= 1
                            if depth == 0:
                                break
                        j += 1
                    text = text[:m.start()] + ' ' + text[j + 1:]
            if not toml:
                text = strip_windows_only(text)
            text = re.sub(r'__imp__\w+', ' ', text)
            self.addresses.update(m.upper() for m in re.findall(addr_re, text))
            if not toml:
                self.words.update(re.findall(r'\b[A-Za-z_]\w{5,}\b', text))
        self.natives = set(natives)

    def replaced(self, name):
        if name in self.natives:
            return False
        if re.fullmatch(r'sub_[0-9A-F]{8}', name):
            return name[4:] in self.addresses
        return name in self.words


PURE_HOOK_FAMILIES = ('SetRenderStateHook', 'SetSamplerStateHook', 'GetRenderStateHook', 'GetSamplerStateHook',
                      'D3DDevice_SetTexture_hook', 'D3DDevice_SetStreamSource_hook', 'D3DDevice_SetIndices_hook',
                      'D3DDevice_SetVertexDeclaration_hook', 'D3DDevice_SetVertexShader_hook',
                      'D3DDevice_SetPixelShader_hook', 'D3DDevice_SetViewport_hook', 'D3DDevice_SetScissorRect_hook')
PURE_HOOKS_MORE = os.environ.get('RENUT_LOCALIZE_PURE_HOOKS_MORE', '1') != '0'
PURE_HOOKS_ALL = os.environ.get('RENUT_LOCALIZE_PURE_HOOKS_ALL', '1') != '0'
PURE_HOOKS_ALL_STATS = [0]
if PURE_HOOKS_MORE:
    PURE_HOOK_FAMILIES += ('D3DResource_AddRef_hook', 'D3DResource_Release_hook', 'D3DResource_GetType_hook',
                           'D3DTexture_GetSurfaceLevel_hook', 'D3DSurface_GetDesc_hook', 'GetTextureDimensions_hook',
                           'AlignTextureDimensions_hook', 'BlockSizeOfGpuFormat_hook',
                           'BeginRingBig_hook', 'D3DDevice_SetPredication_hook')
_PURE_HOOK_REACH = None


IMPORT_MEMBERS = os.environ.get('RENUT_LOCALIZE_IMPORT_MEMBERS', '1') != '0'
PURE_HOOK_MEMBERS = os.environ.get('RENUT_LOCALIZE_PURE_HOOK_MEMBERS', '1') != '0'
PROMOTED_CALL_MEMBERS = os.environ.get('RENUT_LOCALIZE_PROMOTED_CALL_MEMBERS', '1') != '0'
IMPORT_REACH = {
    'RtlEnterCriticalSection': (('r3', 'r13'), ('r3',)),
    'RtlLeaveCriticalSection': (('r3', 'r13'), ('r3',)),
    'RtlTryEnterCriticalSection': (('r3', 'r13'), ('r3',)),
    'KeTlsGetValue': (('r3',), ('r3',)),
    'KeTlsSetValue': (('r3', 'r4'), ('r3',)),
    'KeGetCurrentProcessType': (('r3',), ('r3',)),
    'KfAcquireSpinLock': (('r3', 'r13'), ('r3',)),
    'KfReleaseSpinLock': (('r3', 'r4', 'r13'), ('r3',)),
    'KeAcquireSpinLockAtRaisedIrql': (('r3', 'r13'), ('r3',)),
    'KeReleaseSpinLockFromRaisedIrql': (('r3', 'r13'), ('r3',)),
    'KeRaiseIrqlToDpcLevel': (('r3', 'r13'), ('r3',)),
    'KfLowerIrql': (('r3', 'r13'), ('r3',)),
    'KeBugCheckEx': (('r3', 'r4', 'r5', 'r6', 'r7'), ('r3',)),
    'DbgBreakPoint': (('r3',), ('r3',)),
    'NtSetEvent': (('r3', 'r4'), ('r3',)),
    'KeSetEvent': (('r3', 'r4', 'r5'), ('r3',)),
    'KeDelayExecutionThread': (('r3', 'r4', 'r5'), ('r3',)),
    'RtlNtStatusToDosError': (('r3',), ('r3',)),
    'NtAllocateVirtualMemory': (('r3', 'r4', 'r5', 'r6', 'r7'), ('r3',)),
    'NtFreeVirtualMemory': (('r3', 'r4', 'r5', 'r6'), ('r3',)),
    'RtlInitAnsiString': (('r3', 'r4'), ('r3',)),
    'RtlCompareMemoryUlong': (('r3', 'r4', 'r5'), ('r3',)),
    'RtlRaiseException': (('r3',), ('r3',)),
    'KeBugCheck': (('r3',), ('r3',)),
    'NtClearEvent': (('r3',), ('r3',)),
    'NtFlushBuffersFile': (('r3', 'r4'), ('r3',)),
    'MmFreePhysicalMemory': (('r3', 'r4'), ('r3',)),
    'NtReleaseSemaphore': (('r3', 'r4', 'r5'), ('r3',)),
    'NtWaitForSingleObjectEx': (('r1', 'r3', 'r4', 'r5', 'r6'), ('r3',)),
}


IMPORTS_ALL = os.environ.get('RENUT_LOCALIZE_IMPORTS_ALL', '1') != '0'
_IMPORTS_ALL_REACH = None


def import_reach(written):
    """(mention, change) of a call of a kernel import idea 96 lets into a member (or idea 116), or None."""
    global _IMPORTS_ALL_REACH
    if not IMPORT_MEMBERS or not written.startswith('__imp__'):
        return None
    listed = IMPORT_REACH.get(written[7:])
    if listed is not None or not IMPORTS_ALL:
        return listed
    if _IMPORTS_ALL_REACH is None:
        import import_reads
        _IMPORTS_ALL_REACH = {}
        for name, regs in import_reads.import_reads(ROOT).items():
            if regs is None or reg_liveness_mod.context_import(name):
                continue
            gpr_fpr = {r for r in regs if re.fullmatch(r'[rfv]\d+', r)}
            _IMPORTS_ALL_REACH[name] = (tuple(sorted(gpr_fpr | {'r1', 'r3', 'f1'})), tuple(sorted(gpr_fpr | {'r3', 'f1'})))
    return _IMPORTS_ALL_REACH.get(written)


def pure_hook_reach():
    """{'sub_X': (mention, change)} for the hooks of PURE_HOOK_FAMILIES (app/src/renut_engine/gpu/d3d/hooks)."""
    global _PURE_HOOK_REACH
    if _PURE_HOOK_REACH is not None:
        return _PURE_HOOK_REACH
    _PURE_HOOK_REACH = {}
    if os.environ.get('SSASR_PURE_HOOK_REACH', '1') != '1':
        return _PURE_HOOK_REACH
    texts = [open(f, encoding='utf-8', errors='replace').read()
             for f in sorted(glob.glob(os.path.join(APP, 'src', 'renut_engine', 'gpu', 'd3d', 'hooks', '*.cpp')))]
    text = '\n'.join(texts)
    sigs = {}
    for fam in PURE_HOOK_FAMILIES:
        m = re.search(r'\b(void|u32|uint32_t)\s+' + fam + r'\s*\(([^)]*)\)\s*\{', text)
        if not m:
            sys.exit('localize_native: pure hook %s not found in the hook sources' % fam)
        params = [p.strip() for p in m.group(2).split(',') if p.strip()]
        if any(re.search(r'\b(float|double|f32|f64)\b', p) for p in params) or len(params) > 8:
            sys.exit('localize_native: pure hook %s takes floats or more than 8 arguments' % fam)
        args = ['r%d' % (3 + i) for i in range(len(params))]
        change = ['r3'] if m.group(1) != 'void' else []
        sigs[fam] = (sorted(set(args) | set(change) | ({'r1'} if PURE_HOOKS_MORE else set()), key=lambda r: int(r[1:])),
                     change)
    for m in re.finditer(r'BANJO_RENUT_HOOK\((sub_[0-9A-F]{8}),\s*([A-Za-z_]\w*)(?:<[^>]*>)?\)', text):
        if m.group(2) in sigs:
            _PURE_HOOK_REACH[m.group(1)] = sigs[m.group(2)]
    if PURE_HOOKS_ALL:
        import import_reads
        hooks = import_reads.hook_reads(ROOT)
        all_src = '\n'.join(open(f, encoding='utf-8', errors='replace').read()
                            for f in glob.glob(os.path.join(APP, 'src', '**', '*.*'), recursive=True)
                            if f.endswith(('.cpp', '.h', '.inc', '.hpp')))
        other = set(re.findall(r'\b(?:REX_HOOK_RAW|BANJO_RENUT_HOOK_RAW|BANJO_RENUT_HOOK_SHARED|'
                               r'BANJO_RENUT_HOOK_RAW_SHARED)\(\s*(sub_[0-9A-F]{8})\b', all_src))
        typed = set(re.findall(r'^\s*BANJO_RENUT_HOOK\(\s*(sub_[0-9A-F]{8})\s*,', all_src, re.M))
        for name in sorted(typed - other - set(_PURE_HOOK_REACH)):
            got = hooks.get(int(name[4:], 16))
            if got is None or set(got[1]) != {int(name[4:], 16)}:
                continue
            regs = set(got[0]) | {'r1', 'r3', 'f1'}
            _PURE_HOOK_REACH[name] = (sorted(regs, key=lambda r: (r[0], int(r[1:]))), ['r3', 'f1'])
            PURE_HOOKS_ALL_STATS[0] += 1
    return _PURE_HOOK_REACH


class Reach:
    """For a call: the registers the callee and everything under it mention, and those they can change (strongly
    connected components over the call graph, on demand; sa2-nx's). ALL = unknown."""

    def __init__(self, index, hooks):
        self.funcs = index.funcs
        self.hooks = hooks
        self.memo = {}

    def own(self, name):
        imp = name.startswith('__imp__')
        base = name[7:] if imp else name
        known = import_reach(name)
        if known is not None:
            return set(known[0]), set(known[1]), ()
        pure = None if imp else pure_hook_reach().get(base)
        if pure is not None:
            return set(pure[0]), set(pure[1]), ()
        f = self.funcs.get(base)
        if f is None or f['unknown'] or (not imp and self.hooks.replaced(base)):
            return ALL, ALL, ()
        if any(s.startswith('host function') or 'setjmp' in s or 'longjmp' in s for s in f['special']):
            return ALL, ALL, ()
        return set(f['regs']), set(f['written']), list(f['callees'])

    def of(self, root):
        if root in self.memo:
            return self.memo[root]
        index, low, on_stack, stack, owns = {}, {}, set(), [], {}
        counter = 0
        frames = []

        def push(n):
            nonlocal counter
            index[n] = low[n] = counter
            counter += 1
            stack.append(n)
            on_stack.add(n)
            owns[n] = self.own(n)
            frames.append([n, owns[n][2], 0])

        push(root)
        while frames:
            frame = frames[-1]
            n, callees, pos = frame
            if pos < len(callees):
                frame[2] += 1
                c = callees[pos]
                if c in self.memo:
                    continue
                if c not in index:
                    push(c)
                elif c in on_stack:
                    low[n] = min(low[n], index[c])
                continue
            frames.pop()
            if frames:
                parent = frames[-1][0]
                low[parent] = min(low[parent], low[n])
            if low[n] != index[n]:
                continue
            members = []
            while True:
                w = stack.pop()
                on_stack.discard(w)
                members.append(w)
                if w == n:
                    break
            member_set = set(members)
            mention, change = set(), set()
            for w in members:
                regs, wr, callees = owns[w]
                if regs is ALL:
                    mention = ALL
                    break
                mention |= regs
                change |= wr
                for c in callees:
                    if c in member_set:
                        continue
                    rc = self.memo.get(c, (ALL, ALL))
                    if rc[0] is ALL:
                        mention = ALL
                        break
                    mention |= rc[0]
                    change |= rc[1]
                if mention is ALL:
                    break
            for w in members:
                self.memo[w] = (ALL, ALL) if mention is ALL else (mention, change)
        return self.memo[root]


ONLY_GOTO = re.compile(r'^\tgoto (loc_[0-9A-F]{8});$')
ANY_GOTO = re.compile(r'\bgoto (loc_[0-9A-F]{8});')
ONLY_RETURN = re.compile(r'^\t+(?:return;|\{ return; \})$')
ONLY_CALL = re.compile(r'^\t+(?:[A-Za-z_]\w*\(ctx, base\);|REX_CALL_INDIRECT_FUNC(?:_AT(?:_NC)?)?\([^;]*\);|'
                       r'ppc_trap\(ctx, base[^;]*\);)$|^\tif \(REX_PROMOTED_IS\(')
SWITCH_LINE = re.compile(r'^\t(?:case \d+:|default:)$|^\t\t(?:goto loc_[0-9A-F]{8};|__builtin_trap\(\);.*)$')


def line_writes(line):
    """The context registers one statement (in ctx form) can change. Everything that is not plainly a read counts."""
    if 'REX_LOOP_IN(' in line or 'REX_LOOP_LOCAL(' in line:
        return set()
    out = set()
    for m in REG.finditer(line):
        r = m.group(1)
        before = line[max(0, m.start() - 48):m.start()]
        after = line[m.end():m.end() + 80]
        if r[0] in 'rf' and r[1:].isdigit():
            a = re.match(r'(\.\w+)?(\[[^\]]*\])?(\s*(?:[-+*/|&^%]|<<|>>)?=(?!=))?', after)
            if a.group(1) and not a.group(3) and not re.search(r'&\s*$', before):
                continue
        elif r[0] == 'v' and r[1:].isdigit():
            if re.search(r'simde_mm_load_(?:si128\(\(simde__m128i\*\)|ps\()$', before):
                continue
            a = re.match(r'\.\w+\[[^\]]*\](\s*(?:[-+*/|&^%]|<<|>>)?=(?!=))?', after)
            if a and not a.group(1):
                continue
        out.add(r)
    return out


def dirty_sets(name, lines, call_mentions, entry=frozenset()):
    """For every statement: the registers whose local can differ from the context when the statement starts (changed
    on some path since the function's entry or since the last call that stored them). A return stores only those, a
    call only those its callee can reach: the path that changes two registers does not pay for the forty another
    path changes. call_mentions(line) -> the reach of each call on the line (ALL = everything).
    Returns ([set per line, None where the line is never reached], writes per line, the set at the function's end).
    entry: what can be dirty on entry (game-code idea 125: a by-reference member's caller's dirty locals)."""
    n = len(lines)
    label_at = {}
    for i, l in enumerate(lines):
        if LABEL.match(l):
            label_at[l.strip()[:-1]] = i
    succ = [None] * n
    writes = [set() for _ in range(n)]
    i = 0
    while i < n:
        l = lines[i]
        if l.startswith('\tswitch ('):
            j = i + 1
            targets = set()
            while j < n and lines[j] != '\t}':
                m = ANY_GOTO.search(lines[j])
                if not SWITCH_LINE.match(lines[j]):
                    sys.exit(f'localize_native: {name}: a switch body line this tool does not know: {lines[j].strip()}')
                if m:
                    targets.add(label_at[m.group(1)])
                j += 1
            succ[i] = sorted(targets)
            writes[i] = line_writes(l)
            i = j + 1
            continue
        m = ONLY_GOTO.match(l)
        if m:
            succ[i] = [label_at[m.group(1)]]
        elif ONLY_RETURN.match(l):
            succ[i] = []
        else:
            succ[i] = [i + 1] + [label_at[g.group(1)] for g in ANY_GOTO.finditer(l)]
        writes[i] = line_writes(l)
        i += 1
    dirty = [None] * (n + 1)
    dirty[0] = frozenset(entry)
    outs = [None] * n
    work = [0]
    while work:
        i = work.pop()
        if i >= n or succ[i] is None:
            continue
        d = set(dirty[i]) | writes[i]
        mentions = call_mentions(lines[i])
        refs_changed = set()
        any_refs = False
        ctx_rest = None
        for mention in mentions or ():
            if isinstance(mention, tuple) and mention and mention[0] == 'refs':
                refs_changed |= mention[1]
                any_refs = True
            elif isinstance(mention, tuple) and mention and mention[0] == 'refsctx':
                ctx_rest = mention[1]
        mentions = [x for x in (mentions or ()) if not (isinstance(x, tuple) and x and x[0] in ('refs', 'refsctx'))]
        if ctx_rest is not None:
            d = {r for r in d if r in ctx_rest}
        if any_refs:
            mentions = []
        if mentions and ONLY_CALL.match(lines[i]):
            stored = None
            for mention in mentions:
                s = set(d) if mention is ALL else (d & mention)
                stored = s if stored is None else (stored & s)
            d -= stored
        d |= refs_changed
        outs[i] = frozenset(d)
        for j in succ[i]:
            merged = frozenset(d) if dirty[j] is None else (dirty[j] | d)
            if merged != dirty[j]:
                dirty[j] = merged
                work.append(j)
    dirty_sets.outs = outs
    return dirty[:n], writes, dirty[n]


SHARED_RETURN_LINE = re.compile(r'^\s*return;\s*$')


def shared_returns(lines, dirty, writes, outs):
    """Game-code idea 118: the write-backs of a label's block that runs straight to a return (no call, jump, switch,
    other label or other return in it) moved onto its incoming edges. Returns ({return line: registers it writes back:
    those dirty on every edge, and those the block writes}, {edge: registers it writes back before it enters}), an edge
    being (line, label) for a goto there or (line, None) for the line falling into the label. Only labels every edge
    of which has a known set (none in a switch), and only where an edge has something the others lack."""
    label_at = {}
    for i, l in enumerate(lines):
        m = LABEL.match(l)
        if m:
            label_at[l.strip()[:-1]] = i
    gotos = {}
    for i, l in enumerate(lines):
        for g in ANY_GOTO.finditer(l):
            gotos.setdefault(g.group(1), []).append(i)
    at_return, on_edge = {}, {}
    for lab, j in label_at.items():
        r, block_writes = None, set()
        for k in range(j + 1, min(len(lines), j + 14)):
            l = lines[k]
            if LABEL.match(l) or ANY_GOTO.search(l) or CALL.search(l) or 'switch (' in l:
                break
            if RETURN.search(l):
                if SHARED_RETURN_LINE.match(l):
                    r = k
                break
            block_writes |= set(writes[k])
        if r is None or dirty[r] is None:
            continue
        edges = []
        for p in gotos.get(lab, ()):
            if j <= p <= r or outs[p] is None:
                edges = None
                break
            edges.append(((p, lab), outs[p]))
        if edges is None:
            continue
        prev = j - 1
        if prev >= 0 and outs[prev] is not None and not ONLY_GOTO.match(lines[prev]) and \
                not ONLY_RETURN.match(lines[prev]) and not LABEL.match(lines[prev]) and lines[prev] != '\t}':
            edges.append(((prev, None), outs[prev]))
        if len(edges) < 2:
            continue
        common = frozenset.intersection(*[e for _, e in edges])
        extra = {edge: set(e) - common - block_writes for edge, e in edges}
        if not any(extra.values()):
            continue
        at_return[r] = set(common) | block_writes | set(writes[r])
        for edge, regs_ in extra.items():
            if regs_:
                on_edge[edge] = regs_
    return at_return, on_edge


def call_joins(lines, dirty, writes, outs):
    """Game-code idea 120: {call line: (label, [(edge, its dirty set)], what the block writes)} for a label whose block
    runs straight (no other label, jump, return or switch, no other call) to a line with one call that is not a promoted
    one, entered only by gotos above it and by the line before it falling in. An edge is (line, label) for a goto,
    (line, None) for the fall-through."""
    label_at = {}
    for i, l in enumerate(lines):
        m = LABEL.match(l)
        if m:
            label_at[l.strip()[:-1]] = i
    gotos = {}
    for i, l in enumerate(lines):
        for g in ANY_GOTO.finditer(l):
            gotos.setdefault(g.group(1), []).append(i)
    out = {}
    for lab, j in label_at.items():
        c, block_writes = None, set()
        for k in range(j + 1, min(len(lines), j + 14)):
            l = lines[k]
            if LABEL.match(l) or ANY_GOTO.search(l) or RETURN.search(l) or 'switch (' in l:
                break
            calls = CALL.findall(l)
            if calls:
                if len(calls) == 1 and 'REX_PROMOTED' not in l and dirty[k] is not None:
                    c = k
                break
            block_writes |= set(writes[k])
        if c is None:
            continue
        edges = []
        for q in gotos.get(lab, ()):
            if q >= j or outs[q] is None:
                edges = None
                break
            edges.append(((q, lab), outs[q]))
        if edges is None:
            continue
        prev = j - 1
        if prev >= 0 and outs[prev] is not None and not ONLY_GOTO.match(lines[prev]) and \
                not ONLY_RETURN.match(lines[prev]) and not LABEL.match(lines[prev]) and lines[prev] != '\t}':
            edges.append(((prev, None), outs[prev]))
        if len(edges) < 2:
            continue
        out[c] = (lab, edges, block_writes)
    return out


NO_FLUSH_IMPORTS_ON = os.environ.get('RENUT_LOCALIZE_NO_FLUSH_IMPORTS', '1') != '0'
NO_FLUSH_IMPORTS = frozenset(('KeTlsGetValue KeTlsSetValue KeRaiseIrqlToDpcLevel KfRaiseIrql KfLowerIrql '
                              'KeGetCurrentProcessType RtlNtStatusToDosError RtlInitAnsiString RtlCompareMemoryUlong '
                              'KfAcquireSpinLock KeAcquireSpinLockAtRaisedIrql RtlEnterCriticalSection '
                              'RtlTryEnterCriticalSection').split())
IMPORT_CALL = re.compile(r'__imp__(\w+)\(ctx, base\)')


def syncing_import(line):
    if '__imp__' not in line:
        return False
    names = IMPORT_CALL.findall(line)
    if not names or not NO_FLUSH_IMPORTS_ON:
        return True
    return any(n.startswith('sub_') or n not in NO_FLUSH_IMPORTS for n in names)


def base_name(written):
    return written[7:] if written.startswith('__imp__') else written


def fits(index, hooks, name):
    """Why a function cannot be in a closure (or be a copy's root), or None."""
    f = index.funcs.get(name)
    if f is None:
        return 'not a generated function'
    if f['special']:
        return ', '.join(f['special'])
    return None


def closed_tree(index, hooks, name, limit, memo):
    """The functions under `name` (itself included) when every one of them can be a copy and none makes a call that
    cannot be repeated (indirect, trap aside, import, hooked); else a string saying why not. `name` as a base name."""
    if name in memo:
        return memo[name]
    seen = []
    stack = [name]
    why = None
    lines = 0
    while stack and why is None:
        n = stack.pop()
        if n in seen:
            continue
        f = index.funcs.get(n)
        why = fits(index, hooks, n)
        promoted_ = f.get('promoted', 0) if f is not None else 0
        if why is None and ((f['unknown'] - promoted_ and not INDIRECT_MEMBERS) or
                            (promoted_ and not PROMOTED_MEMBERS and not (PROMOTED_CALL_MEMBERS and INDIRECT_MEMBERS))):
            why = 'it (or %s under it) makes an indirect call' % n if n != name else 'it makes an indirect call'
        if why is not None:
            if n != name and not why.startswith('it (or'):
                why = '%s under it: %s' % (n, why)
            break
        seen.append(n)
        lines += f['lines']
        if lines > limit:
            why = 'its call tree is over %d lines' % limit
            break
        skip_targets = set(f.get('promoted_only', ())) if (PROMOTED_CALL_MEMBERS and not PROMOTED_MEMBERS) else set()
        for written in f['callees']:
            b = base_name(written)
            if written in skip_targets:
                continue
            if b not in index.funcs:
                if import_reach(written) is not None:
                    continue
                why = 'it (or %s under it) calls %s' % (n, written)
                break
            if not written.startswith('__imp__') and hooks.replaced(b):
                if PURE_HOOK_MEMBERS and b in pure_hook_reach():
                    continue
                why = 'an app hook may replace %s' % b
                break
            stack.append(b)
    memo[name] = why if why is not None else seen
    return memo[name]


CALL_BACK = os.environ.get('RENUT_LOCALIZE_CALL_BACK', '1') != '0'
CALL_BACK_STATS = [0]
HOT_CLOSURE_FACTOR = float(os.environ.get('RENUT_LOCALIZE_HOT_CLOSURE_FACTOR', '1'))
HOT_CLOSURE_STATS = [0]
CLOSURE_PGO = os.environ.get('RENUT_LOCALIZE_CLOSURE_PGO', '1') != '0'
HOT_MEMBER_FACTOR = int(os.environ.get('RENUT_LOCALIZE_HOT_MEMBER_FACTOR', '1'))
HOT_MEMBER_STATS = [0]
_pgo_callee_activity = None


def pgo_callee_activity():
    """{sub_X: activity in the PGO run} for closure_of's order (game-code idea 95); {} without a run or switched off."""
    global _pgo_callee_activity
    if _pgo_callee_activity is None:
        _pgo_callee_activity = {}
        if CLOSURE_PGO and os.path.isdir(PGO_DIR):
            try:
                import pgo_activity
                _pgo_callee_activity = pgo_activity.activity(PGO_DIR, GEN)[0]
            except Exception as e:
                print('localize_native: no PGO order for the closures (%s)' % e)
        if ACTIVITY_FILL and _pgo_callee_activity and os.path.isfile(HOT_ENTRIES_JSON):
            try:
                entries = json.load(open(HOT_ENTRIES_JSON))
                both = sorted(_pgo_callee_activity[f] / n for f, n in entries.items()
                              if n > 0 and _pgo_callee_activity.get(f, 0) > 0)
                if both:
                    ratio = both[len(both) // 2]
                    for f, n in entries.items():
                        if n > 0 and _pgo_callee_activity.get(f, 0) <= 0:
                            _pgo_callee_activity[f] = max(1, int(ratio * n))
                            ACTIVITY_FILL_STATS[0] += 1
            except (OSError, ValueError):
                pass
    return _pgo_callee_activity


def closure_of(index, hooks, root, max_lines, max_member):
    """The root and the direct callees that come along as copies: those whose whole call tree can be repeated by the
    guard and is small (a copy is for the hot path; the cold subsystems a function reaches stay real calls). A call
    of the root to itself is a call to its own copy. Returns (members in order, {name as written: why it stays a
    real call})."""
    members = [root]
    left_out = {}
    total = index.funcs[root]['lines']
    memo = {}
    callees = list(index.funcs[root]['callees'])
    act = pgo_callee_activity()
    if act:
        callees.sort(key=lambda w: -act.get(base_name(w), 0))
    for written in callees:
        b = base_name(written)
        if b in members:
            continue
        why = None
        if not written.startswith('__imp__') and hooks.replaced(b):
            why = 'an app hook may replace it'
        tree = None
        if why is None:
            tree = closed_tree(index, hooks, b, max_member, memo)
            if (isinstance(tree, str) and tree.startswith('its call tree is over') and HOT_MEMBER_FACTOR > 1 and act
                    and act.get(b, 0) * 4 >= act.get(root, 0) > 0):
                tree = closed_tree(index, hooks, b, max_member * HOT_MEMBER_FACTOR, {})
                if not isinstance(tree, str):
                    HOT_MEMBER_STATS[0] += 1
            if isinstance(tree, str):
                why = tree
            elif root in tree and not CALL_BACK:
                why = 'it calls back'
            elif root in tree:
                CALL_BACK_STATS[0] += 1
        if why is None:
            extra = [m for m in tree if m not in members]
            size = sum(index.funcs[m]['lines'] for m in extra)
            busy = act and act.get(b, 0) * 4 >= act.get(root, 0) > 0
            if total + size > max_lines and not (busy and HOT_CLOSURE_FACTOR > 1 and
                                                 total + size <= max_lines * HOT_CLOSURE_FACTOR):
                why = 'the closure is full'
            else:
                if total + size > max_lines:
                    HOT_CLOSURE_STATS[0] += 1
                members.extend(extra)
                total += size
        if why is not None:
            left_out[written] = why
    return members, left_out


def shown(path):
    try:
        return os.path.relpath(path, ROOT)
    except ValueError:
        return path


def fnv1a64(data, h=0xCBF29CE484222325):
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


_ADDRESSES = None


def addresses(gen):
    """name -> (guest address, bytes up to the next function) from the generated function table."""
    global _ADDRESSES
    if _ADDRESSES is None:
        text = open(gen_file(gen, 'init.cpp'), encoding='utf-8').read()
        table = [(int(a, 16), n) for a, n in re.findall(r'^\t\{ 0x([0-9A-F]{8}), (\w+) \},$', text, re.M)]
        table.sort()
        _ADDRESSES = {}
        for k, (a, n) in enumerate(table):
            end = table[k + 1][0] if k + 1 < len(table) else a + 4
            _ADDRESSES[n] = (a, end - a)
    return _ADDRESSES


def identifier(name):
    return name[4:] if re.fullmatch(r'sub_[0-9A-F]{8}', name) else name


VEC_LR = re.compile(r'^(\t+)REX_STV([LR])X(_C)?\(ea, ([\w.\[\]]+)\);$')


def store_line(l):
    """A line with its guest stores recorded first (the Fast policy's Note is a constant true)."""
    stores = False
    if 'REX_STORE_' in l:
        l = l.replace('REX_STORE_', 'BANJO_HOT_STORE_')
        stores = True
    m = VEC_LR.match(l)
    if m:
        span = ('(u32)(ea), 16u - ((u32)(ea) & 0xFu)' if m.group(2) == 'L'
                else '(u32)(ea) & ~0xFu, (u32)(ea) & 0xFu')
        l = '%sif (s.Note(%s)) REX_STV%sX%s(ea, %s);' % (m.group(1), span, m.group(2), m.group(3) or '', m.group(4))
        stores = True
    elif any(f in l for f in ('REX_STVLX(', 'REX_STVRX(', 'REX_STVLX_C(', 'REX_STVRX_C(')):
        sys.exit('localize_native: an unaligned vector store in a form this tool does not record: ' + l.strip()[:120])
    if RAW_VECTOR_STORE.match(l):
        at = l.index('REX_RAW_ADDR(') + len('REX_RAW_ADDR(')
        depth, k = 1, at
        while depth:
            depth += {'(': 1, ')': -1}.get(l[k], 0)
            k += 1
        l = '\tif (s.Note((u32)(%s), 16)) %s' % (l[at:k - 1], l.lstrip('\t'))
        stores = True
    m = RAW_MEMSET.match(l)
    if m:
        l = '\tif (s.Note((u32)(%s), %s)) %s' % (m.group(1), m.group(3), l.lstrip('\t'))
        stores = True
    return l, stores


MS_ADDR = r'[\w.]+(?: [+-] [\w.]+)?'
MS_PAIR = re.compile(r'(?P<i>\t+)ea = (?P<e1>' + MS_ADDR + r');\n'
                     r'(?P=i)if \(s\.Note\(\(u32\)\(ea\), 16u - \(\(u32\)\(ea\) & 0xFu\)\)\) REX_STVLX(?:_C)?\(ea, (?P<v>\w+)\);\n'
                     r'(?P=i)if \(s\.Stopped\(\)\) return;\n'
                     r'(?P=i)ea = (?P<e2>' + MS_ADDR + r');\n'
                     r'(?P=i)if \(s\.Note\(\(u32\)\(ea\) & ~0xFu, \(u32\)\(ea\) & 0xFu\)\) REX_STVRX(?:_C)?\(ea, (?P=v)\);\n'
                     r'(?P=i)if \(s\.Stopped\(\)\) return;\n')
MS_STORE = r'(?P=i)BANJO_HOT_STORE_U32(?:_C)?\(ea, (?P=v)\.u32\[3 - \(\(ea & 0xF\) >> 2\)\]\);\n(?P=i)if \(s\.Stopped\(\)\) return;\n'
MS_QUAD = re.compile(r'(?P<i>\t+)ea = \((?P<x>\w+)\.u32\) & ~0x3;\n'
                     r'(?P=i)BANJO_HOT_STORE_U32(?:_C)?\(ea, (?P<v>\w+)\.u32\[3 - \(\(ea & 0xF\) >> 2\)\]\);\n(?P=i)if \(s\.Stopped\(\)\) return;\n'
                     r'(?P=i)ea = \((?P=x)\.u32 \+ (?P<a>\w+)\.u32\) & ~0x3;\n' + MS_STORE +
                     r'(?P=i)ea = \((?P=x)\.u32 \+ (?P<b>\w+)\.u32\) & ~0x3;\n' + MS_STORE +
                     r'(?P=i)ea = \((?P=x)\.u32 \+ (?P<c>\w+)\.u32\) & ~0x3;\n' + MS_STORE)
F_FUNC = re.compile(r'^[^\n]*\bvoid f_\w+\(PPCContext& __restrict ctx, uint8_t\* base, \[\[maybe_unused\]\] S& s\) \{\n.*?^\}\n',
                    re.M | re.S)


MERGED = [0, 0, 0]
LANE_FORM = re.compile(r'REX_LANE_U32\((\w+), 3 - \(\(ea & 0xF\) >> 2\)\)')
IDX_FORM = re.compile(r'(?<![\w.])(\w+)\.u32\[3 - \(\(ea & 0xF\) >> 2\)\]')
MERGED_ONE_CARD = os.environ.get('RENUT_MERGED_STORE_ONE_CARD', '1') != '0'
ROOT_SPEC = os.environ.get('RENUT_LOCALIZE_ROOT_SPEC', '1') != '0'
ROOT_IN_SYMBOL = [0]
RESULTS_LIVE_OUT = os.environ.get('RENUT_LOCALIZE_RESULTS_LIVE_OUT', '1') != '0'
EXIT_ABI_CR = os.environ.get('RENUT_LOCALIZE_EXIT_ABI_CR', '1') != '0'
CR_CTR_LIVE = os.environ.get('RENUT_LOCALIZE_CR_CTR', '1') != '0'
OPEN_CALL_SYNCS = os.environ.get('RENUT_LOCALIZE_OPEN_CALL_SYNCS', '1') != '0'
OPEN_SYNC_STATS = [0]
R1_KEEP = os.environ.get('RENUT_LOCALIZE_R1_KEEP', '1') != '0'
R1_PROOF = os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'strict', 'r1_preserve.json')
R1_PROOF_ASSUMED = os.path.join(ROOT, 'out', 'cpu_aggressive_proofs', 'assumed_early', 'r1_preserve.json')
if os.environ.get('RENUT_LOCALIZE_R1_ASSUMED', '1') != '0' and os.path.isfile(R1_PROOF_ASSUMED):
    R1_PROOF = R1_PROOF_ASSUMED
R1_KEEP_STATS = [0]
R1_RET = os.environ.get('RENUT_LOCALIZE_R1_RET', '1') != '0'
R1_RET_STATS = [0]
JOIN_KEEP_RET = os.environ.get('RENUT_LOCALIZE_JOIN_KEEP_RET', '1') != '0'
RETURN_BLOCK = re.compile(r'\{ (?:ctx\.\w+ = l_\w+; )*(?:REX_CARD_FLUSH\(\); )?return; \}')


def join_split(l):
    """(head, tail) of a join's call line: the tail is its last return's write-back block, '' without one or with
    JOIN_KEEP_RET off. Only the head's stores are the call's hand-over."""
    blocks = list(RETURN_BLOCK.finditer(l)) if JOIN_KEEP_RET else []
    return (l[:blocks[-1].start()], l[blocks[-1].start():]) if blocks else (l, '')


_r1_preserving = None


def r1_preserving():
    global _r1_preserving
    if _r1_preserving is None:
        try:
            _r1_preserving = frozenset(json.load(open(R1_PROOF))['preserving'])
        except (OSError, ValueError, KeyError, TypeError):
            _r1_preserving = frozenset()
    return _r1_preserving


PGO_SHARD = int(os.environ.get('RENUT_LOCALIZE_PGO_SHARD', '96'))
PGO_DIR = os.path.join(ROOT, 'pgo-inplace')
EXIT_ABI_CR_REGS = ('ctr', 'xer', 'cr0', 'cr1', 'cr5', 'cr6', 'cr7')
MEMBER_LOCALS = os.environ.get('RENUT_LOCALIZE_MEMBER_LOCALS', '1') != '0'
MEMBER_LOCALS_STATS = [0, 0, 0]
MEMBER_LOCALS_LOOPS = os.environ.get('RENUT_LOCALIZE_MEMBER_LOCALS_LOOPS', '1') != '0'
SHARED_RUN = os.environ.get('RENUT_LOCALIZE_SHARED_CARD_RUN', '1') != '0'
SHARED_RUN_STATS = [0]


def merge_vector_stores(text):
    """The header's text with the two idioms merged inside the f_* functions; (text, pairs, quads)."""
    counts = [0, 0]

    def pair(m):
        counts[0] += 1
        i, e1, e2, v = m.group('i', 'e1', 'e2', 'v')
        second_card = '' if MERGED_ONE_CARD else ' REX_CARD(ea + 16u);'
        orig = m.group(0)
        return (f'#if !defined(SASRT_HOT_MERGED_STORES_OFF)\n'
                f'{i}if (uint32_t({e2}) == uint32_t({e1}) + 16u && ::banjo::hand::detail::Straight(uint32_t({e1}), 16u)) [[likely]] {{\n'
                f'{i}\tea = {e1};\n'
                f'{i}\tif (s.Note((u32)(ea), 16u)) {{ simde_mm_storeu_si128((simde__m128i*)REX_RAW_ADDR(ea), REX_BSWAP128(simde_mm_load_si128((simde__m128i*){v}.u8))); REX_CARD(ea);{second_card} }}\n'
                f'{i}\tif (s.Stopped()) return;\n'
                f'{i}\tea = {e2};\n'
                f'{i}}} else {{\n#endif\n'
                + orig +
                f'#if !defined(SASRT_HOT_MERGED_STORES_OFF)\n{i}}}\n#endif\n')

    def quad(m):
        counts[1] += 1
        i, x, v, a, b, c = m.group('i', 'x', 'v', 'a', 'b', 'c')
        orig = m.group(0)
        return (f'#if !defined(SASRT_HOT_MERGED_STORES_OFF)\n'
                f'{i}if ({a}.u32 == 4u && {b}.u32 == 8u && {c}.u32 == 12u && ::banjo::hand::detail::Straight({x}.u32 & ~0x3u, 16u)) [[likely]] {{\n'
                f'{i}\tif (!::banjo::hand::detail::StoreWordsOfVector(base, s, {x}.u32 & ~0x3u, {v})) return;\n'
                f'{i}\tea = ({x}.u32 + {c}.u32) & ~0x3;\n'
                f'{i}}} else {{\n#endif\n'
                + orig +
                f'#if !defined(SASRT_HOT_MERGED_STORES_OFF)\n{i}}}\n#endif\n')

    def func(m):
        t = LANE_FORM.sub(r'\1.u32[3 - ((ea & 0xF) >> 2)]', m.group(0))
        t = MS_PAIR.sub(pair, t)
        t = MS_QUAD.sub(quad, t)
        return IDX_FORM.sub(r'REX_LANE_U32(\1, 3 - ((ea & 0xF) >> 2))', t)

    text = F_FUNC.sub(func, text)
    return text, counts[0], counts[1]


def merged_loads_wanted():
    """Port 438: does the generator write merged loads? THEFT4_LOCALIZE_MERGED_LOADS=1 or 0 in the environment (the
    SASRT_LOCALIZE_* way), else app/CMakeLists.txt's `set(THEFT4_HOT_MERGED_LOADS ON|OFF)`, read like
    BANJO_HOT_SHARD_COUNT (shard_count above: app/generated is shared by every build folder, so no folder's cache can
    choose). No line, or another value: off."""
    env = os.environ.get('THEFT4_LOCALIZE_MERGED_LOADS', '').strip()
    if env in ('0', '1'):
        return env == '1'
    if env:
        print(f'localize_native: THEFT4_LOCALIZE_MERGED_LOADS={env!r} is neither 0 nor 1: app/CMakeLists.txt decides')
    try:
        text = open(os.path.join(APP, 'CMakeLists.txt'), encoding='utf-8', errors='replace').read()
    except OSError:
        return False
    m = re.search(r'^[ \t]*set\(THEFT4_HOT_MERGED_LOADS[ \t]+(\w+)[ \t]*\)', text, re.M)
    return bool(m) and m.group(1).upper() in ('ON', 'TRUE', 'YES', '1')


MERGED_LOADS_ON = merged_loads_wanted()
MERGED_LOADS = [0, 0, 0]
MERGED_LOADS_INCLUDE = '#include "cpu/hot/banjo_merged_loads.h"  // port 438: tools/localize_native.py, merge_vector_loads\n'
ML_L = re.compile(r'^(?P<i>\t+)temp\.u32 = (?P<e>' + MS_ADDR + r');\n'
                  r'(?P=i)simde_mm_store_si128\(\(simde__m128i\*\)(?P<v>[\w.]+)\.u8, REX_SHUFFLE_TABLE\(simde_mm_load_si128\('
                  r'\(simde__m128i\*\)REX_RAW_ADDR\(temp\.u32 & ~0xF\)\), &VectorMaskL\[\(temp\.u32 & 0xF\) \* 16\]\)\);\n')
ML_R = re.compile(r'^(?P<i>\t+)temp\.u32 = (?P<e>' + MS_ADDR + r');\n'
                  r'(?P=i)simde_mm_store_si128\(\(simde__m128i\*\)(?P<v>[\w.]+)\.u8, temp\.u32 & 0xF \? REX_SHUFFLE_TABLE\('
                  r'simde_mm_load_si128\(\(simde__m128i\*\)REX_RAW_ADDR\(temp\.u32 & ~0xF\)\), &VectorMaskR\[\(temp\.u32 & 0xF\) '
                  r'\* 16\]\) : simde_mm_setzero_si128\(\)\);\n')
ML_O = re.compile(r'^(?P<i>\t+)simde_mm_store_si128\(\(simde__m128i\*\)(?P<c>[\w.]+)\.u8, simde_mm_or_si128\(simde_mm_load_si128\('
                  r'\(simde__m128i\*\)(?P<x>[\w.]+)\.u8\), simde_mm_load_si128\(\(simde__m128i\*\)(?P<y>[\w.]+)\.u8\)\)\);\n')
ML_FUNC = re.compile(r'^[^\n]*\bvoid f_\w+\(PPCContext& __restrict ctx, uint8_t\* base, \[\[maybe_unused\]\] S& s'
                     r'(?:, PPCV?Register& l_\w+)*\) \{\n.*?^\}\n', re.M | re.S)
ML_DEST = re.compile(r'^\t+(?:simde_mm_store_\w+\((?:\((?:simde__m128i|float|double|uint\w*|int\w*)\*\))?)?'
                     r'((?:ctx\.)?[A-Za-z_]\w*)[.\[ ]')
ML_REGS = re.compile(r'((?:ctx\.)?[A-Za-z_]\w*)\.(?:u|s)\d+')
ML_CALL = re.compile(r'([A-Za-z_][\w:]*)\s*(?:<[^<>()]*>)?\s*\(')
ML_CALLS_OK = re.compile(r'simde_mm_(?!store|stream|maskmove)\w+|u?int(?:8|16|32|64)_t|int|float|double|compare|'
                         r'enableFlushMode|disableFlushMode')
ML_NOT_IN_GAP = re.compile(r'(?<![\w.])(?:base|temp|ea|s|vTemp)\b|(?<![\w.])(?:return|goto|if|else|for|while|do|switch|'
                           r'case|default|break|continue)\b|[{}#"\']|\bREX_|\bBANJO_|__builtin|\bsub_[0-9A-Fa-f]')
ML_GAP = 6
ML_CONST16 = re.compile(r'^\t((?:l_)?r\d+)\.s64 = 16;$', re.M)
ML_FLOW = re.compile(r'^\w+:\s*$|^\t+(?:case [^:\n]+|default):|\b(?:goto|switch|break|continue)\b|^#|["\']|'
                     r'^\t+(?:if \(.*\)|else|for \(.*\)|while \(.*\)|do)\s*$', re.M)
ML_TAKEN = re.compile(r'(?:&|\+\+|--)\s*$')
ML_WRITE = re.compile(r'\s*(?:<<|>>|[-+*/%&|^])?=(?!=)|\s*(?:\+\+|--)')
ML_FIELDS = re.compile(r'(?:\.\w+)*(?:\[[^\]\n]*\])*')
ML_METHOD = re.compile(r'\s*(?:<[^<>()\n]*>)?\s*\(')


def ml_written(text, name, start=0):
    """Can `text` (from offset `start` on) change register `name`: an assignment of any kind to it or a field of it,
    ++ or --, its address, a method of it, or the register handed on whole (a member's reference argument, a macro's
    operand)? The one whole use taken as a read is the copy into the context (`ctx.rN = name;`, the write-backs and a
    call's hand-over)."""
    for m in re.finditer(r'(?<![\w.])' + re.escape(name) + r'(?!\w)', text[start:]):
        a, b = start + m.start(), start + m.end()
        if ML_TAKEN.search(text, max(0, a - 16), a):
            return True
        tail = ML_FIELDS.match(text, b).end()
        if tail == b:
            if not (re.search(r'(?<![\w.])ctx\.\w+ = $', text[max(0, a - 48):a]) and text.startswith(';', b)):
                return True
            continue
        if ML_WRITE.match(text, tail) or ML_METHOD.match(text, tail):
            return True
    return False


def const16_regs(body):
    """{register: offset of its statement} for the registers `body` (an f_* function) sets to 16 at its top level,
    above every label, goto and other jump, and never changes after that statement (ml_written): 16 wherever they are
    read below it. A triple above the statement is not taken (merge_vector_loads checks the offset)."""
    regs = {}
    first = body.find('\n') + 1
    for m in ML_CONST16.finditer(body):
        r = m.group(1)
        before = body[first:m.start()]
        if ML_FLOW.search(before) or before.count('{') != before.count('}'):
            continue
        if r in regs or ml_written(body, r, m.end()):
            regs.pop(r, None)
            continue
        regs[r] = m.start()
    return regs


def ml_safe(line, keep):
    """Port 438: may `line` sit between two statements of a merged triple? One statement of register arithmetic (the
    allow list: ML_CALLS_OK, no memory, no jump, no logger, no temp or ea) that changes none of `keep`."""
    t = line.rstrip('\n')
    if not t.startswith('\t') or not t.endswith(';') or t.count(';') != 1 or ML_NOT_IN_GAP.search(t):
        return False
    d = ML_DEST.match(t)
    if not d or d.group(1) in keep:
        return False
    if any(not ML_CALLS_OK.fullmatch(c) for c in ML_CALL.findall(t, d.end())):
        return False
    return not any(ml_written(t, k, d.end()) for k in keep)


def merge_vector_loads(text):
    """Port 438: the header's text with the lvlx / lvrx / vor triples merged inside the f_* functions (and the include
    of their helpers when one was); (text, triples, of them without the run-time offset test)."""
    count = [0, 0]

    def func(m):
        body = m.group(0)
        lines = body.splitlines(keepends=True)
        starts = [0]
        for line in lines:
            starts.append(starts[-1] + len(line))
        sixteen = const16_regs(body)
        out, k = [], 0
        while k < len(lines):
            ml = ML_L.match(''.join(lines[k:k + 2]))
            if not ml:
                out.append(lines[k])
                k += 1
                continue
            i, e1, va = ml.group('i', 'e', 'v')
            regs1 = set(ML_REGS.findall(e1))
            j, gap1, mr = k + 2, [], None
            while j < len(lines) and len(gap1) <= ML_GAP:
                mr = ML_R.match(''.join(lines[j:j + 2]))
                if mr or not ml_safe(lines[j], regs1 | {va}):
                    break
                gap1.append(lines[j])
                j += 1
            if not mr or mr.group('i') != i or mr.group('v') == va:
                out.append(lines[k])
                k += 1
                continue
            e2, vb = mr.group('e', 'v')
            regs2 = set(ML_REGS.findall(e2))
            q, gap2, mo = j + 2, [], None
            while q < len(lines) and len(gap2) <= ML_GAP:
                mo = ML_O.match(lines[q])
                if mo or not ml_safe(lines[q], regs1 | regs2 | {va, vb}):
                    break
                gap2.append(lines[q])
                q += 1
            if (not mo or mo.group('i') != i or {mo.group('x'), mo.group('y')} != {va, vb}
                    or any(not ml_safe(g, regs2) for g in gap1)):
                out.append(lines[k])
                k += 1
                continue
            n = count[0]
            count[0] += 1
            w, ok = f'mlw_{n}', f'mlk_{n}'
            same = f'uint32_t({e2}) == uint32_t({e1}) + 16u && '
            if any(e2 in (f'{r}.u32 + {e1}', f'{e1} + {r}.u32') and at < starts[k] for r, at in sixteen.items()):
                same = ''
                count[1] += 1
            out.append(f'#if !defined(THEFT4_HOT_MERGED_LOADS_OFF)\n'
                       f'{i}simde__m128i {w};\n{i}bool {ok};\n'
                       f'{i}{ok} = {same}::banjo::hand::detail::Straight(uint32_t({e1}), 16u);\n'
                       f'{i}if ({ok}) [[likely]] {{\n'
                       f'{i}\t{w} = REX_BSWAP128(simde_mm_loadu_si128((simde__m128i*)REX_RAW_ADDR(uint32_t({e1}))));\n'
                       f'{i}\t::banjo::hot::merged_loads::Check(base, uint32_t({e1}), {w});\n'
                       f'{i}}}\n'
                       f'#endif\n')
            out.append(lines[k])
            out.append(f'#if !defined(THEFT4_HOT_MERGED_LOADS_OFF)\n'
                       f'{i}if ({ok}) [[likely]] simde_mm_store_si128((simde__m128i*){va}.u8, simde_mm_andnot_si128('
                       f'::banjo::hot::merged_loads::RightBytesMask(temp.u32), {w}));\n{i}else\n#endif\n')
            out.append(lines[k + 1])
            out.extend(gap1)
            out.append(lines[j])
            out.append(f'#if !defined(THEFT4_HOT_MERGED_LOADS_OFF)\n'
                       f'{i}if ({ok}) [[likely]] simde_mm_store_si128((simde__m128i*){vb}.u8, simde_mm_and_si128('
                       f'::banjo::hot::merged_loads::RightBytesMask(temp.u32), {w}));\n{i}else\n#endif\n')
            out.append(lines[j + 1])
            out.extend(gap2)
            out.append(f'#if !defined(THEFT4_HOT_MERGED_LOADS_OFF)\n'
                       f'{i}if ({ok}) [[likely]] simde_mm_store_si128((simde__m128i*){mo.group("c")}.u8, {w});\n'
                       f'{i}else\n#endif\n')
            out.append(lines[q])
            k = q + 1
        return ''.join(out)

    text = ML_FUNC.sub(func, text)
    if count[0]:
        at = text.find('#pragma once\n')
        at = at + len('#pragma once\n') if at >= 0 else 0
        text = text[:at] + MERGED_LOADS_INCLUDE + text[at:]
    return text, count[0], count[1]


def localize(index, hooks, reach, root, what, opts, out_dir, quiet=False, hand=None):
    funcs = index.funcs
    hand = hand or {}
    if root not in funcs:
        sys.exit(f'localize_native: {root} is not a generated function')
    why = fits(index, hooks, root)
    if why:
        sys.exit(f'localize_native: {root} cannot be a copy: {why}')
    if hooks.replaced(root) and not opts.get('replaced'):
        sys.exit(f'localize_native: {root} is mentioned by an app or SDK source: a hook may replace it already')
    max_lines = int(opts.get('closure', 6000))
    members, left_out = closure_of(index, hooks, root, max_lines, int(opts.get('member', 1200)))
    for callee_, why_ in left_out.items():
        key_ = re.sub(r'\d+', 'N', re.sub(r'sub_[0-9A-F]{8}', 'X', why_))
        CLOSURE_WHY[key_] = CLOSURE_WHY.get(key_, 0) + 1
        CLOSURE_LEFT.append((root, callee_, why_))
    member_set = set(members)
    externs = set()
    stats = {'calls_closed': 0, 'calls_open': 0, 'synced': []}

    def call_reach(m):
        """(what the callee and everything under it mention, what they can change, is it a copy of this header)."""
        written_name = m.group(1)
        b = base_name(written_name) if written_name else None
        if b in member_set and not (CALL_BACK and b == members[0]):
            return reach.of(b) + (True,)
        if written_name is not None:
            return reach.of(written_name) + (False,)
        if m.group(0).startswith('ppc_trap('):
            return {'r3', 'r4'}, set(), False
        return ALL, ALL, False

    sync_memo = {}
    member_refs = {}

    def call_syncs(name):
        """blur-nx (2026-11-16, CG-11): can a call of this function (or anything under it) synchronise with another
        thread? True when unsure (a cycle while it is being decided, a function outside the index)."""
        b = base_name(name) or name
        if NO_FLUSH_IMPORTS_ON and name.startswith('__imp__') and b in NO_FLUSH_IMPORTS:
            return False
        if b in sync_memo:
            return sync_memo[b]
        sync_memo[b] = True
        f = index.funcs.get(b)
        if f is None or f['unknown'] or hooks.replaced(b) or name.startswith('__imp__') or (hand and b in hand):
            return True
        if any(s.startswith('host function') or 'setjmp' in s or 'longjmp' in s for s in f['special']):
            return True
        for _, l in index.body(b):
            if ATOMIC_LOAD.match(l) or ATOMIC_CAS.match(l) or ATOMIC_FENCE.match(l) or 'storeFromGuest' in l or \
                    syncing_import(l) or 'REX_CALL_INDIRECT' in l or 'ppc_trap(' in l or 'REX_MM_' in l:
                return True
        result = any(call_syncs(c) for c in f['callees'])
        sync_memo[b] = result
        return result

    def call_text(m, me, my_regs, my_written, localized, site=None):
        """The replacement of one call statement. my_written: the registers that can be dirty here. site: the guest
        instruction index of the statement in its function (tools/reg_liveness.py's call sites), when known."""
        written_name = m.group(1)
        b = base_name(written_name) if written_name else None
        mention, change, closed = call_reach(m)
        if not closed and written_name:
            externs.add(written_name)
        if not localized:
            if closed:
                return '{ o_%s(ctx, base, s); if (s.Stopped()) return; }' % b
            return '{ s.Open(); return; }'
        if me in member_refs:
            my_regs = member_refs[me]
            if MEMBER_ENTRY_DIRTY:
                hs = set(my_written)
                kept_w = [r for r in member_refs[me] if r in hs]
                MEMBER_ENTRY_STATS[2] += len(member_refs[me]) - len(kept_w)
                my_written = kept_w
            else:
                my_written = member_refs[me]
        if closed and b in member_refs:
            mine = set(my_regs)
            pre, post, args = '', '', []
            skip_mask = 0
            after_mask = None
            if site is not None:
                fm = re.match(r'^(?:__imp__)?sub_([0-9A-F]{8})$', me)
                bm = re.match(r'^sub_([0-9A-F]{8})$', b)
                row = site_row(int(fm.group(1), 16), int(bm.group(1), 16), site) if (fm and bm) else None
                if row:
                    skip_mask = row[1]
                    after_mask = row[2]
            unloaded = MEMBER_TEMPS_STATS[1]
            for r in member_refs[b]:
                if r in mine:
                    args.append('l_' + r)
                else:
                    before_r, after_r = member_temp(r, type_of(r), change is ALL or r in change, skip_mask,
                                                   after_mask)
                    pre += before_r
                    post += after_r
                    args.append('t_' + r)
            if MEMBER_TEMPS_STATS[1] > unloaded:
                MEMBER_TEMPS_STATS[0] += 1
            if b in refs_ctx:
                rest_out = [r for r in my_written if r not in member_refs[b]]
                rest_in = [r for r in my_regs if r not in member_refs[b]]
                if skip_mask:
                    rest_out = [r for r in rest_out if reg_bit(r) is None or not (skip_mask >> reg_bit(r) & 1)]
                pre = ''.join(f'ctx.{r} = l_{r}; ' for r in rest_out) + pre
                post += ''.join(f'l_{r} = ctx.{r}; ' for r in rest_in)
                REFS_WITH_CTX_STATS[1] += 1
            stats['calls_closed'] += 1
            MEMBER_REFS_STATS[0] += 1
            flush = CARD_FLUSH if call_syncs(b) else ''
            if SHARED_RUN and CARD_RUNS:
                args.append('rex_card_run')
                SHARED_RUN_STATS[0] += 1
                if not MEMBER_RUN_FLUSH and flush:
                    flush = ''
                    MEMBER_RUN_FLUSH_STATS[0] += 1
            return ('{ ' + pre + flush + 'f_%s(ctx, base, s%s); ' % (b, ''.join(', ' + x for x in args)) + post +
                    'if (s.Stopped()) return; }')
        out_regs = my_written if mention is ALL else [r for r in my_written if r in mention]
        if (not closed or CLOSED_CALL_LIVENESS) and site is not None and written_name:
            mm = re.match(r'^(?:__imp__)?sub_([0-9A-F]{8})$', written_name)
            fm = re.match(r'^(?:__imp__)?sub_([0-9A-F]{8})$', me)
            row = site_row(int(fm.group(1), 16), int(mm.group(1), 16), site) if (mm and fm) else None
            if row:
                kept = [r for r in out_regs if reg_bit(r) is None or not (row[1] >> reg_bit(r) & 1)]
                if len(kept) < len(out_regs):
                    k = 4 if closed else 0
                    CALL_SKIPPED[k] += 1
                    CALL_SKIPPED[k + 1] += len(out_regs) - len(kept)
                    out_regs = kept
        if not closed and site is not None and not written_name and m.group(0).startswith('REX_CALL_INDIRECT'):
            fm = re.match(r'^(?:__imp__)?sub_([0-9A-F]{8})$', me)
            mask = reg_liveness()['indirect'].get(int(fm.group(1), 16), {}).get(site) if fm else None
            if mask:
                kept = [r for r in out_regs if reg_bit(r) is None or not (mask >> reg_bit(r) & 1)]
                if len(kept) < len(out_regs):
                    CALL_SKIPPED[2] += 1
                    CALL_SKIPPED[3] += len(out_regs) - len(kept)
                    out_regs = kept
        in_regs = my_regs if change is ALL else [r for r in my_regs if r in change]
        if R1_KEEP and not closed and b and 'r1' in in_regs and b in r1_preserving() and not hooks.replaced(b):
            in_regs = [r for r in in_regs if r != 'r1']
            R1_KEEP_STATS[0] += 1
        if ABI_TRUST and not closed:
            kept_in = [r for r in in_regs if r not in NONVOLATILE]
            if len(kept_in) < len(in_regs):
                ABI_SKIPPED[0] += 1
                ABI_SKIPPED[1] += len(in_regs) - len(kept_in)
                in_regs = kept_in
        before = ''.join(f'ctx.{r} = l_{r}; ' for r in out_regs)
        after = ''.join(f' l_{r} = ctx.{r};' for r in in_regs)
        stats['synced'].append((len(out_regs), len(in_regs)))
        if closed:
            stats['calls_closed'] += 1
            if b in hand:
                return ('{ ' + before + CARD_FLUSH + 'if (!%s(ctx, base, s)) { f_%s(ctx, base, s); '
                        'if (s.Stopped()) return; } else if (s.Stopped()) return;%s }' % (native_call(hand[b]), b, after))
            flush = CARD_FLUSH if call_syncs(b) else ''
            return '{ ' + before + flush + 'f_%s(ctx, base, s); if (s.Stopped()) return;' % b + after + ' }'
        stats['calls_open'] += 1
        open_flush = CARD_FLUSH
        if OPEN_CALL_SYNCS and CARD_FLUSH and written_name and b and not call_syncs(b):
            open_flush = ''
            OPEN_SYNC_STATS[0] += 1
        return '{ if (s.Open()) return; ' + before + open_flush + m.group(0) + after + ' }'

    calls_to = {m: 0 for m in members}
    callees_of = {}
    for name in members:
        callees_of[name] = set()
        for l in (text for _, text in index.body(name)):
            for m in CALL.finditer(l):
                b = base_name(m.group(1)) if m.group(1) else None
                if b in member_set and not (CALL_BACK and b == members[0]):
                    calls_to[b] += 1
                    callees_of[name].add(b)

    def reaches_itself(name):
        seen, stack = set(), list(callees_of[name])
        while stack:
            n = stack.pop()
            if n == name:
                return True
            if n not in seen:
                seen.add(n)
                stack.extend(callees_of[n])
        return False

    inline_limit = int(opts.get('inline', 300))
    forced = {m for m in members[1:] if not reaches_itself(m) and
              (funcs[m]['lines'] <= inline_limit or calls_to[m] == 1) and inline_limit > 0}
    if HOT_INLINE and inline_limit > 0 and hot_entries():
        for m in members[1:]:
            if (m not in forced and hot_entries().get(m, 0) >= HOT_INLINE_MIN and calls_to[m] <= HOT_INLINE_SITES and
                    funcs[m]['lines'] <= HOT_INLINE_FACTOR * inline_limit and not reaches_itself(m)):
                forced.add(m)
                HOT_INLINE_STATS[0] += 1
                HOT_INLINE_STATS[1] += calls_to[m]
    forced -= {h for h in hand if not hand[h].get('prefetch')}
    if CONST_ARGS and inline_limit > 0:
        literal = re.compile(r'^\tctx\.(r\d+)\.s64 = -?\d+;$')
        for name in members:
            ls = [l for _, l in index.body(name)]
            for i, l in enumerate(ls):
                for m in re.finditer(r'\b(?:__imp__)?(sub_[0-9A-F]{8})\(ctx, base\);', l):
                    b = m.group(1)
                    if (b not in members[1:] or b in forced or (b in hand and not hand[b].get('prefetch'))
                            or reaches_itself(b) or calls_to[b] > 3 or funcs[b]['lines'] > 4 * inline_limit):
                        continue
                    for k in range(i - 1, max(-1, i - 9), -1):
                        if LOOP_LABEL.match(ls[k]):
                            break
                        mc = literal.match(ls[k])
                        if mc and mc.group(1) in funcs[b]['regs'] and not any(
                                re.search(r'\bctx\.' + mc.group(1) + r'\.\w+ = ', ls[q]) for q in range(k + 1, i)):
                            forced.add(b)
                            CONST_ARG_FORCED[0] += 1
                            break

    if INLINED_CAP > 0 and forced:
        calls_from = {}
        for name in members:
            k_ = {}
            for l in (text for _, text in index.body(name)):
                for m in CALL.finditer(l):
                    b = base_name(m.group(1)) if m.group(1) else None
                    if b in member_set and not (CALL_BACK and b == members[0]):
                        k_[b] = k_.get(b, 0) + 1
            calls_from[name] = sorted(k_.items())

        def inlined_sizes():
            size = {}

            def sz(f):
                if f not in size:
                    size[f] = funcs[f]['lines']
                    size[f] = funcs[f]['lines'] + sum(k * sz(b) for b, k in calls_from.get(f, ()) if b in forced)
                return size[f]
            return sz

        def copies_in(f):
            order, seen = [], set()

            def walk(g):
                seen.add(g)
                for b, _ in calls_from.get(g, ()):
                    if b in forced and b not in seen:
                        walk(b)
                order.append(g)
            walk(f)
            mult = {f: 1}
            for g in reversed(order):
                for b, k in calls_from.get(g, ()):
                    if b in forced:
                        mult[b] = mult.get(b, 0) + mult.get(g, 0) * k
            return mult

        sz = inlined_sizes()
        emitted_ = [members[0]] + [m for m in members[1:] if m not in forced]
        before_ = max(sz(f) for f in emitted_)
        capped_ = False
        for _ in range(len(members)):
            sz = inlined_sizes()
            emitted_ = [members[0]] + [m for m in members[1:] if m not in forced]
            worst = max(emitted_, key=sz)
            if sz(worst) <= INLINED_CAP:
                break
            mult = copies_in(worst)
            cands = [((mult[b] - 1) * sz(b), b) for b in mult if b in forced and mult[b] > 1]
            if not cands:
                break
            _, b = max(cands)
            forced.discard(b)
            INLINED_CAP_STATS[1] += 1
            capped_ = True
        if capped_:
            sz = inlined_sizes()
            INLINED_CAP_STATS[0] += 1
            INLINED_CAP_STATS[2] += before_
            INLINED_CAP_STATS[3] += max(sz(f) for f in [members[0]] + [m for m in members[1:] if m not in forced])

    natives_calls = {c for m in members if m in hand
                     if not (MEMBER_REFS_NATIVES and m in GENERATED_NATIVES)
                     for c in (hand[m].get('calls') or ())}
    refs_ctx = {}
    member_set_ = set(members)
    if MEMBER_REFS and (root not in hand or MEMBER_REFS_HAND):
        for mb in members[1:]:
            if mb in forced and mb not in hand and mb not in natives_calls:
                mention_b, change_b = reach.of(mb)[0], reach.of(mb)[1]
                if mention_b is not ALL and change_b is not ALL and len(mention_b) <= 64:
                    member_refs[mb] = sorted(mention_b, key=order)
                    why = 'by reference'
                elif REFS_WITH_CTX and (mention_b is ALL or change_b is ALL):
                    seen_, todo_, own_m, own_c = set(), [mb], set(), set()
                    while todo_:
                        f_ = todo_.pop()
                        if f_ in seen_ or f_ not in funcs:
                            continue
                        seen_.add(f_)
                        own_m |= set(funcs[f_]['regs'])
                        own_c |= set(funcs[f_]['written'])
                        todo_.extend(c_ for c_ in callees_of.get(f_, ()) if c_ in member_set_)
                    if len(own_m) <= 64:
                        member_refs[mb] = sorted(own_m, key=order)
                        refs_ctx[mb] = set(own_c)
                        REFS_WITH_CTX_STATS[0] += 1
                        why = 'by reference, the unknown at its calls (idea 122)'
                    else:
                        why = 'over 64 registers'
                else:
                    why = ('mentions or changes everything' if mention_b is ALL or change_b is ALL else
                           'over 64 registers')
            else:
                why = ('not inlined' if mb not in forced else 'a hand native' if mb in hand else
                       "a native's guest call")
            MEMBER_REFS_WHY[why] = MEMBER_REFS_WHY.get(why, 0) + 1
        MEMBER_REFS_STATS[1] += len(member_refs)

    regs_of = {}
    def in_loop_call(nm, b):
        """Is a call of b in nm's body between a label and a later goto back to it (idea 137)?"""
        ls = [l for _, l in index.body(nm)]
        labels = {}
        for i, l in enumerate(ls):
            mm = LOOP_LABEL.match(l)
            if mm:
                labels.setdefault(mm.group(1), i)
        inside = set()
        for j, l in enumerate(ls):
            for lab in re.findall(r'goto (loc_[0-9A-F]+);', l):
                if lab in labels and labels[lab] < j:
                    inside.update(range(labels[lab], j + 1))
        pat = re.compile(r'(?<![\w])(?:__imp__)?' + re.escape(b) + r'\(ctx, base\)')
        return any(pat.search(ls[i]) for i in inside)

    if MEMBER_LOCALS and member_refs:
        for nm in members:
            if nm in member_refs:
                continue
            own = set(funcs[nm]['regs'])
            body_text = '\n'.join(l for _, l in index.body(nm))
            need = {}
            for b in callees_of[nm]:
                if b not in member_refs:
                    continue
                sites = len(re.findall(r'(?<![\w])(?:__imp__)?' + re.escape(b) + r'\(ctx, base\)', body_text))
                if MEMBER_LOCALS_LOOPS and sites == 1 and in_loop_call(nm, b):
                    sites = 2
                    MEMBER_LOCALS_STATS[2] += 1
                for r in member_refs[b]:
                    if r not in own:
                        need[r] = need.get(r, 0) + sites
            extra = [r for r, n in need.items() if n >= 2]
            if extra:
                regs_of[nm] = sorted(set(funcs[nm]['regs']) | set(extra), key=order)
                MEMBER_LOCALS_STATS[0] += 1
                MEMBER_LOCALS_STATS[1] += len(extra)

    declarations = []
    dead_out = set()
    member_after = (site_after_union(index, members, set(members))
                    if MEMBER_SITE_KEEP and CALL_LIVENESS and reg_liveness()['sites'] else {})
    blocks = 0
    entry_block = {}
    block_insns = {}
    block_of_line = []
    original_lines = {}
    topo = members
    entry_dirty = {}
    cyclic = set()
    if MEMBER_ENTRY_DIRTY and member_refs:
        indeg = {m_: 0 for m_ in members}
        for nm in members:
            for b_ in callees_of.get(nm, ()):
                if b_ in indeg and b_ != nm and b_ != members[0]:
                    indeg[b_] += 1
                elif b_ == nm:
                    cyclic.add(nm)
        ready = [m_ for m_ in members if indeg[m_] == 0]
        topo = []
        while ready:
            nm = ready.pop(0)
            topo.append(nm)
            for b_ in sorted(callees_of.get(nm, ())):
                if b_ in indeg and b_ != nm and b_ != members[0]:
                    indeg[b_] -= 1
                    if indeg[b_] == 0:
                        ready.append(b_)
        placed = set(topo)
        cyclic |= {m_ for m_ in members if m_ not in placed}
        topo += [m_ for m_ in members if m_ not in placed]
    for name in topo:
        numbered = index.body(name)
        lines = [l for _, l in numbered]
        text = '\n'.join(lines)
        regs = regs_of.get(name, funcs[name]['regs'])
        cold = set()
        if COLD_REGS and name not in member_refs and hot_insns().get(name):
            cold = cold_registers(name, numbered, regs, hot_insns()[name], member_refs,
                                  insn_of_line(os.path.join(GEN, funcs[name]['file'])))
            if cold:
                regs = [r for r in regs if r not in cold]
                COLD_STATS[0] += 1
                COLD_STATS[1] += len(cold)
        shared_run = SHARED_RUN and CARD_RUNS and name in member_refs
        written = [r for r in funcs[name]['written'] if r not in cold]
        keep_out = live_out_keep(name)
        if (keep_out is not None and name != root and name not in member_refs and
                member_after.get(name) is not None):
            mask_ = member_after[name]

            def keep_out(r, k_=keep_out, m_=mask_):
                if not k_(r):
                    return False
                if r in ('r1', 'r2', 'r13'):
                    return True
                b_ = reg_bit(r)
                return True if b_ is None else bool(m_ >> b_ & 1)
            narrowed = sum(1 for r in written if live_out_keep(name)(r) and not keep_out(r))
            if narrowed:
                MEMBER_SITE_STATS[0] += 1
                MEMBER_SITE_STATS[1] += narrowed
        if keep_out is not None:
            dead_out.update((name, r) for r in written if not keep_out(r))
        for m in PROMOTED.finditer(text):
            externs.add(m.group(1))
        if name in PREFETCH_RULES:
            have = {l.strip()[:-1] for l in lines if LABEL.match(l)}
            gone = sorted(set(PREFETCH_RULES[name]) - have)
            if gone:
                sys.exit(f'localize_native: {name}: prefetch_rules.txt names {", ".join(gone)}, which its code no '
                         f'longer has (the guest code under the rule changed: check the rule)')
        def mentions_of(l, regs=regs):
            out = []
            for m in CALL.finditer(l):
                b_ = base_name(m.group(1)) if m.group(1) else None
                if b_ in refs_ctx:
                    out.append(('refs', refs_ctx[b_] & set(regs)))
                    out.append(('refsctx', set(member_refs[b_])))
                elif b_ in member_refs:
                    out.append(('refs', set(reach.of(b_)[1]) & set(regs)))
                else:
                    out.append(call_reach(m)[0])
            return out
        entry = frozenset()
        dregs = regs
        if MEMBER_ENTRY_DIRTY and name in member_refs:
            dregs = member_refs[name]
            entry = (frozenset(entry_dirty[name]) if name in entry_dirty and name not in cyclic else
                     frozenset(member_refs[name]))
            MEMBER_ENTRY_STATS[0] += 1
            MEMBER_ENTRY_STATS[1] += len(member_refs[name]) - len(entry)
        dirty, writes, dirty_end = dirty_sets(name, lines, lambda l, r_=dregs: mentions_of(l, regs=r_), entry=entry)
        outs = dirty_sets.outs
        if cold:
            dirty = [None if d is None else frozenset(d - cold) for d in dirty]
            writes = [set(w) - cold for w in writes]
            dirty_end = None if dirty_end is None else frozenset(dirty_end - cold)
            outs = [None if d is None else frozenset(d - cold) for d in outs]
        if MEMBER_ENTRY_DIRTY and member_refs:
            caller_regs = set(member_refs[name]) if name in member_refs else set(regs)
            for at_, l_ in enumerate(lines):
                for m_ in CALL.finditer(l_):
                    b_ = base_name(m_.group(1)) if m_.group(1) else None
                    if b_ in member_refs:
                        refs_b = set(member_refs[b_])
                        h_ = refs_b if dirty[at_] is None else set(dirty[at_] | writes[at_])
                        entry_dirty.setdefault(b_, set()).update((h_ & refs_b) | (refs_b - caller_regs))
        ret_at, ret_edges = ({}, {})
        if SHARED_RETURNS and name not in member_refs:
            ret_at, ret_edges = shared_returns(lines, dirty, writes, outs)
            if ret_at:
                SHARED_RETURN_STATS[0] += len(ret_at)
        joins = call_joins(lines, dirty, writes, outs) if CALL_JOINS and name not in member_refs else {}
        body_at = {}
        raw = index.files.get(funcs[name]['file']) or []
        a0 = funcs[name]['at'][0]
        node_at = reg_liveness_mod.node_of_lines(raw[a0:funcs[name]['at'][1]]) if CALL_LIVENESS and raw else []
        in_loop, counted_barriers = loop_info(lines)
        file_lines = original_lines.setdefault(funcs[name]['file'], {})
        sync_texts, return_texts = {}, {}
        for localized in (True, False):
            body = []
            block = None
            if localized:
                block = blocks
                blocks += 1
                entry_block[name] = block
                for k in range(funcs[name]['at'][0] - 1, funcs[name]['at'][1] + 1):
                    file_lines[k + 1] = block
                body.append((f'\ts.Hit({block});', block))
            pending = False
            in_switch = False
            for at, (number, l) in enumerate(numbered):
                here = sorted(written if dirty[at] is None else (dirty[at] | writes[at]), key=order)
                sync_out = sync_texts.get(tuple(here))
                if sync_out is None:
                    sync_out = sync_texts[tuple(here)] = ''.join(f'ctx.{r} = l_{r}; ' for r in here)
                here_ret = here
                if TAIL_REFS and RETURN.search(untail(l)) and CALL.search(l):
                    extra = set()
                    for mention in mentions_of(l):
                        if isinstance(mention, tuple) and mention and mention[0] == 'refs':
                            extra |= mention[1]
                    if extra - set(here):
                        here_ret = sorted(set(here) | extra, key=order)
                        TAIL_REFS_STATS[0] += 1
                if at in ret_at:
                    here_ret = sorted(ret_at[at], key=order)
                if R1_RET and localized and 'r1' in regs and 'r1' not in cold and name not in member_refs and \
                        'r1' not in here_ret and RETURN.search(untail(l)) and CALL.search(l):
                    here_ret = sorted(set(here_ret) | {'r1'}, key=order)
                    R1_RET_STATS[0] += 1
                sync_ret = return_texts.get(tuple(here_ret))
                if sync_ret is None:
                    sync_ret = return_texts[tuple(here_ret)] = ''.join(
                        f'ctx.{r} = l_{r}; ' for r in here_ret if keep_out is None or keep_out(r))
                if name in member_refs:
                    sync_ret = ''
                if localized:
                    if LABEL.match(l):
                        block = blocks
                        blocks += 1
                        pending = False
                        body.append((l, block))
                        body.append((f'\ts.Hit({block});', block))
                        for stmt in PREFETCH_RULES.get(name, {}).get(l.strip()[:-1], ()):
                            body.append(('\t' + REG.sub(lambda m: m.group(0) if m.group(1) in cold else
                                                         'l_' + m.group(1), stmt), block))
                            LOOP_STATS[2] += 1
                        file_lines[number] = block
                        continue
                    if pending:
                        block = blocks
                        blocks += 1
                        pending = False
                        body.append((f'\ts.Hit({block});', block))
                    file_lines[number] = block
                    k_ = node_at[number - 1 - a0] if 0 <= number - 1 - a0 < len(node_at) else None
                    if k_ is not None:
                        block_insns.setdefault(block, set()).add((name, k_))
                    if l.startswith('\tswitch ('):
                        in_switch = True
                    elif in_switch and l == '\t}':
                        in_switch = False
                        pending = True
                    if not in_switch and (GOTO.search(l) or RETURN.search(l)):
                        pending = True
                    l = REG.sub(lambda m: m.group(0) if m.group(1) in cold else 'l_' + m.group(1), l)
                if localized and at in counted_barriers:
                    LOOP_STATS[1] += 1
                    continue
                l, stores = store_line(l)
                l = atomic_stop(l)
                site = node_at[number - 1 - a0] if 0 <= number - 1 - a0 < len(node_at) else None
                l = untail(l)
                l = CALL.sub(lambda m: call_text(m, name, regs, here, localized, site), l)
                ret_flush = '' if shared_run else CARD_FLUSH
                if localized and (sync_ret or ret_flush):
                    l = RETURN.sub(lambda m: m.group(0) if 'if (s.' in l[max(0, m.start() - 24):m.start()]
                                   else '{ ' + sync_ret + ret_flush + 'return; }', l)
                if localized and at in joins:
                    lab_, edges_, bw_ = joins[at]
                    common_ = frozenset.intersection(*[e for _, e in edges_])
                    union_ = frozenset.union(*[e for _, e in edges_])
                    head_, tail_ = join_split(l)
                    stored_ = set(re.findall(r'ctx\.(\w+) = l_\1; ', head_))
                    move_ = {r for r in stored_ if r in union_ and r not in common_ and r not in bw_}
                    if move_ and all(e_[0] in body_at for e_, _ in edges_):
                        for r in move_:
                            head_ = head_.replace(f'ctx.{r} = l_{r}; ', '')
                        l = head_ + tail_
                        CALL_JOIN_STATS[0] += 1
                        for (ep, lab), regs_ in edges_:
                            st_ = ''.join(f'ctx.{r} = l_{r}; ' for r in sorted(move_ & regs_, key=order))
                            if not st_:
                                continue
                            CALL_JOIN_STATS[1] += len(move_ & regs_)
                            first_, last_ = body_at[ep]
                            if lab is None:
                                t_, b_ = body[last_]
                                body[last_] = (t_ + ' ' + st_.strip(), b_)
                            else:
                                t_, b_ = body[first_]
                                body[first_] = (re.sub(r'\bgoto %s;' % re.escape(lab), '{ ' + st_ + 'goto %s; }' % lab,
                                                       t_), b_)
                fall_wb = ''
                if localized and ret_edges:
                    for (ep, lab), regs_ in ret_edges.items():
                        if ep != at:
                            continue
                        wb = ''.join(f'ctx.{r} = l_{r}; ' for r in sorted(regs_, key=order)
                                     if keep_out is None or keep_out(r))
                        if not wb:
                            continue
                        SHARED_RETURN_STATS[1] += 1
                        if lab is None:
                            fall_wb = wb
                        else:
                            l = re.sub(r'\bgoto %s;' % re.escape(lab), '{ ' + wb + 'goto %s; }' % lab, l)
                first_entry = len(body)
                body.append((l, block))
                if stores:
                    body.append(('\tif (s.Stopped()) return;', block))
                if fall_wb:
                    body.append(('\t' + fall_wb.strip(), block))
                if localized:
                    body_at[at] = (first_entry, len(body) - 1)
                if localized and PREFETCH and at in in_loop:
                    mc = CHASE.match(l)
                    if mc:
                        body.append((f'\tREX_PREFETCH_GUEST({mc.group(1)}.u32);', block))
                        LOOP_STATS[0] += 1
            if localized:
                how = ('[[gnu::always_inline]] static inline' if name in forced
                       else '[[gnu::noinline, gnu::cold]] static' if name in hand and not hand[name].get('prefetch')
                       else 'BANJO_HOT_ROOT_SPEC static' if (ROOT_SPEC and name == root and name not in hand and
                                                             not reaches_itself(name))
                       else 'static')
                refs_params = ''.join(f', {type_of(r)}& l_{r}' for r in member_refs.get(name, ()))
                if shared_run:
                    refs_params += ', u32& rex_card_run'
                head = (f'template <class S>\n{how} '
                        f'void f_{name}(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s{refs_params})')
                declarations.append(head + ';')
                block_of_line.append((head.split('\n')[0], None))
                block_of_line.append((head.split('\n')[1] + ' {', entry_block[name]))
                if CARD_RUNS and not shared_run:
                    block_of_line.append(('\tREX_CARD_RUN_DECL', entry_block[name]))
                for r in (regs if name not in member_refs else ()):
                    block_of_line.append((f'\t{type_of(r)} l_{r} = ctx.{r};', entry_block[name]))
                block_of_line.extend(body)
                end = sorted(written if dirty_end is None else dirty_end, key=order)
                if keep_out is not None:
                    end = [r for r in end if keep_out(r)]
                if name in member_refs:
                    end = []
                if end and not (numbered and ONLY_RETURN.match(numbered[-1][1])):
                    block_of_line.append(('\t' + ' '.join(f'ctx.{r} = l_{r};' for r in end), block))
                if CARD_RUNS and not shared_run and not (numbered and ONLY_RETURN.match(numbered[-1][1])):
                    block_of_line.append(('\tREX_CARD_FLUSH();', block))
                block_of_line.append(('}', block))
                block_of_line.append(('', None))
            else:
                head = (f'static void o_{name}(PPCContext& __restrict ctx, uint8_t* base, '
                        f'[[maybe_unused]] ::banjo::hot::Logged& s)')
                declarations.append(head + ';')
                block_of_line.append((head + ' {', None))
                if CARD_RUNS:
                    block_of_line.append(('\tREX_CARD_RUN_DECL', None))
                block_of_line.extend((l, None) for l, _ in body)
                block_of_line.append(('}', None))
                block_of_line.append(('', None))

    addr = addresses(index.gen)
    image = open(IMAGE, 'rb').read() if os.path.isfile(IMAGE) else None
    if image is None:
        sys.exit('localize_native: out/renut_image.bin is missing (the code generator writes it: tools\\pc_env.bat)')
    ranges = []
    h = 0xCBF29CE484222325
    for name in members:
        a, n = addr[name]
        ranges.append((a, n))
        h = fnv1a64(image[a - IMAGE_BASE:a - IMAGE_BASE + n], h)
    rid = identifier(root)
    callees = [m for m in members[1:]]
    hand_members = [m for m in members if m in hand]
    skip = set()

    def tree_written(m):
        """ssasr-nx (2026-11-26): what m and everything it calls write. A native stands in for m's whole call tree
        unless it calls guest functions itself (hand.txt calls=), so the registers its callees leave are the
        original's too (this game's memcpy: its 128-byte misaligned helper sub_82171AE0 leaves v1-v9, which the
        native does not reproduce; the guard compared them and stopped the native at its first such call)."""
        if hand[m].get('calls'):
            return set(funcs[m]['written'])
        seen, stack, out = set(), [m], set()
        while stack:
            n = stack.pop()
            if n in seen or n not in funcs:
                continue
            seen.add(n)
            out |= set(funcs[n]['written'])
            stack.extend(base_name(c) for c in funcs[n]['callees'] if base_name(c))
        return out

    for m in hand_members:
        if not hand[m].get('inexact'):
            skip |= tree_written(m) - hand[m]['exact']
    root_keep = live_out_keep(root)
    if root_keep is not None:
        skip |= {r for m in members for r in funcs[m]['written'] if not root_keep(r)}
        if GUARD_SKIP_ALL_DEAD:
            skip |= {r for r in GUARD_REGS if not root_keep(r)}
    LIVE_OUT_DROPPED[0] += sum(1 for m, _ in dead_out if m in members)
    entry = (f'if (!{native_call(hand[root])}(ctx, base, s)) f_{root}(ctx, base, s);'
             if root in hand else f'f_{root}(ctx, base, s);')
    native_body = '  ::banjo::hot::Fast s;\n  ' + entry
    if ROOT_SPEC and root not in hand and not reaches_itself(root):
        externs.add(root)
        native_body = ('#if BANJO_HOT_ROOT_IN_SYMBOL  // game-code idea 20: the body is the generated function\'s symbol\n'
                       f'  ::{root}(ctx, base);\n#else\n{native_body}\n#endif')
        ROOT_IN_SYMBOL[0] += 1
    for m in hand_members:
        if hand[m].get('calls'):
            declarations.extend([''] + calls_struct(hand[m], member_set, externs, hand, member_refs))
    hand_note = ('' if not hand_members else
                 '\n// Hand-written natives in front of their copies (app/src/cpu/hot/banjo_hand_natives.h): '
                 + ', '.join(hand_members) + '.\n// Registers the guard does not compare for this hook (they leave '
                 'them as they found them): ' + (', '.join(sorted(skip, key=order)) or 'none') + '.')
    left = ''.join(f'\n//   {k}: {v}' for k, v in sorted(left_out.items()))
    synced = ', '.join(f'{a}/{b}' for a, b in stats['synced'])
    top = f'''// {root}: {what or "localized copy"}.
// GENERATED by tools/localize_native.py from app/generated/{funcs[root]["file"]} (do not edit; tools/post_codegen.py
// writes it again after every codegen). The recompiled function's own statements with its {len(funcs[root]["regs"])} context registers
// in C++ locals ({len(funcs[root]["written"])} of them written back at a return), {len(callees)} callee(s) as copies of their own{": " + ", ".join(callees) if callees else ""}.
// Calls: {stats["calls_closed"]} to copies, {stats["calls_open"]} real (registers stored before / loaded after each: {synced or "-"}).
// Real calls, which a guarded call cannot repeat:{left or " none"}
// f_*<Fast> runs; f_*<Logged> and o_* (the original statements) record their guest stores for the guard
// (app/src/cpu/banjo_hot_guest.cpp); f_*<Counting> counts block entries for tools/hot_arm_compare.py.{hand_note}
// Mechanism from sa2-nx (GPL-3.0).
#pragma once
#ifndef BANJO_HOT_NATIVE_SPEC  // port 81: app/src/cpu/banjo_hot_guest.h's (SASRT_HOT_IN_PLACE), when included first
#define BANJO_HOT_NATIVE_SPEC [[gnu::noinline]]
#endif
#ifndef BANJO_HOT_ROOT_SPEC  // game-code idea 20: app/src/cpu/banjo_hot_guest.h's (in place), when included first
#define BANJO_HOT_ROOT_SPEC
#endif
#ifndef BANJO_HOT_ROOT_IN_SYMBOL  // game-code idea 20: app/src/cpu/banjo_hot_guest.h's (in place)
#define BANJO_HOT_ROOT_IN_SYMBOL 0
#endif

{"".join(f"REX_EXTERN({c});" + chr(10) for c in sorted(externs))}
namespace banjo::hot::n_{rid} {{

{chr(10).join(declarations)}
'''.split('\n')
    bottom = f'''// The guest code these copies were made from (first call: the hook stays off unless it is loaded unchanged).
inline constexpr ::banjo::hot::CodeRange kCode[] = {{{", ".join(f"{{0x{a:08X}u, {n}u}}" for a, n in ranges)}}};
inline constexpr uint64_t kCodeHash = 0x{h:016X}ull;
inline std::atomic<uint64_t> g_hits[{blocks}];  // banjo_hot_count
inline constexpr ::banjo::hot::RegSkip kSkip = {skip_literal(skip)};

BANJO_HOT_NATIVE_SPEC inline void Native(PPCContext& ctx, uint8_t* base) {{
{native_body}
}}
// The in-place hook's call (app/src/cpu/banjo_hot_guest.h, BANJO_HOT_ENTRY_HEADERS): the copy's body, inline there.
[[gnu::always_inline]] inline void Entry(PPCContext& ctx, uint8_t* base) {{
  ::banjo::hot::Fast s;
  {entry}
}}
inline void NativeLogged(PPCContext& ctx, uint8_t* base, ::banjo::hot::Logged& s) {{ {entry} }}
inline void ReferenceLogged(PPCContext& ctx, uint8_t* base, ::banjo::hot::Logged& s) {{ o_{root}(ctx, base, s); }}
inline void NativeCounted(PPCContext& ctx, uint8_t* base) {{
  ::banjo::hot::Counting s{{g_hits}};
  {entry}
}}

}}  // namespace banjo::hot::n_{rid}
'''.split('\n')
    header_lines = {}
    for k, (_, block) in enumerate(block_of_line):
        if block is not None:
            header_lines[len(top) + k + 1] = block
    for k, l in enumerate(bottom):
        if (l.startswith('BANJO_HOT_NATIVE_SPEC inline void Native(') or
                l.startswith('[[gnu::always_inline]] inline void Entry(')):
            for j in range(next(j for j in range(k, len(bottom)) if bottom[j] == '}') - k + 1):
                header_lines[len(top) + len(block_of_line) + k + j + 1] = entry_block[root]
    header = '\n'.join(top + [l for l, _ in block_of_line] + bottom)
    header, merged_pairs, merged_quads = merge_vector_stores(header)
    MERGED[0] += merged_pairs
    MERGED[1] += merged_quads
    if merged_pairs or merged_quads:
        MERGED[2] += 1
    if MERGED_LOADS_ON:
        header, merged_loads, unchecked = merge_vector_loads(header)
        MERGED_LOADS[0] += merged_loads
        MERGED_LOADS[1] += unchecked
        MERGED_LOADS[2] += 1 if merged_loads else 0
    path = os.path.join(out_dir, f'n_{rid}.h')
    os.makedirs(out_dir, exist_ok=True)
    try:
        same = open(path, encoding='utf-8').read() == header
    except OSError:
        same = False
    if not same:
        open(path, 'w', encoding='utf-8', newline='\n').write(header)
    text = json.dumps({'root': root, 'id': rid, 'members': members, 'blocks': blocks, 'entry': entry_block,
               'header': header_lines, 'original': original_lines,
               'insns': {str(b): sorted([f, k] for f, k in v) for b, v in block_insns.items()}})
    with open(os.path.join(out_dir, f'n_{rid}.blocks.json'), 'w', encoding='utf-8') as f:
        f.write(text)
    if not quiet:
        print(f'{root}: {len(funcs[root]["regs"])} registers, closure {len(members)} functions '
              f'({sum(funcs[m]["lines"] for m in members)} lines), calls {stats["calls_closed"]} to copies + '
              f'{stats["calls_open"]} real, {blocks} blocks -> {shown(path)}{"" if not same else " (unchanged)"}')
    if not quiet and hand_members:
        print(f'    hand-written natives in front: {", ".join(hand_members)}; skip {", ".join(sorted(skip, key=order)) or "-"}')
    return {'root': root, 'id': rid, 'members': members, 'left_out': left_out, 'stats': stats}


def key_of(root, opts):
    if opts.get('key'):
        return opts['key']
    return 'banjo_cpu_native_' + (root if root.startswith('sub_') else re.sub(r'^rex_', '', root).lower())[:56]


def write_list(entries, out_dir, bulk=()):
    """banjo_hot_all.h (the copies) and banjo_hot_list.inc (one BANJO_HOT_HOOK line each) for banjo_hot_guest.cpp;
    banjo_hot_bulk_<k>.inc (the bulk list's headers and BANJO_HOT_HOOK_BULK lines) for banjo_hot_shard_<k>.cpp."""
    os.makedirs(out_dir, exist_ok=True)
    inc = ['// GENERATED by tools/localize_native.py from app/src/cpu/hot/localized.txt (do not edit).']
    allh = ['// GENERATED by tools/localize_native.py from app/src/cpu/hot/localized.txt (do not edit).', '#pragma once']
    for slot, (root, opts, what) in enumerate(entries):
        rid = identifier(root)
        allh.append(f'#include "n_{rid}.h"')
        desc = ('Native localized copy of %s: %s' % (root, what)).replace('\\', '/').replace('"', "'")
        inc.append(f'BANJO_HOT_HOOK({root}, {rid}, {key_of(root, opts)}, {"false" if opts.get("off") or opts.get("replaced") else "true"}, '
                   f'{slot}, "{desc}")')
    shards = [[0, []] for _ in range(SHARDS)]
    pinned = []
    if PGO_SHARD > 0 and SHARDS > 1 and os.path.isdir(PGO_DIR):
        try:
            import pgo_activity
            act, _, _ = pgo_activity.activity(PGO_DIR, GEN)
            pinned = [e for e in sorted(bulk, key=lambda e: -act.get(e[0], 0)) if act.get(e[0], 0) > 0][:PGO_SHARD]
        except (OSError, ValueError):
            pinned = []
    pinned_roots = {e[0] for e in pinned}
    rest = sorted((e for e in bulk if e[0] not in pinned_roots),
                  key=lambda e: -os.path.getsize(os.path.join(out_dir, f'n_{identifier(e[0])}.h')))
    if pinned:
        print(f'localize_native: the {len(pinned)} busiest copies of the PGO run in shard 0 (game-code idea 80)')
    for k_order, (root, opts, what) in enumerate(pinned + rest):
        rid = identifier(root)
        shard = shards[0] if k_order < len(pinned) else min(shards, key=lambda s: s[0])
        shard[0] += os.path.getsize(os.path.join(out_dir, f'n_{rid}.h'))
        desc = ('Bulk localized copy of %s: %s' % (root, what)).replace('\\', '/').replace('"', "'")
        shard[1] += [f'#include "n_{rid}.h"',
                     f'BANJO_HOT_HOOK_BULK({root}, {rid}, {key_of(root, opts)}, {"false" if opts.get("off") or opts.get("replaced") else "true"}, '
                     f'{BULK_SLOT}, "{desc}")']
    for k, (size, lines) in enumerate(shards):
        text = '\n'.join([f'// GENERATED by tools/localize_native.py --bulk from app/src/cpu/hot/localized_bulk.txt (do not '
                          f'edit): shard {k} of {SHARDS},', f'// {size // 1024} KB of copies, compiled by '
                          f'app/src/cpu/banjo_hot_shard_{k}.cpp.'] + lines) + '\n'
        path = os.path.join(out_dir, f'banjo_hot_bulk_{k}.inc')
        os.makedirs(out_dir, exist_ok=True)
        try:
            same = open(path, encoding='utf-8').read() == text
        except OSError:
            same = False
        if not same:
            open(path, 'w', encoding='utf-8', newline='\n').write(text)
    missing = [k for k in range(SHARDS)
               if not os.path.isfile(os.path.join(APP, 'src', 'cpu', f'banjo_hot_shard_{k}.cpp'))]
    if missing:
        print(f'localize_native: WARNING: BANJO_HOT_SHARD_COUNT is {SHARDS} but app/src/cpu/banjo_hot_shard_<k>.cpp is '
              f'missing for k = {", ".join(map(str, missing[:12]))}{" ..." if len(missing) > 12 else ""} (CMake stops '
              f'on it): add them (shard 0\'s file with its number)')
    keep = {f'n_{identifier(root)}' for root, _, _ in list(entries) + list(bulk)}
    if os.path.isdir(out_dir):
        for fn in os.listdir(out_dir):
            stem = fn[:-len('.blocks.json')] if fn.endswith('.blocks.json') else fn[:-2] if fn.endswith('.h') else None
            if stem and stem.startswith('n_') and stem not in keep:
                os.remove(os.path.join(out_dir, fn))
    for name, lines in (('banjo_hot_all.h', allh), ('banjo_hot_list.inc', inc)):
        path = os.path.join(out_dir, name)
        text = '\n'.join(lines) + '\n'
        try:
            same = open(path, encoding='utf-8').read() == text
        except OSError:
            same = False
        if not same:
            os.makedirs(out_dir, exist_ok=True)
            open(path, 'w', encoding='utf-8', newline='\n').write(text)


def survey(index, hooks, reach, names):
    for name in names:
        name = name if not re.fullmatch(r'[0-9A-Fa-f]{8}', name) else 'sub_' + name.upper()
        f = index.funcs.get(name)
        if f is None:
            print(f'{name}: not a generated function')
            continue
        why = fits(index, hooks, name)
        members, left_out = closure_of(index, hooks, name, 6000, 1200)
        opens = sorted(left_out.items())
        print(f'{name}: {f["lines"]} lines, {len(f["regs"])} ctx registers ({len(f["written"])} written), '
              f'{len(f["callees"])} direct callees, {f["unknown"]} indirect calls or traps '
              f'({f.get("promoted", 0)} of them promoted sites\' fallbacks)'
              f'{"; CANNOT be a copy: " + why if why else ""}'
              f'{"; replaced by an app hook already?" if hooks.replaced(name) else ""}')
        print(f'    closure: {len(members)} functions, {sum(index.funcs[m]["lines"] for m in members)} lines'
              + (': ' + ', '.join(members[1:]) if len(members) > 1 else ''))
        for k, v in opens:
            print(f'    real call {k}: {v}')


def main():
    global GEN
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('names', nargs='*')
    ap.add_argument('--gen', default=GEN)
    ap.add_argument('--out', default=OUT, help='folder for the headers (default app/generated/hot)')
    ap.add_argument('--list', nargs='?', const=LIST, help='localize every function of the list file')
    ap.add_argument('--bulk', nargs='?', const=BULK, help='with --list: the bulk list too (its hooks in shard files)')
    ap.add_argument('--survey', action='store_true', help='only say what a copy of each name would contain')
    ap.add_argument('--what', default='')
    a = ap.parse_args()
    if os.path.abspath(a.gen) != os.path.abspath(GEN):
        GEN = a.gen
        if '--out' not in sys.argv:
            a.out = os.path.join(a.gen, 'hot')
    entries = list_entries(a.list or LIST)
    index = Index(a.gen)
    hand = hand_entries()
    listed = {e[0] for e in entries}
    bulk_all = list_entries(a.bulk) if a.bulk else []
    bulk = [e for e in bulk_all if e[0] not in listed and e[0] not in hand]
    lost = sorted({e[0] for e in bulk_all if e[0] in hand and e[0] not in listed})
    if lost:
        print(f'localize_native: WARNING: {len(lost)} hand.txt functions are on the bulk list but not in localized.txt: '
              + ', '.join(lost[:12]) + (' ...' if len(lost) > 12 else '') + ' (the bulk list leaves hand.txt functions '
              'out: no copy and no hook of their own, their native only inside their callers\' copies); give each a '
              'localized.txt line')
    hooks = Hooks([e[0] for e in entries if not e[1].get('replaced')] + [e[0] for e in bulk])
    import hook_bypass_check
    defined = {}
    for src in (os.path.join(APP, 'src'), os.path.join(ROOT, 'sdk', 'src')):
        defined.update(hook_bypass_check.hooked(src))
    named = {e[0] for e in bulk if re.fullmatch(r'sub_[0-9A-F]{8}', e[0]) and e[0][4:] in defined}
    if named:
        print(f'localize_native: {len(named)} bulk entries a source defines as a hook left out: '
              + ', '.join(f'{n} ({defined[n[4:]]})' for n in sorted(named)[:12]) + (' ...' if len(named) > 12 else ''))
        bulk = [e for e in bulk if e[0] not in named]
        hooks.natives -= named
    reach = Reach(index, hooks)
    for name in hand:
        if name not in index.funcs:
            sys.exit(f'localize_native: hand.txt: {name} is not a generated function')
    if a.survey:
        survey(index, hooks, reach, a.names)
        return
    if a.list:
        for root, opts, what in entries:
            localize(index, hooks, reach, root, what, opts, a.out, hand=hand)
        made, skipped = [], []
        for root, opts, what in bulk:
            try:
                localize(index, hooks, reach, root, what, opts, a.out, quiet=True, hand=hand)
                made.append((root, opts, what))
            except SystemExit as e:
                skipped.append(f'{root} ({str(e).replace("localize_native: ", "")[:90]})')
        write_list(entries, a.out, made)
        print(f'localize_native: {LIVE_OUT_DROPPED[0]} return write-backs left out by LiveOut (idea 37)')
        print(f'localize_native: {CALL_SKIPPED[1]} register stores left out of {CALL_SKIPPED[0]} real calls (their '
              f'hand-overs) (stage 1, tools/reg_liveness.py; data {"used" if reg_liveness()["sites"] else "NOT available"}); '
              f'{CALL_SKIPPED[3]} scratch vector stores left out of {CALL_SKIPPED[2]} indirect calls (stage 1d); '
              f'{CALL_SKIPPED[5]} left out of {CALL_SKIPPED[4]} member / native calls (game-code idea 106'
              f'{"" if CLOSED_CALL_LIVENESS else ": OFF"})')
        print(f'localize_native: {EXTRA_TARGETS_STATS[0]} calls of second and third promoted targets by their own masks (game-code idea '
              f'252{"" if EXTRA_TARGETS else ": OFF"})')
        print(f'localize_native: {LOOP_STATS[0]} pointer-chase prefetches (idea 52), {LOOP_STATS[1]} counted loops\' '
              f'barriers left out (idea 60), {LOOP_STATS[2]} hand-named prefetches (M-19, prefetch_rules.txt)')
        print(f'localize_native: {CONST_ARG_FORCED[0]} members with a constant argument forced inline (idea 34)')
        print(f'localize_native: {ABI_SKIPPED[1]} non-volatile register reloads left out after {ABI_SKIPPED[0]} real '
              f'calls (#232, ABI trust{"" if ABI_TRUST else ": OFF"})')
        print(f'localize_native: {MEMBER_REFS_STATS[1]} members take their registers by reference, {MEMBER_REFS_STATS[0]} '
              f'calls of them without a hand-over (SSASR_MEMBER_REFS{"" if MEMBER_REFS else ": OFF"})')
        if MEMBER_REFS_WHY:
            print('localize_native: members (each header counted): ' +
                  ', '.join(f'{k} {v}' for k, v in sorted(MEMBER_REFS_WHY.items(), key=lambda t: -t[1])))
        print(f'localize_native: {SHARED_RUN_STATS[0]} member calls continue their caller\'s card run (game-code '
              f'idea 11{"" if SHARED_RUN else ": OFF"})')
        print(f'localize_native: {R1_KEEP_STATS[0]} real calls after which r1 is not loaded back (the callee proven to '
              f'preserve it; game-code idea 81{"" if R1_KEEP else ": OFF"})')
        print(f'localize_native: {OPEN_SYNC_STATS[0]} real calls without a card flush before them (their callee cannot '
              f'synchronise; game-code idea 69{"" if OPEN_CALL_SYNCS else ": OFF"})')
        print(f'localize_native: {ROOT_IN_SYMBOL[0]} copies with their body in the generated function\'s symbol '
              f'(in place; game-code idea 20{"" if ROOT_SPEC else ": OFF"})')
        print(f'localize_native: {MEMBER_LOCALS_STATS[1]} registers made their own locals in {MEMBER_LOCALS_STATS[0]} '
              f'functions instead of temporaries at member calls (game-code idea 58{"" if MEMBER_LOCALS else ": OFF"})')
        print(f'localize_native: {MEMBER_LOCALS_STATS[2]} single member call sites inside loops counted as two '
              f'(game-code idea 137{"" if MEMBER_LOCALS_LOOPS else ": OFF"})')
        opt = os.path.join(a.out, 'banjo_hot_options.h')
        text = ('// GENERATED by tools/localize_native.py: how the copies were written (app/src/cpu/banjo_hot_prelude.h).\n'
                '#pragma once\n' + ('#define REX_CARD_RUNS_GENERATED 1\n' if CARD_RUNS else '')
                + '#define BANJO_HOT_NATIVE_SPEC_HEADERS 1\n'
                + '#define BANJO_HOT_ENTRY_HEADERS 1\n')
        if not os.path.exists(opt) or open(opt, encoding='utf-8').read() != text:
            with open(opt, 'w', encoding='utf-8', newline='\n') as f:
                f.write(text)
        print(f'localize_native: merged vector stores: {MERGED[0]} stvlx/stvrx pairs and {MERGED[1]} stvewx quads in '
              f'{MERGED[2]} copies')
        print('localize_native: merged vector loads (port 438, THEFT4_HOT_MERGED_LOADS): ' +
              (f'{MERGED_LOADS[0]} lvlx/lvrx/vor triples in {MERGED_LOADS[2]} copies ({MERGED_LOADS[1]} with the '
               f'offset register 16 throughout: no run-time offset test)' if MERGED_LOADS_ON else 'off'))
        print(f'localize_native: {len(entries)} copies in {shown(a.out)}'
              + (f'; bulk: {len(made)} copies in {SHARDS} shards' if a.bulk else ''))
        print(f'localize_native: {HOT_MEMBER_STATS[0]} busy callees brought trees over the member cap (game-code idea 98)')
        print('localize_native: direct callees left out of their root\'s closure, by reason: ' +
              '; '.join('%s %d' % (k, v) for k, v in sorted(CLOSURE_WHY.items(), key=lambda kv: -kv[1])[:12]))
        print(f'localize_native: {ACTIVITY_FILL_STATS[0]} functions without PGO activity given the counted run entries '
              f'(game-code idea 117{"" if ACTIVITY_FILL else ": OFF"})')
        print(f'localize_native: {MEMBER_SITE_STATS[1]} write-back registers left out of {MEMBER_SITE_STATS[0]} member '
              f'copies by their call sites in the closure (game-code idea 119{"" if MEMBER_SITE_KEEP else ": OFF"})')
        print(f'localize_native: {HOT_CLOSURE_STATS[0]} busy callees taken past a full closure budget '
              f'(game-code idea 142{": OFF" if HOT_CLOSURE_FACTOR <= 1 else ""})')
        print(f'localize_native: {CALL_BACK_STATS[0]} callees that call their root back joined its closure '
              f'(game-code idea 136{": OFF" if not CALL_BACK else ""})')
        print(f'localize_native: {MMIO_STATS[0]} MMIO accesses in the copies, the guard stopping in front '
              f'(game-code idea 135{": OFF" if not MMIO_COPIES else ""})')
        print(f'localize_native: {HOT_INLINE_STATS[0]} busy members inlined at {HOT_INLINE_STATS[1]} call sites '
              f'(game-code idea 127{": OFF" if not HOT_INLINE else ""})')
        print(f'localize_native: {INLINED_CAP_STATS[0]} headers over {INLINED_CAP} inlined lines kept '
              f'{INLINED_CAP_STATS[1]} members out of line (their largest function {INLINED_CAP_STATS[2]} -> '
              f'{INLINED_CAP_STATS[3]} lines in all; the batch 1 fix{": OFF" if INLINED_CAP <= 0 else ""})')
        print(f'localize_native: {MEMBER_ENTRY_STATS[1]} references clean on entry in {MEMBER_ENTRY_STATS[0]} members, '
              f'{MEMBER_ENTRY_STATS[2]} hand-over stores left out of their real calls (game-code idea 125'
              f'{": OFF" if not MEMBER_ENTRY_DIRTY else ""})')
        print(f'localize_native: {MEMBER_RUN_FLUSH_STATS[0]} calls of members sharing the card run without a flush in front '
              f'(game-code idea 123{": OFF" if MEMBER_RUN_FLUSH else ""})')
        print(f'localize_native: {CALL_JOIN_STATS[1]} hand-over stores moved onto the edges of {CALL_JOIN_STATS[0]} joins '
              f'before a call (game-code idea 120{"" if CALL_JOINS else ": OFF"})')
        print(f'localize_native: {SHARED_RETURN_STATS[0]} shared exits write back per edge, {SHARED_RETURN_STATS[1]} edges '
              f'with their own write-backs (game-code idea 118{"" if SHARED_RETURNS else ": OFF"})')
        print(f'localize_native: {COLD_STATS[1]} registers left in ctx in {COLD_STATS[0]} functions, named only by guest '
              f'instructions the counted run did not execute (game-code idea 113'
              f'{"" if COLD_REGS and hot_insns() else ": OFF" if not COLD_REGS else ": no out/hot_insns.json"})')
        try:
            json.dump(CLOSURE_LEFT, open(os.path.join(ROOT, 'out', 'closure_left.json'), 'w'))
        except OSError:
            pass
        print(f'localize_native: {MEMBER_TEMPS_STATS[1]} of {MEMBER_TEMPS_STATS[2]} by-reference member temporaries at '
              f'{MEMBER_TEMPS_STATS[0]} calls neither loaded nor stored back (game-code idea 104'
              f'{"" if MEMBER_TEMPS_LIVE else ": OFF"})')
        print(f'localize_native: {MEMBER_TEMPS_STATS[3]} changed temporaries not stored back, dead after the call '
              f'(game-code idea 138{"" if TEMP_DEAD_STORE else ": OFF"})')
        print(f'localize_native: {R1_RET_STATS[0]} tail calls\' returns got r1 written back (port 739'
              f'{"" if R1_RET else ": OFF"})')
        print(f'localize_native: {TAIL_REFS_STATS[0]} returns on a call\'s line write back what its by-reference '
              f'member changed (2026-12-09 guard fix{"" if TAIL_REFS else ": OFF"})')
        if skipped:
            print(f'localize_native: bulk: {len(skipped)} left out:\n    ' + '\n    '.join(skipped))
        return
    if not a.names:
        ap.error('names, --list or --survey')
    for name in a.names:
        name = name if not re.fullmatch(r'[0-9A-Fa-f]{8}', name) else 'sub_' + name.upper()
        hooks.natives.add(name)
        localize(index, hooks, reach, name, a.what, {}, a.out, hand=hand)


if __name__ == '__main__':
    main()
