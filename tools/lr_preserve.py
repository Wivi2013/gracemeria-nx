#!/usr/bin/env python3
"""cpu_aggressive: proof that the epilogue's `mtlr` (REX_LR_WRITE, tools/frame_traffic.py's mark) writes back the value
ctx.lr already holds, in Banjo's executable, so it can compile to nothing WITHOUT changing any guest-visible state.

Since elide_lr_stores, no call sets ctx.lr; a C++ call returns by itself. So ctx.lr only changes where the code says
so: REX_LR_WRITE in epilogues, the generator's plain `ctx.lr = ...` (functions where the link register is data:
`bl` to a local label, `mtlr rX` of a computed value), host code. A standard function saves ctx.lr (REX_LR_READ +
REX_DEAD_LR_SAVE at entry r1 - 8), and its epilogue reloads that slot and writes it back. If every callee returns
with ctx.lr as it found it, ctx.lr at the epilogue still equals the value saved at entry, and the write-back stores
the same value: removing it changes nothing (the slot is still written at entry; only the dead reload and the
store to ctx go away).

Per function, a forward data flow over parse_function's graph on the statements, with symbolic values:
  lr      ctx.lr is still the entry value (E) or not (T);
  regs    registers holding a copy of E (REX_LR_READ, plain `rX.u64 = ctx.lr`, a reload of an intact slot);
  slot    the word at entry r1 - 8 holds E's low half (written by the entry save; any other store at r1-relative
          entry offset -8 makes it T); r1 followed as in r1_preserve.py (d = r1 - entry r1);
  a call  of a function proven to preserve ctx.lr keeps lr; anything else (indirect, hooked, import, unproven):
          T, unless --assume-indirect (then the PC check REX_LR_WRITE_CHECK verifies it at run time).
A REX_LR_WRITE(reg) site is PROVEN when reg holds E and lr is E. A function PRESERVES ctx.lr when lr is E at every
exit (greatest fixed point over the call graph). Upper half: the save keeps the low 32 bits and the reload
zero-extends, so "the same value" also needs ctx.lr < 2^32 at function entry: every writer of ctx.lr writes a 32-bit
value except a plain `ctx.lr = rX.u64` of a sign-extended register; those functions are listed (the PC check
compares all 64 bits).

  python lr_preserve.py --gen <tree> --out <dir> [--assume-indirect]
Writes <dir>/lr_preserve.json: {"preserving": [...], "proven_sites": {function: [statement line indices]},
"unproven_sites": {...}, "plain_writers": [...]}.
"""
import argparse
import collections
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import leaf_dead_stores as lds
import dead_ctx_defs as dcd

DFORM = re.compile(r'^(-?\d+)\((r\d+)\)$')
ASSIGN = re.compile(r'^(?:REX_DEAD_DEF\()?((?:ctx\.)?[rf]\d+)\.(?:u64|s64|u32|s32|u8|u16|s8|s16|f64)\s*=')
NORETURN = {'82BB59B0', '822B27A0', '822B8648', '82BAEAB8', '82BB1130', '82BB4AE0', '82BB4D00', '82BB9B78', '82BCDC10'}


def instructions(lines):
    return [(m.group(1), m.group(2).strip()) for m in (lds.COMMENT.match(l) for l in lines if l.startswith('\t// ')) if m]


DISCARD, READ, SAVE, WRITE, LOAD, SET, OTHER, ADD, COPY = range(9)
LR_READ = re.compile(r'^REX_LR_READ\(((?:ctx\.)?r\d+)\);')
LR_SAVE = re.compile(r'^REX_DEAD_LR_SAVE\(REX_STORE_D_U32\(ctx\.r1\.u32, -8, ((?:ctx\.)?r\d+)\.u32\)\);')
LR_WRITE = re.compile(r'^REX_LR_WRITE\(((?:ctx\.)?r\d+)\);')
LR_LOAD = re.compile(r'^((?:ctx\.)?r\d+)\.u64 = REX_LOAD_D_U32\(ctx\.r1\.u32, -8\);')
LR_COPY = re.compile(r'^((?:ctx\.)?r\d+)\.u64 = ctx\.lr;')
LR_SET = re.compile(r'^ctx\.lr = ((?:ctx\.)?r\d+)\.u64;')
STEPS = {}


def statement_acts(t, line):
    """What one statement does to the link register and to the registers holding it: (kind, register, line)."""
    if 'LR_' in t:
        for pattern, kind in ((LR_READ, READ), (LR_SAVE, SAVE), (LR_WRITE, WRITE)):
            m = pattern.match(t)
            if m:
                return ((kind, m.group(1), line),)
    if 'ctx.r1.u32, -8);' in t:
        m = LR_LOAD.match(t)
        if m:
            return ((LOAD, m.group(1), line),)
    acts = ()
    if 'ctx.lr' in t:
        m = LR_COPY.match(t)
        if m:
            return ((READ, m.group(1), line),)
        if t.startswith('ctx.lr = '):
            m = LR_SET.match(t)
            return ((SET, m.group(1) if m else None, line),)
        acts = ((OTHER, None, line),)
    m = ASSIGN.match(t)
    return acts + ((DISCARD, m.group(1), line),) if m else acts


def compile_step(node, instruction, chunk):
    """An instruction's effects that do not depend on the state, for flow()."""
    mn, ops = instruction
    b = mn.rstrip('.')
    o = [x.strip() for x in ops.split(',')] if ops else []
    acts = tuple(a for k, t in chunk for a in statement_acts(t, k))
    slot_store = None
    if b.startswith('st') and len(o) > 1 and b not in ('stwu', 'stdu'):
        mm = DFORM.match(o[1])
        if mm and mm.group(2) == 'r1' and not any('REX_DEAD_LR_SAVE' in t for _, t in chunk):
            slot_store = (int(mm.group(1)), 8 if b.startswith(('std', 'stfd')) else 4)
    delta = None
    if b in ('stwu', 'stdu') and o and o[0] == 'r1':
        mm = DFORM.match(o[1])
        delta = (ADD, None, int(mm.group(1)) if mm and mm.group(2) == 'r1' else None)
    elif b == 'addi' and len(o) == 3 and o[0] == 'r1' and o[1] == 'r1':
        delta = (ADD, None, int(o[2]))
    elif b == 'addi' and len(o) == 3 and o[0] == 'r1':
        delta = (COPY, o[1], int(o[2]))
    elif b == 'mr' and len(o) == 2 and o[0] == 'r1':
        delta = (COPY, o[1], 0)
    elif node.defn & lds.R(1):
        delta = (ADD, None, None)
    newfp = None
    if b == 'addi' and len(o) == 3 and o[0] != 'r1' and o[1] == 'r1':
        newfp = (o[0], int(o[2]))
    elif b == 'mr' and len(o) == 2 and o[0] != 'r1' and o[1] == 'r1':
        newfp = (o[0], 0)
    text = ' '.join(t for _, t in chunk)
    indirect = 'REX_CALL_INDIRECT' in text or 'REX_PROMOTED' in text
    called = bool(node.call) or indirect or (node.use == lds.ALL and b.startswith('b'))
    noreturn = bool(node.call) and '%08X' % node.call[0] in NORETURN
    return acts, slot_store, delta, bool(node.defn & 0xFFFFFFFF), newfp, called, noreturn, indirect


def flow(nodes, ins, chunks, pres, assume):
    """(preserves, proven sites, unproven sites)"""
    n = len(nodes)
    if n == 0 or len(ins) != n:
        return n == 0, [], []
    E, T = 'E', 'T'
    steps = STEPS.setdefault(id(nodes), [None] * n)
    state = [None] * n
    state[0] = (0, E, T, frozenset(), frozenset())
    work = [0]
    proven, unproven = set(), set()
    exits_ok = True
    seen = 0
    while work:
        seen += 1
        if seen > 400000:
            return False, [], []
        i = work.pop()
        d, lr, slot, regs, fps = state[i]
        regs = set(regs)
        fps = dict(fps)
        node = nodes[i]
        step = steps[i]
        if step is None:
            step = steps[i] = compile_step(node, ins[i], chunks[i][1])
        acts, slot_store, delta, dies, newfp, called, noreturn, indirect = step
        for kind, reg, line in acts:
            if kind == DISCARD:
                regs.discard(reg)
            elif kind == READ:
                (regs.add if lr == E else regs.discard)(reg)
            elif kind == SAVE:
                slot = E if (reg in regs and d == 0) else T
            elif kind == WRITE:
                ok = reg in regs and lr == E
                (proven if ok else unproven).add(line)
                lr = E if reg in regs else T
            elif kind == LOAD:
                (regs.add if (slot == E and d == 0) else regs.discard)(reg)
            elif kind == SET:
                lr = E if (reg is not None and reg in regs) else T
            else:
                lr = T
        if slot_store and d is not None:
            e = d + slot_store[0]
            if e < -4 and e + slot_store[1] > -8:
                slot = T
        if delta is not None:
            kind, reg, value = delta
            if kind == ADD:
                d = d + value if (value is not None and d is not None) else None
            elif reg in fps:
                d = fps[reg] + value
            elif node.defn & lds.R(1):
                d = None
        new_value = d + newfp[1] if newfp and d is not None else None
        if fps and dies:
            for r in list(fps):
                if node.defn & lds.R(int(r[1:])):
                    del fps[r]
        if new_value is not None:
            fps[newfp[0]] = new_value
        if called:
            if node.call and node.call[1]:
                if noreturn:
                    continue
                if not pres(node.call[0]):
                    lr = T
            elif not assume:
                lr = T
            for t, kn in getattr(node, 'extra', ()):
                if (kn and not pres(t)) or (not kn and not assume):
                    lr = T
            if not assume and indirect:
                lr = T
        if node.exit and lr != E:
            exits_ok = False
        st = (d, lr, slot, frozenset(regs), frozenset(fps.items()))
        for s in node.succ:
            old = state[s]
            if old is None:
                new = st
            else:
                new = (old[0] if old[0] == st[0] else None, E if (old[1] == E and st[1] == E) else T,
                       E if (old[2] == E and st[2] == E) else T, old[3] & st[3], old[4] & st[4])
            if new != old:
                state[s] = new
                work.append(s)
    return exits_ok, sorted(proven - unproven), sorted(unproven)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--assume-indirect', action='store_true')
    ap.add_argument('--rewrite', action='store_true', help='write REX_LR_WRITE_SAME at the proven sites of --gen')
    ap.add_argument('--restore', action='store_true', help='REX_LR_WRITE_SAME back to REX_LR_WRITE (then stop)')
    ap.add_argument('--only-file', help='JSON list: rewrite only these functions (the per-function choice)')
    ap.add_argument('--validate-indirect', metavar='IMAGE')
    a = ap.parse_args()
    if a.restore:
        n = 0
        for f in os.listdir(a.gen):
            if re.match(r'\w+_recomp\.\d+\.cpp$', f):
                p = os.path.join(a.gen, f)
                t = open(p, encoding='utf-8').read()
                if 'REX_LR_WRITE_SAME(' in t:
                    open(p, 'w', encoding='utf-8', newline='\n').write(t.replace('REX_LR_WRITE_SAME(', 'REX_LR_WRITE('))
                    n += 1
        print('lr_preserve: restored %d files' % n)
        return
    os.makedirs(a.out, exist_ok=True)
    lds.load_mid_asm_hooks(a.gen)
    named = dcd.named_functions(a.gen)
    hooked = dcd.hooked_names(set(named))
    bodies = dcd.all_functions(a.gen, named)
    names = {v: k for k, v in named.items()}
    parsed = {}
    plain = []
    for addr, (path, lines) in bodies.items():
        nodes = lds.parse_function(lines)
        chunks = dcd.chunks_of(lines)
        dcd.fix_named_calls(nodes, chunks, named, hooked)
        parsed[addr] = (nodes, instructions(lines), chunks)
        if any(l.startswith('\tctx.lr = ') and re.match(r'^\tctx\.lr = (?:ctx\.)?r\d+\.u64;', l) for l in lines):
            plain.append(names.get(addr, 'sub_%08X' % addr))
    callers = collections.defaultdict(set)
    for addr, (nodes, _, _) in parsed.items():
        for nd in nodes:
            if nd.call:
                callers[nd.call[0]].add(addr)
            for t, _ in getattr(nd, 'extra', ()):
                callers[t].add(addr)

    def fixpoint(assume):
        pres = set(parsed)
        work = set(parsed)
        while work:
            addr = work.pop()
            if addr not in pres:
                continue
            ok, _, _ = flow(*parsed[addr], lambda x: x in pres, assume)
            if not ok:
                pres.discard(addr)
                work |= callers[addr]
        return pres

    pres = fixpoint(a.assume_indirect)
    if a.assume_indirect and a.validate_indirect:
        taken = lds.address_taken(a.gen, a.validate_indirect, set(bodies), bodies)
        hooked_bodies = set()
        for nodes, _, _ in parsed.values():
            for nd in nodes:
                for t, kn in ((nd.call,) if nd.call else ()) + tuple(getattr(nd, 'extra', ())):
                    if not kn and t in parsed:
                        hooked_bodies.add(t)
        need = (set(taken) | hooked_bodies) & set(parsed)
        bad = sorted(need - pres)
        if bad:
            print('lr_preserve: %d functions reached through a pointer or a hook do not preserve ctx.lr (%s%s): the '
                  'proof without the assumption (game-code idea 93)' % (
                      len(bad), ', '.join(names.get(x, 'sub_%08X' % x) for x in bad[:6]), ' ...' if len(bad) > 6 else ''))
            a.assume_indirect = False
            pres = fixpoint(False)
        else:
            print('lr_preserve: all %d functions reached through a pointer or a hook preserve ctx.lr: the assumption '
                  'holds (game-code idea 93)' % len(need))
    proven, unproven = {}, {}
    np = nu = 0
    for addr in parsed:
        _, p, u = flow(*parsed[addr], lambda x: x in pres, a.assume_indirect)
        nm = names.get(addr, 'sub_%08X' % addr)
        if p:
            proven[nm] = p
            np += len(p)
        if u:
            unproven[nm] = u
            nu += len(u)
    json.dump({'preserving': sorted(names.get(x, 'sub_%08X' % x) for x in pres), 'proven_sites': proven,
               'unproven_sites': unproven, 'plain_writers': plain}, open(os.path.join(a.out, 'lr_preserve.json'), 'w'))
    print('lr_preserve: %d functions, %d preserve ctx.lr; REX_LR_WRITE sites proven %d, not %d; %d functions with a '
          'plain ctx.lr = register write' % (len(parsed), len(pres), np, nu, len(plain)))
    if a.rewrite:
        if a.only_file:
            keep = set(json.load(open(a.only_file)))
            proven = {k: v for k, v in proven.items() if k in keep}
        rewrite(a.gen, bodies, names, proven)


MARK = '// cpu_aggressive: link-register write-backs proven to store the value ctx.lr holds (lr_preserve.py)'
MACROS = MARK + '''
#ifndef REX_LR_WRITE_SAME
#if defined(REX_LR_WRITE_SAME_OFF)
#define REX_LR_WRITE_SAME(reg) REX_LR_WRITE(reg)
#elif defined(REX_LR_WRITE_SAME_CHECK)
extern "C" void RexLrWriteMismatch(unsigned long long held, unsigned long long written) noexcept;
extern "C" volatile unsigned long long g_rex_lr_write_checked;
#define REX_LR_WRITE_SAME(reg)                                              \\
  do {                                                                      \\
    g_rex_lr_write_checked = g_rex_lr_write_checked + 1;                    \\
    if (ctx.lr != (reg).u64) [[unlikely]] RexLrWriteMismatch(ctx.lr, (reg).u64); \\
    REX_LR_WRITE(reg);                                                      \\
  } while (0)
#else
#define REX_LR_WRITE_SAME(reg) ((void)0)
#endif
#endif
'''


def rewrite(gen, bodies, names, proven):
    """REX_LR_WRITE(reg) -> REX_LR_WRITE_SAME(reg) at the proven sites; the macros into the pch."""
    by_file = collections.defaultdict(list)
    for addr, (path, lines) in bodies.items():
        nm = names.get(addr, 'sub_%08X' % addr)
        if nm in proven:
            by_file[path].append((nm, set(proven[nm])))
    done = 0
    for path, items in by_file.items():
        text = open(path, encoding='utf-8').read().split('\n')
        want = dict(items)
        i = 0
        changed = False
        while i < len(text):
            m = re.match(r'^DEFINE_REX_FUNC\((?:__imp__)?(\w+)\) \{$', text[i])
            if not m or m.group(1) not in want:
                i += 1
                continue
            sites = want[m.group(1)]
            for k in sites:
                j = i + 1 + k
                if re.match(r'^\tREX_LR_WRITE\(((?:ctx\.)?r\d+)\);$', text[j]):
                    text[j] = text[j].replace('REX_LR_WRITE(', 'REX_LR_WRITE_SAME(')
                    done += 1
                    changed = True
            i += 1
        if changed:
            open(path, 'w', encoding='utf-8', newline='\n').write('\n'.join(text))
    pch = [f for f in os.listdir(gen) if f.endswith('_pch.h')][0]
    p = os.path.join(gen, pch)
    t = open(p, encoding='utf-8').read()
    if MARK not in t:
        anchor = '// rexglue ports: registers as locals for the length of a call-free loop (tools/loop_locals.py)'
        k = t.index(anchor)
        open(p, 'w', encoding='utf-8', newline='\n').write(t[:k] + MACROS + t[k:])
    print('lr_preserve: %d REX_LR_WRITE sites rewritten as REX_LR_WRITE_SAME' % done)


if __name__ == '__main__':
    main()
