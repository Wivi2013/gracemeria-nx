#!/usr/bin/env python3
"""banjo-nx (deko3d renderer, docs/deko3d-renderer.md section 5): the DKSH cache, compiled on the PC.

    python tools/deko3d_variant_cache.py [--list pipeline_list.bin] [--variants deko3d_variants.txt]
        [--glsl out/deko3d_shaders/glsl] [--out deko3d_shaders.bin] [--merge existing.bin] [--jobs 12]

The variants come from Renut's pipeline lists (renut_pipeline_list, render/pipeline.cpp: every pipeline a draw needed,
the key with its shaders' hashes) or from banjo_deko3d_variant_log ("vs <HASH> ps <HASH> id=value ...", one line a
graphics pipeline). A list key's constants are what Build() gives it: 1000 + N for each bool of bool_mask (its value
from bool_values), 900 = blend_skip, 901 = output_trim and 903 = alpha_func when not 0; a specialised key adds its
generic one (no bools, no alpha function),
which draws while the specialised pipeline is built. For each stage the text is what plume_deko3d's loadVariant compiles: the shader's GLSL with
"#define SPIRV_CROSS_CONSTANT_ID_<id> <value>u" after its first line for each constant the GLSL has whose value differs
from its default (ids ascending); the key is FNV-1a 64 of that text. Each unique text is compiled by uam (the PC build
of thirdparty/uam, the same patches as the console's) and written in the cache's format (banjo_renut_deko3d.cpp):
"BDKC", version 1, the 16-byte compiler tag, then records (u64 key, u32 size, DKSH). The console reads it next to the
NRO and adds what it compiles itself. Game data: the build tree and the SD card only.
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NO_HALVES = True
BATCH_OFF = False
UAM = os.path.join(ROOT, 'out', 'deko3d_tools', 'uam-build', 'uam' + ('.exe' if os.name == 'nt' else ''))
TAG = b'uam110-sw8-bnx7\0'
DEFINE_RE = re.compile(r'#define SPIRV_CROSS_CONSTANT_ID_(\d+) (\S+)')


def _fnv_lib():
    """ssasr-nx (2026-11-30): out/fnv1a64.dll (tools/fnv1a64.c, built here with clang when it is not there) does the
    same hash 80 times faster; without it, the loop below."""
    import ctypes
    dll = os.path.join(ROOT, 'out', 'fnv1a64.dll')
    if not os.path.isfile(dll):
        clang = 'C:/devkitPro/msys2/clang64/bin/clang.exe'
        if os.path.isfile(clang):
            import subprocess
            subprocess.run([clang, '-O2', '-shared', os.path.join(ROOT, 'tools', 'fnv1a64.c'), '-o', dll],
                           capture_output=True)
    if not os.path.isfile(dll):
        return None
    try:
        lib = ctypes.CDLL(dll)
    except OSError:
        return None
    lib.fnv1a64.restype = ctypes.c_uint64
    lib.fnv1a64.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    return lib


_FNV = None


def fnv1a64(data):
    global _FNV
    if _FNV is None:
        _FNV = _fnv_lib() or False
    if _FNV:
        return _FNV.fnv1a64(bytes(data), len(data))
    h = 0xcbf29ce484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def c_strtoul(text):
    """strtoul(text, nullptr, 0) as plume_deko3d's parseSpecDefaults reads a default ("0u", "2u")."""
    m = re.match(r'\s*(0[xX][0-9a-fA-F]+|0[0-7]*|[1-9][0-9]*)', text)
    if not m:
        return 0
    return int(m.group(1), 0) & 0xFFFFFFFF


def spec_defaults(glsl):
    return sorted({int(m.group(1)): c_strtoul(m.group(2)) for m in DEFINE_RE.finditer(glsl)}.items())


def variant_defines(defaults, spec):
    defines = ''
    for cid, default in defaults:
        if cid in spec and spec[cid] != default:
            defines += f'#define SPIRV_CROSS_CONSTANT_ID_{cid} {spec[cid]}u\n'
    return defines


def variant_text(glsl, defines):
    if not defines:
        return glsl
    nl = glsl.find('\n')
    if nl < 0:
        return glsl
    return glsl[:nl + 1] + defines + glsl[nl + 1:]


import threading

THREAD_DIRS = {}
THREAD_LOCK = threading.Lock()

def get_thread_dir():
    tid = threading.get_ident()
    with THREAD_LOCK:
        if tid not in THREAD_DIRS:
            base = os.environ.get('TEMP') or tempfile.gettempdir()
            td = os.path.join(base, f'uam_worker_{os.getpid()}_{tid}')
            os.makedirs(td, exist_ok=True)
            THREAD_DIRS[tid] = td
        return THREAD_DIRS[tid]


def compile_one(item):
    key, stage, text = item
    if callable(text):
        text = text()
    tmp = get_thread_dir()
    src = os.path.join(tmp, 'v.glsl')
    out = os.path.join(tmp, 'v.dksh')
    try:
        if os.path.isfile(out):
            os.remove(out)
    except OSError:
        pass
    with open(src, 'wb') as f:
        f.write(text)
    r = subprocess.run([UAM, '-s', stage, '-o', out, src], capture_output=True, text=True)
    if r.returncode != 0 or not os.path.isfile(out):
        return key, None, (r.stdout + r.stderr).strip()[:300]
    return key, open(out, 'rb').read(), ''


def read_cache(path):
    entries = {}
    if not path or not os.path.isfile(path):
        return entries
    data = open(path, 'rb').read()
    version = struct.unpack_from('<I', data, 4)[0] if len(data) >= 24 else 0
    if data[:4] != b'BDKC' or data[8:24] != TAG or version not in (1, 2):
        print(f'deko3d_variant_cache: {path} is another compiler\'s cache: not merged')
        return entries
    at, zdict = 24, None
    if version == 2:
        dsz = struct.unpack_from('<I', data, 24)[0]
        zdict = zstd_dict(data[28:28 + dsz])
        at = 28 + dsz
    while at + 16 <= len(data):
        key, size = struct.unpack_from('<QI', data, at)
        body = data[at + 12:at + 12 + size]
        if at + 12 + size > len(data) or not ((body[:4] == b'DKSH' and size >= 64) or
                                               (body[:4] == ZSTD_MAGIC and size >= 16 and zdict is not None)):
            print(f'deko3d_variant_cache: {path}: {len(data) - at} bytes after the last whole record left out')
            break
        entries[key] = body if body[:4] == b'DKSH' else zstd_unpack(body, zdict)
        at += 12 + size
    return entries


ZSTD_MAGIC = bytes.fromhex('28b52ffd')


def zstd_dict(content):
    from compression import zstd
    return zstd.ZstdDict(bytes(content))


def zstd_unpack(frame, zdict):
    from compression import zstd
    return zstd.decompress(frame, zstd_dict=zdict)


def write_cache(path, entries, dict_bytes=None, level=19, jobs=8):
    """The cache file (LoadCache's form): version 1 (raw records), or with dict_bytes version 2: the dictionary after
    the head, each record one zstd frame made against it at `level` (raw where the frame would not be smaller)."""
    keys = sorted(entries)
    if dict_bytes is None:
        out = bytearray(b'BDKC' + struct.pack('<I', 1) + TAG)
        for key in keys:
            out += struct.pack('<QI', key, len(entries[key])) + entries[key]
    else:
        from compression import zstd
        zdict = zstd.ZstdDict(bytes(dict_bytes))

        def pack(key):
            frame = zstd.compress(entries[key], level=level, zstd_dict=zdict)
            return frame if len(frame) < len(entries[key]) else entries[key]
        with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
            bodies = list(ex.map(pack, keys))
        out = bytearray(b'BDKC' + struct.pack('<I', 2) + TAG + struct.pack('<I', len(dict_bytes)) + bytes(dict_bytes))
        for key, body in zip(keys, bodies):
            out += struct.pack('<QI', key, len(body)) + body
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    open(path + '.tmp', 'wb').write(out)
    os.replace(path + '.tmp', path)
    return len(out)


LIST_KEY_SIZES = {3: 184, 4: 192, 5: 216, 6: 264, 7: 296, 9: 472}
LIST_V8_SIZES = (320, 472)
OFF_V8_FETCH_TYPES_HI = 296
OFF_SASRT_WORDS = 212
OFF_BOUND_WORDS = OFF_SASRT_WORDS + 36 * 4
OFF_TYPES_HI = OFF_BOUND_WORDS + 16 * 4
LIST_KEY_SIZE = 184
OFF_BOOL_MASK, OFF_BOOL_VALUES, OFF_BLEND_SKIP, OFF_OUTPUT_TRIM, OFF_ALPHA_FUNC = 108, 140, 172, 176, 180
OFF_FETCH_TYPES, OFF_TESS_KIND, OFF_FETCH_PAD = 188, 204, 208
OFF_PER_INSTANCE, OFF_RECT_LIST, OFF_POINT_SPRITE = 96, 100, 104
OFF_DEPTH_CONTROL = 76
OFF_STENCIL_REF_MASK = 80
FLAG_TESS, FLAG_GS, FLAG_DEPTH_WRITES = -1, -2, -3


def depth_writes(dc, stencil_ref_mask=None):
    """render/pipeline.cpp's rule for constant 909 (2026-10-20): the draw writes depth (bit 2), or its stencil test
    can write (bit 0, a write mask, an op of either face not KEEP: bits 11-19, and 23-31 with bit 7). Without the
    mask (a variants-log line) a test with any op not KEEP counts as writing."""
    if dc & 4:
        return 1
    if not dc & 1:
        return 0
    ops = ((dc >> 11) & 0x1FF) != 0 or (dc & 0x80 and ((dc >> 23) & 0x1FF) != 0)
    if stencil_ref_mask is not None and not (stencil_ref_mask >> 16) & 0xFF:
        return 0
    return 1 if ops else 0

LOC_IN_RE = re.compile(r'^layout\(location = (\d+)\) (?:(?:centroid|sample|noperspective|flat) )?in ', re.M)
LOC_OUT_RE = re.compile(r'^layout\(location = (\d+)\) (?:(?:centroid|sample|noperspective|flat) )?out ', re.M)


_MASKS = {}


def location_mask(text, regex):
    key = (id(text), regex.pattern)
    hit = _MASKS.get(key)
    if hit is not None and hit[0] is text:
        return hit[1]
    mask = 0
    for m in regex.finditer(text):
        if int(m.group(1)) < 32:
            mask |= 1 << int(m.group(1))
    _MASKS[key] = (text, mask)
    return mask


_VSZERO = {}


def vs_zero_mask(text):
    hit = _VSZERO.get(id(text))
    if hit is not None and hit[0] is text:
        return hit[1]
    m = re.search(r'^// banjo-vszero=0x([0-9a-f]+)$', text, re.M)
    v = int(m.group(1), 16) if m else 0
    _VSZERO[id(text)] = (text, v)
    return v


def stage_spec(prefix, spec, vs_text, ps_text, ps_present=True):
    """The constants one stage of a list pipeline gets, as render/pipeline.cpp and plume_deko3d give them (2026-10-18,
    docs/deko3d-shader-optimisations.md): 904 = 1 unless the pipeline is a tessellated draw's (banjo_deko3d_tess_spec);
    the vertex shader's 905, the locations its pixel shader reads of the ones it writes, when that is not all of them
    (none without a pixel shader; left out with a geometry shader, which reads them all)."""
    out = {k: v for k, v in spec.items() if k >= 0}
    if not spec.get(FLAG_TESS, 0):
        out[904] = 1
    if (prefix == 'vs' and not spec.get(FLAG_GS, 0) and vs_text is not None and
            'SPIRV_CROSS_CONSTANT_ID_905' in vs_text and (ps_text is not None or not ps_present)):
        outs = location_mask(vs_text, LOC_OUT_RE)
        mask = (location_mask(ps_text, LOC_IN_RE) if ps_text is not None else 0) & outs
        if mask != outs:
            out[905] = mask
    if (prefix == 'ps' and ps_text is not None and 'SPIRV_CROSS_CONSTANT_ID_909' in ps_text and
            FLAG_DEPTH_WRITES in spec and not spec[FLAG_DEPTH_WRITES]):
        out[909] = 1
    if (prefix == 'ps' and not spec.get(FLAG_GS, 0) and vs_text is not None and ps_text is not None and
            'SPIRV_CROSS_CONSTANT_ID_906' in ps_text):
        zero = vs_zero_mask(vs_text) & location_mask(ps_text, LOC_IN_RE)
        if zero:
            out[906] = zero
    if (vs_text is not None and ps_text is not None and not spec.get(FLAG_GS, 0) and
            'SPIRV_CROSS_CONSTANT_ID_914' in vs_text):
        out[914] = 1
    return out


def generic_drops(cid):
    """port 253 (rr6-nx, 2026-11-22): the constants plume_deko3d's genericDrops leaves out of a stage's generic
    variant (the bools, 900, 901, 903-906, 909, 920-923, 929): keep the two lists the same."""
    return 1000 <= cid <= 1255 or cid in (900, 901, 903, 904, 905, 906, 909, 929) or 920 <= cid <= 923


ALPHA_GUESS = (8, 7, 5)


GPR_CAP_PS = {'364C9BF8579CE602', 'F646B7A8A3A7218B', '92D1F7E40EBB8E86', '9041AFF62011FC58'}


def round_vs_specs(prefix, specs):
    """banjo-nx (2026-11-20, --round-guess): a vertex shader's variant from a list record made before the GPU rounds as
    the draws key it now: the memory fetches' byte-order words 937 / 939 (render/draw.cpp SasrtSpecWordsOf) at the two
    values N&B's console and Ryujinx runs asked for (0x200000 / 0x800 for its vertex buffers, 0x80000000 for both), and
    the vertex epilogue word 932 at 7 beside --sasrt-guess's 5. A shader that declares none of them keeps one variant."""
    for s in specs:
        yield s
        if ROUND_GUESS and prefix == 'vs' and 937 not in s:
            for b937, b939 in ((0x200000, 0x800), (0x80000000, 0x80000000)):
                g = {**s, 937: b937, 939: b939}
                yield g
                if g.get(932) == 5:
                    yield {**g, 932: 7}


def sasrt_guess(hashes, spec):
    """sasrt-nx (2026-11-08, --sasrt-guess): a listed pipeline (from a list made before the third round's key words) as a
    race draw keys it now: the vertex epilogue's word 5 (constant 932: no screen-space draw, no depth remap, both items
    on) and the register cap of the listed pixel shaders (910 = 1). The draws' own words for their 3D fetches, memory
    fetches and exports are not guessed (their values are the draw's)."""
    g = dict(spec)
    if hashes[0] != '0' * 16 and 932 not in g:
        g[932] = 5
    if hashes[1] in GPR_CAP_PS:
        g[910] = 1
    if hashes[0] != '0' * 16 and 944 not in g:
        g[944] = 1
    return g


GENERIC_TARGETS = os.environ.get('DMC_VARIANT_GENERIC_TARGETS', '1') != '0'
GENERIC_KEPT7 = 0xFF010000 if os.environ.get('DMC_VARIANT_GENERIC_CLAMPS', '0') == '1' else 0


def target_bias_927(sw7):
    """render/pipeline.cpp Build()'s constant 927 beside 925 (blur_renut_target_bias_rgb, on): 2 with asura-nx's fixed16
    bit (sasrt_words[7] bit 16), 1 | the wide-alpha targets << 4 (bits 24-27, dmc_renut_target_wide_alpha), else 1."""
    if sw7 & 0x10000:
        return 2
    if sw7 & 0x0F000000:
        return 1 | (((sw7 >> 24) & 0xF) << 4)
    return 1


def generic_of(tail, ps, reserved, no_clip, sw7, kept7=None):
    """The generic pipeline's constants (GetPipelineSlow), from the tail (900, 901 and the flags) and what it keeps."""
    kept = sw7 & (GENERIC_KEPT7 if kept7 is None else kept7)
    g = dict(tail)
    if ps and (reserved >> 4) & 0xF:
        g[924] = (reserved >> 4) & 0xF
    if ps and reserved >> 8:
        g[925] = reserved >> 8
        g[927] = target_bias_927(kept)
    if ps and kept >> 28:
        g[990] = kept >> 28
    if no_clip:
        g[929] = 0
    return g


RAW_FORMATS = {'R32_FLOAT': (1, 1), 'R32G32_FLOAT': (2, 2), 'R32G32B32_FLOAT': (3, 3), 'R32G32B32A32_FLOAT': (4, 4), 'R16G16_FLOAT': (5, 1),
               'R16G16_UNORM': (6, 1), 'R16G16_SNORM': (7, 1), 'R16G16_SSCALED': (8, 1), 'R16G16_USCALED': (9, 1), 'R16G16B16A16_FLOAT': (10, 2),
               'R16G16B16A16_UNORM': (11, 2), 'R16G16B16A16_SNORM': (12, 2), 'R16G16B16A16_SSCALED': (13, 2), 'R16G16B16A16_USCALED': (14, 2),
               'R8G8B8A8_UNORM': (15, 1), 'R8G8B8A8_SNORM': (16, 1), 'R8G8B8A8_SSCALED': (17, 1), 'R8G8B8A8_USCALED': (18, 1), 'B8G8R8A8_UNORM': (19, 1),
               'R10G10B10A2_UNORM_VERTEX': (20, 1), 'R10G10B10A2_SNORM_VERTEX': (21, 1)}
RAW_STREAMS = 16


def render_formats():
    """plume's RenderFormat: number -> name"""
    text = open(os.path.join(ROOT, 'app', 'thirdparty', 'plume', 'plume_render_interface_types.h'), encoding='utf-8').read()
    body = re.search(r'enum class RenderFormat \{(.*?)\};', text, re.S).group(1)
    body = re.sub(r'//[^\n]*', '', body)
    return dict(enumerate(n.strip() for n in body.split(',') if n.strip()))


def raw_constants(locations, strides, elements, names):
    """AddRawVertexInputs: {constant: value}, empty where the elements stay as they are. elements: (location, format, slot, offset)"""
    found, parts = [], [0] * RAW_STREAMS
    for location, fmt, slot, offset in elements:
        if slot >= RAW_STREAMS or location >= 32 or len(found) >= 32 or location not in locations:
            continue
        number, words = RAW_FORMATS.get(names.get(fmt), (0, 0))
        word = offset // 4
        if not number or offset & 3 or (word + words) * 4 > strides[slot] or word + words > 32:
            return {}
        for w in range(word, word + words):
            parts[slot] |= 1 << (w // 4)
        found.append((location, number, slot, word))
    raw, first = 0, []
    for p in parts:
        first.append(raw)
        raw += bin(p).count('1')
    if raw >= len(found) or raw > 8 or len(locations) + raw > 32:
        return {}
    out = {}
    for location, number, slot, word in found:
        attribute = first[slot] + bin(parts[slot] & ((1 << (word // 4)) - 1)).count('1')
        out[1430 + location] = 0x80000000 | number | (attribute * 4 + (word & 3)) << 8
    n = 0
    for slot, p in enumerate(parts):
        for part in range(32):
            if p >> part & 1:
                out[1470 + n] = 0x80000000 | min(4, strides[slot] // 4 - part * 4) << 16 | slot << 8 | part
                n += 1
    return out


def read_raw_inputs(path, glsl_dir):
    """{vertex shader: [its raw constants, one dict a layout]} from a list's records"""
    data = open(path, 'rb').read()
    magic, _, key_size, _ = struct.unpack_from('<4sIII', data, 0)
    if magic != b'RNPL':
        sys.exit(f'deko3d_variant_cache: {path}: not a pipeline list')
    names, out, locations, at = render_formats(), {}, {}, 16
    while at + 4 <= len(data):
        (size,) = struct.unpack_from('<I', data, at)
        at += 4
        end = at + size
        if end > len(data) or size < key_size + RAW_STREAMS * 5 + 4:
            break
        vs = f"{struct.unpack_from('<Q', data, at)[0]:016X}"
        p = at + key_size
        strides = []
        for _ in range(RAW_STREAMS):
            strides.append(struct.unpack_from('<I', data, p + 1)[0] if data[p] else 0)
            p += 5
        (count,) = struct.unpack_from('<I', data, p)
        p += 4
        elements = []
        for _ in range(count):
            p += 1 + data[p] + 4
            location, fmt, slot, offset = struct.unpack_from('<4I', data, p)
            p += 16
            elements.append((location, fmt, slot, offset))
        at = end
        if vs not in locations:
            f = os.path.join(glsl_dir, f'vs_{vs}.glsl')
            text = open(f, encoding='utf-8').read() if os.path.exists(f) else ''
            locations[vs] = {int(n) for n in re.findall(r'const uint g_rv(\d+) = ', text)}
        if locations[vs]:
            raw = raw_constants(locations[vs], strides, elements, names)
            if raw not in out.setdefault(vs, []):
                out[vs].append(raw)
    return out


def read_list(path, blend_skip_on, alpha_guess=ALPHA_GUESS, primary_only=False):
    """blend_skip_on: keep the keys' blend skip (constant 900); off (Renut's renderer since package 30,
    banjo_renut_blend_skip) the pipelines are built without it, whatever the list recorded. alpha_guess: the
    alpha functions (903 values) also made for a pipeline with a pixel shader whose record has none. primary_only
    (ssasr-nx, 2026-12-02, tools/deko3d_variant_predict.py): each record's own pipeline only (what the configuration
    that wrote the list asked for), none of the A/B halves or guesses added after it."""
    data = open(path, 'rb').read()
    magic, version, key_size, streams = struct.unpack_from('<4sIII', data, 0)
    if magic != b'RNPL' or not (LIST_KEY_SIZES.get(version) == key_size or (version == 8 and key_size in LIST_V8_SIZES)):
        sys.exit(f'deko3d_variant_cache: {path}: not a version 3, 4 or 5 pipeline list ({magic}, {version}, {key_size})')
    full = key_size >= 472
    at = 16
    out = []
    while at + 4 <= len(data):
        (size,) = struct.unpack_from('<I', data, at)
        at += 4
        if at + size > len(data) or size < key_size:
            break
        vs, ps = struct.unpack_from('<QQ', data, at)
        mask = struct.unpack_from('<8I', data, at + OFF_BOOL_MASK)
        values = struct.unpack_from('<8I', data, at + OFF_BOOL_VALUES)
        blend_skip, output_trim = struct.unpack_from('<II', data, at + OFF_BLEND_SKIP)
        alpha_func = struct.unpack_from('<I', data, at + OFF_ALPHA_FUNC)[0] if version >= 4 else 0
        fetch_types = struct.unpack_from('<4I', data, at + OFF_FETCH_TYPES) if version >= 5 else (0, 0, 0, 0)
        tess_kind = struct.unpack_from('<I', data, at + OFF_TESS_KIND)[0] if version >= 5 else 0
        sw = struct.unpack_from('<36I', data, at + OFF_SASRT_WORDS) if full else (
            struct.unpack_from('<20I', data, at + OFF_SASRT_WORDS) + (0,) * 16 if version >= 7 else (
                struct.unpack_from('<12I', data, at + OFF_SASRT_WORDS) + (0,) * 24 if version >= 6 else (0,) * 36))
        bound = struct.unpack_from('<16I', data, at + OFF_BOUND_WORDS) if full else (0,) * 16
        types_hi = struct.unpack_from('<12I', data, at + OFF_TYPES_HI) if full else (
            struct.unpack_from('<5I', data, at + OFF_V8_FETCH_TYPES_HI) + (0,) * 7 if version == 8 else (0,) * 12)
        plain = struct.unpack_from('<I', data, at + OFF_FETCH_PAD)[0] if version >= 5 else 0
        reserved = struct.unpack_from('<I', data, at + OFF_ALPHA_FUNC + 4)[0] if version >= 4 else 0
        no_clip = vs != 0 and not (reserved & 8)
        per_instance, rect_list, point_sprite = struct.unpack_from('<III', data, at + OFF_PER_INSTANCE)
        depth_control, stencil_ref_mask = struct.unpack_from('<II', data, at + OFF_DEPTH_CONTROL)
        fetch_types = struct.unpack_from('<4I', data, at + OFF_FETCH_TYPES) if version >= 5 else (0, 0, 0, 0)
        tess_kind = struct.unpack_from('<I', data, at + OFF_TESS_KIND)[0] if version >= 5 else 0
        at += size
        tail = {FLAG_TESS: per_instance, FLAG_GS: rect_list | point_sprite,
                FLAG_DEPTH_WRITES: depth_writes(depth_control, stencil_ref_mask)}
        if blend_skip and blend_skip_on:
            tail[900] = blend_skip
        if output_trim:
            tail[901] = output_trim
        spec = dict(tail)
        if alpha_func:
            spec[903] = alpha_func
        if tess_kind:
            spec[904] = tess_kind
        for k in range(4):
            if fetch_types[k]:
                spec[920 + k] = fetch_types[k]
        for k in range(5):
            if types_hi[k]:
                spec[980 + k] = types_hi[k]
        if sw[0] and vs:
            spec[932] = sw[0]
        if sw[4] and vs:
            spec[937], spec[938], spec[939] = sw[4], sw[5], sw[6]
        for k in range(1, 4):
            if sw[k] and ps:
                spec[933 + k] = sw[k]
        if sw[7] & 3 and ps:
            spec[910] = 1
        if sw[7] & 0x100 and ps:
            spec[975] = 0
        if sw[7] & 0x200 and ps:
            spec[976] = 0
        if sw[7] & 0x400 and ps:
            spec[977] = 1
        if sw[7] & 4 and vs:
            spec[944] = 1
        if sw[7] >> 28 and ps:
            spec[990] = sw[7] >> 28
        if sw[8] and vs:
            for k in range(4):
                spec[940 + k] = sw[8 + k]
        if plain and ps:
            spec[926] = plain
        if ps:
            for r in range(8):
                field = (sw[12 + r // 2] >> (16 * (r & 1))) & 0xFFFF
                if field & 0x8000:
                    spec[950 + r] = field
                e3 = (sw[16 + r // 4] >> (8 * (r & 3))) & 0xFF
                ec = (sw[18 + r // 4] >> (8 * (r & 3))) & 0xFF
                if e3 & 0x80:
                    spec[958 + r] = e3
                if ec & 0x80:
                    spec[966 + r] = ec
            for r in range(8, 16):
                k = r - 8
                field = (sw[20 + k // 2] >> (16 * (k & 1))) & 0xFFFF
                if field & 0x8000:
                    spec[1300 + r] = field
                e3 = (sw[24 + k // 4] >> (8 * (k & 3))) & 0xFF
                ec = (sw[26 + k // 4] >> (8 * (k & 3))) & 0xFF
                if e3 & 0x80:
                    spec[1316 + r] = e3
                if ec & 0x80:
                    spec[1332 + r] = ec
            for i in range(6):
                if sw[28 + i]:
                    spec[1350 + i] = sw[28 + i]
            if sw[34] & 1:
                spec[1360] = 1
            if sw[34] & 4:
                spec[1378] = 1
            if sw[34] >> 8:
                spec[1400] = sw[34] >> 8
            if sw[35] >> 16:
                spec[1401] = sw[35] >> 16
            if (sw[7] >> 11) & 0xFFFF:
                spec[1402] = (sw[7] >> 11) & 0xFFFF
            for b in range(6):
                if sw[35] & (4 << b):
                    spec[1404 + b] = 1
        if sw[35] & 2:
            spec[1403] = 1
        if vs and sw[35] & 1:
            spec[1377] = 1
        if vs:
            for k in range(16):
                if bound[k]:
                    spec[1361 + k] = bound[k]
            for k in range(5, 12):
                if types_hi[k]:
                    spec[1384 + k] = types_hi[k]
        if no_clip:
            spec[929] = 0
        if ps and (reserved >> 4) & 0xF:
            spec[924] = (reserved >> 4) & 0xF
        if ps and reserved >> 8:
            spec[925] = reserved >> 8
            spec[927] = target_bias_927(sw[7]) if GENERIC_TARGETS else 1
        for w in range(8):
            for b in range(32):
                if mask[w] >> b & 1:
                    spec[1000 + w * 32 + b] = values[w] >> b & 1
        hashes = (f'{vs:016X}', f'{ps:016X}')
        if not full:
            if ps:
                spec[1378] = 1
            if vs:
                spec[1377] = 1
        out.append((hashes, spec))
        if primary_only:
            continue
        if no_clip:
            out.append((hashes, {k: v for k, v in spec.items() if k != 929}))
        if ps and any(950 <= k <= 973 for k in spec):
            out.append((hashes, {k: v for k, v in spec.items() if not 950 <= k <= 973}))
            out.append((hashes, {k: v for k, v in spec.items() if not 958 <= k <= 973}))
            out.append((hashes, {k: v for k, v in spec.items() if not 950 <= k <= 957}))
        if not NO_HALVES and ps and any(1308 <= k <= 1347 for k in spec):
            out.append((hashes, {k: v for k, v in spec.items() if not 1308 <= k <= 1347}))
        if not NO_HALVES and ps and any(1350 <= k <= 1355 for k in spec):
            out.append((hashes, {k: v for k, v in spec.items() if not 1350 <= k <= 1355}))
        def without(s, lo, hi, mask):
            half = {k: (v & ~mask if lo <= k <= hi else v) for k, v in s.items()}
            return {k: v for k, v in half.items() if not (lo <= k <= hi and not v)}
        if not NO_HALVES and vs and any(1361 <= k <= 1376 for k in spec):
            for bits in (32, 64, 128 | (1 << 27), 1 << 27):
                out.append((hashes, without(spec, 1361, 1376, bits)))
        if not NO_HALVES and vs and any(1389 <= k <= 1395 for k in spec):
            out.append((hashes, {k: v for k, v in spec.items() if not 1389 <= k <= 1395}))
        if not NO_HALVES and vs and any(980 <= k <= 984 for k in spec):
            out.append((hashes, {k: v for k, v in spec.items() if not (980 <= k <= 984 or 1389 <= k <= 1395)}))
        if not NO_HALVES and ps and spec.get(926, 0) and not spec.get(1360, 0):
            out.append((hashes, {**spec, 1360: 1}))
        if not NO_HALVES and ps and spec.get(1378, 0):
            out.append((hashes, {k: v for k, v in spec.items() if k != 1378}))
        if not NO_HALVES and vs and spec.get(1377, 0):
            out.append((hashes, {k: v for k, v in spec.items() if k != 1377}))
        batch = lambda k: 1308 <= k <= 1347 or 1350 <= k <= 1355 or 1361 <= k <= 1395 or k in (1377, 1378)
        if (not NO_HALVES or BATCH_OFF) and any(batch(k) for k in spec):
            off = {k: v for k, v in spec.items() if not batch(k)}
            if ps and spec.get(926, 0):
                off[1360] = 1
            out.append((hashes, off))
        if (any(mask) or alpha_func or tess_kind or any(fetch_types) or plain or no_clip or any(sw) or any(bound) or
                any(types_hi)):
            out.append((hashes, tail))
        if GENERIC_TARGETS and (any(mask) or alpha_func or tess_kind or any(fetch_types) or plain or
                                any((w & ~GENERIC_KEPT7) if k == 7 else w for k, w in enumerate(sw))):
            generic = generic_of(tail, ps, reserved, no_clip, sw[7])
            if generic != tail:
                out.append((hashes, generic))
        made = [spec]
        if not alpha_func and ps:
            for guess in alpha_guess:
                guessed = dict(spec)
                guessed[903] = guess
                out.append((hashes, guessed))
                made.append(guessed)
        guess_mask = PLAIN_GUESS.get(ps) if ps and not plain else None
        vs_mask = PLAIN_GUESS.get(vs, 0) if ps else 0
        if guess_mask:
            for s in made:
                out.append((hashes, {**s, 926: guess_mask}))
                if vs_mask:
                    out.append((hashes, {**s, 926: guess_mask | vs_mask}))
        if plain and vs_mask and (plain | vs_mask) != plain:
            for s in made:
                out.append((hashes, {**s, 926: plain | vs_mask}))
        if ROUND_GUESS and ps and not any(950 <= k <= 973 for k in spec):
            masks = {m for m in (guess_mask, guess_mask | vs_mask if guess_mask else 0, plain,
                                 plain | vs_mask if plain else 0) if m}
            for m in masks:
                words = {}
                for r in range(8):
                    if m >> r & 1:
                        words[950 + r] = 0x8000
                        words[958 + r] = 0x80
                        words[966 + r] = 0x80
                for s in made:
                    out.append((hashes, {**s, **words, 926: m & 0x7FFFFFFF}))
                    out.append((hashes, {**s, **words, 926: (m & 0x7FFFFFFF) | 0x80000000}))
    return out


PLAIN_GUESS = {}
ROUND_GUESS = False


def load_plain_guess(table):
    """shader_cache_switch.cpp's entries: { hash, dxilOffset, dxilSize, spirvOffset, spirvSize, specConstantsMask,
    vertexFetchMemoryMask, textureFetchMask, ... } (renut_engine/gpu/shaders/shader_cache.h)."""
    for m in re.finditer(r'\{ 0x([0-9A-Fa-f]+), (?:[0-9]+, ){4}(?:0x[0-9A-Fa-f]+|[0-9]+), (?:0x[0-9A-Fa-f]+|[0-9]+), '
                         r'(0x[0-9A-Fa-f]+|[0-9]+),', open(table, encoding='utf-8').read()):
        mask = int(m.group(2), 0) & 0x7FFFFFFF
        if mask:
            PLAIN_GUESS[int(m.group(1), 16)] = mask
    return len(PLAIN_GUESS)


def config_specs(prefix, defaults, sspec):
    """A stage's constants and the configuration's A/B variants of them (the keys' state does not decide these)."""
    sspecs = [sspec]
    if prefix == 'ps' and any(cid == 907 for cid, _ in defaults):
        sspecs.append({**sspec, 907: 0})
    if prefix == 'ps' and any(cid == 908 for cid, _ in defaults):
        sspecs += [{**s, 908: 0} for s in list(sspecs)]
    if prefix == 'ps' and any(cid == 910 for cid, _ in defaults):
        sspecs += [{**s, 910: 1} for s in list(sspecs) if 908 not in s]
    if prefix == 'ps' and any(cid == 911 for cid, _ in defaults):
        sspecs += [{**s, 911: 1} for s in list(sspecs) if 908 not in s]
    if prefix == 'ps' and any(cid == 930 for cid, _ in defaults):
        sspecs += [{**s, 930: 1} for s in list(sspecs)]
    if prefix == 'vs' and any(cid == 913 for cid, _ in defaults):
        sspecs += [{**s, 913: 1} for s in list(sspecs)]
    return sspecs


def res_copies(pipelines, odd_heights=False):
    """ssasr-nx (2026-12-02, --res-copies): each pipeline with a fetch at scale code 4 or 6 (constants 1350-1355: four bits
    a fetch, 8 | code; constant 1350 + 2d + r // 8, nibble r % 8, for fetch r's word of dimension d) as other internal
    heights draw it: 720 lines (code 0: those nibbles 8, and the draw 1x, so bit 31 of 926 when every fetch's code is then
    0: render/draw.cpp SasrtPlainFetchMask) and 1080 lines (code 2, not an exact code: those nibbles left out); with
    odd_heights also with each set of the scaled fetches' texel step bits cleared (1401 bit r for the 2D word, 1402 for
    the 3D one: the 480 / 640 / 641-line heights and the odd sizes of 38 others). [(source index, (hashes, spec))]."""
    out = []
    for i, (h, sp) in enumerate(pipelines):
        if h[1] == '0' * 16:
            continue
        nibbles = [(k, n, (sp.get(k, 0) >> (4 * n)) & 15) for k in range(1350, 1356) for n in range(8)]
        scaled = [(k, n) for k, n, nib in nibbles if nib in (0xC, 0xE)]
        one_x = all(nib in (0, 8, 0xC, 0xE) for _, _, nib in nibbles) and not sp.get(926, 0) >> 31
        if not scaled and not one_x:
            continue
        made = []
        for to in (0x8, 0x0) if scaled else (0x8,):
            s = dict(sp)
            for k, n in scaled:
                s[k] = (s[k] & ~(15 << (4 * n))) | (to << (4 * n))
            for k in range(1350, 1356):
                if k in s and not s[k]:
                    del s[k]
            if to == 0x8 and all(((s.get(k, 0) >> (4 * n)) & 15) in (0, 8) for k in range(1350, 1356) for n in range(8)):
                s[926] = s.get(926, 0) | 0x80000000
            made.append(s)
        if odd_heights:
            bits = []
            for k, n in scaled:
                d, r = (k - 1350) // 2, (k - 1350) % 2 * 8 + n
                if d < 2 and (sp.get(1401 + d, 0) >> r) & 1:
                    bits.append((1401 + d, r))
            subsets = [[b] for b in bits] + ([bits] if len(bits) > 1 else [])
            if len(bits) == 3:
                subsets += [[bits[0], bits[1]], [bits[0], bits[2]], [bits[1], bits[2]]]
            for sub in subsets:
                s = dict(sp)
                for c, r in sub:
                    s[c] &= ~(1 << r)
                    if not s[c]:
                        del s[c]
                made.append(s)
        unique = []
        for s in made:
            if s != sp and s not in unique:
                unique.append(s)
        out += [(i, (h, s)) for s in unique]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--code-copy', action='append', default=[], metavar='A:B',
                    help='each pipeline with a fetch at scale code A also at code B (constants 1350-1355)')
    ap.add_argument('--dksh-dict', default=None,
                    help='write a version 2 cache: every variant a zstd frame against this dictionary '
                         '(tools/deko3d_dksh_dict.py; banjo_renut_deko3d.cpp reads it from 1.0.2 on)')
    ap.add_argument('--dksh-level', type=int, default=19, help="with --dksh-dict: zstd's level")
    ap.add_argument('--shipped-only', action='store_true',
                    help="only the shipped configuration's variants (no A/B halves, no configuration alternates)")
    ap.add_argument('--res-copies', action='store_true',
                    help='each pipeline with a fetch at scale code 4 or 6 also as 720 and 1080 lines draw it')
    ap.add_argument('--res-odd-heights', action='store_true',
                    help="with --res-copies: also with the scaled fetches' texel step bits (1401 / 1402) cleared")
    ap.add_argument('--generic', action='store_true',
                    help="also every GLSL file's generic variant (2026-10-21, banjo_deko3d_async_variants: what a draw "
                         "uses while its own variant compiles in the background; no constant of the key's state, the "
                         "configuration's A/B ones as for the pipelines)")
    ap.add_argument('--variants', action='append', default=[])
    ap.add_argument('--list', action='append', default=[], help="a Renut pipeline list (renut_pipeline_list)")
    ap.add_argument('--predicted', action='append', default=[],
                    help='predicted pipelines (tools/deko3d_variant_predict.py), compiled like the lists\' own')
    ap.add_argument('--raw-inputs', action='append', default=[],
                    help='pgr3-nx: a pipeline list of a build with pgr3_gpu_raw_vertex_inputs: its layouts give the vertex shaders\' raw input constants')
    ap.add_argument('--predicted-min-score', type=float, default=0.0,
                    help='only the predicted pipelines scored at least this (the size against the coverage)')
    ap.add_argument('--glsl', default=os.path.join(ROOT, 'out', 'deko3d_shaders', 'glsl_opt'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'out', 'deko3d_shaders', 'deko3d_shaders.bin'))
    ap.add_argument('--merge', default=None, help='an existing cache whose entries are kept')
    ap.add_argument('--plain-guess', default=None,
                    help="port 44: the NRO's shader table (app/out/renut_switch*/shader_cache_switch.cpp): each list "
                         "pixel shader's variant with every fetch plain (constant 926), for lists made before the "
                         "plain-fetch key")
    ap.add_argument('--dry-run', action='store_true', help='count the variants (and the merged cache entries among them)')
    ap.add_argument('--earlykill-ab', action='store_true',
                    help='vivapinata-nx (2026-11-12): also every pixel variant with constant 977 = 1 (the alpha test '
                         'moved up: vivapinata_shader_earlykill, A/B 152)')
    ap.add_argument('--noearly-ab', action='store_true',
                    help='vivapinata-nx (2026-11-12): also every pixel variant with constant 976 = 0 (the early alpha '
                         'test skipped: vivapinata_shader_noearly, A/B 151)')
    ap.add_argument('--round-ab', action='store_true',
                    help='vivapinata-nx (2026-11-12): also every pixel variant with constant 975 = 0, the shader '
                         "round's A/B off half (vivapinata_shader_round, A/B 150)")
    ap.add_argument('--round-guess', action='store_true',
                    help="banjo-nx (2026-11-20): for lists made before the GPU rounds, each guessed plain-fetch variant also "
                         "with the rounds' run-time words of its plain fetches (950/958/966 + r) and with 926's bit 31")
    ap.add_argument('--sasrt-guess', action='store_true',
                    help='sasrt-nx (2026-11-08): each listed pipeline also with the third round\'s guessable key words '
                         '(constant 932 = 5, the register cap of the listed pixel shaders): lists made before them')
    ap.add_argument('--prune', action='store_true',
                    help='keep only the variants of these lists (a merged cache gives its compiled code, not its other '
                         'entries): for a package')
    ap.add_argument('--alpha-guess', default=','.join(map(str, ALPHA_GUESS)),
                    help='903 values also made for a list pipeline with no alpha function recorded ("" for none)')
    ap.add_argument('--blend-skip', action='store_true',
                    help="keep the lists' blend skip (banjo_renut_blend_skip = true); by default it is left out")
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 4) - 2))
    ap.add_argument('--export-variants', default=None,
                    help="write every variant as '<vs|ps>_<HASH> <id>=<value>,...' (the constants that differ from the "
                         "shader's defaults, ids ascending): the banjo-nx installer's list. Metadata only (shader hashes "
                         "and numbers); each line is checked to give its key again from the GLSL")
    ap.add_argument('--no-census-halves', action='store_true',
                    help='ssasr-nx (2026-11-30): leave out the off halves of A/B 306-315 (a base cache; a first run '
                         'records the keys the A/B asks for). Port 461: the default')
    ap.add_argument('--census-halves', action='store_true',
                    help="port 461: the off halves of A/B 306-315 too (ssasr-nx's default; for a console A/B run of them)")
    ap.add_argument('--census-batch-off', action='store_true',
                    help='ssasr-nx (2026-12-01): with --no-census-halves, still the variant with the whole batch off (A/B '
                         '316: the off half of the measurement run)')
    ap.add_argument('--drop', default='',
                    help="pgr3-nx (2026-12-03): constant ids taken out of every pipeline's variants ('1350-1355,1404'): "
                         "features the lists were recorded with that the shipped settings now leave off")
    ap.add_argument('--runtime-log', action='append', default=[],
                    help="a console's renut log: the run-time variants it names (base size and hash) are added")
    a = ap.parse_args()
    global ROUND_GUESS, NO_HALVES, BATCH_OFF
    ROUND_GUESS = a.round_guess
    NO_HALVES = a.no_census_halves or not a.census_halves
    BATCH_OFF = a.census_batch_off

    glsl_cache = {}
    signature = {}

    def glsl_of(prefix, h):
        """The shader's GLSL and its constants' defaults (None when there is no GLSL)."""
        name = f'{prefix}_{h}.glsl'
        if name not in glsl_cache:
            p = os.path.join(a.glsl, name)
            raw = open(p, 'rb').read() if os.path.isfile(p) else None
            text = raw.decode('utf-8') if raw is not None else None
            glsl_cache[name] = (text, spec_defaults(text)) if text is not None else None
            if text is not None:
                st = os.stat(p)
                signature[name] = f'{st.st_size}:{st.st_mtime_ns}:{hashlib.sha256(raw).hexdigest()}'
        return glsl_cache[name]

    memo_path = os.path.join(ROOT, 'out', 'deko3d_shaders', 'variant_keys.json')
    try:
        memo = json.load(open(memo_path, encoding='utf-8'))
    except (OSError, ValueError):
        memo = {}
    memo_new = {}

    pipelines = []
    if a.plain_guess:
        print(f'deko3d_variant_cache: plain-fetch guesses for {load_plain_guess(a.plain_guess)} pixel shaders')
    for path in a.list:
        pipelines += read_list(path, a.blend_skip, tuple(int(x) for x in a.alpha_guess.split(',') if x),
                               primary_only=a.shipped_only)
    if a.sasrt_guess:
        pipelines += [(h, sasrt_guess(h, sp)) for h, sp in list(pipelines)]
    if a.noearly_ab:
        pipelines += [(h, {**sp, 976: 0}) for h, sp in list(pipelines) if h[1] != '0' * 16 and 976 not in sp]
    if a.earlykill_ab:
        pipelines += [(h, {**sp, 977: 1}) for h, sp in list(pipelines) if h[1] != '0' * 16 and 977 not in sp]
    if a.round_ab:
        pipelines += [(h, {**sp, 975: 0}) for h, sp in list(pipelines) if h[1] != '0' * 16 and 975 not in sp]
    for pair in a.code_copy:
        src, dst = (int(x) for x in pair.split(':'))
        added = []
        for h, sp in list(pipelines):
            new_sp, changed = dict(sp), False
            for k in range(1350, 1356):
                v = sp.get(k, 0)
                out = 0
                for n in range(8):
                    nib = (v >> (4 * n)) & 15
                    if nib == (8 | src):
                        nib, changed = 8 | dst, True
                    out |= nib << (4 * n)
                if k in sp:
                    new_sp[k] = out
            if changed:
                added.append((h, new_sp))
        pipelines += added
        print(f'deko3d_variant_cache: --code-copy {src}:{dst}: {len(added)} pipelines with a fetch at scale code {src} '
              f'also at code {dst}')
    predicted_at = set()
    for path in a.predicted:
        n = 0
        for line in open(path, encoding='utf-8'):
            parts = line.split()
            if len(parts) < 4 or parts[0] != 'vs' or parts[2] != 'ps':
                continue
            pairs = [p.partition('=') for p in parts[4:]]
            score = next((float(v) for k, _, v in pairs if k == 'score'), 1.0)
            if score < a.predicted_min_score:
                continue
            spec = {int(k): int(v) & 0xFFFFFFFF for k, _, v in pairs if k != 'score'}
            predicted_at.add(len(pipelines))
            pipelines.append(((parts[1], parts[3]), spec))
            n += 1
        print(f'deko3d_variant_cache: {n} predicted pipelines from {path}')
    if a.res_copies:
        added = res_copies(pipelines, a.res_odd_heights)
        for src, item in added:
            predicted_at.add(len(pipelines))
            pipelines.append(item)
        print(f'deko3d_variant_cache: --res-copies: {len(added)} pipelines as other internal heights draw them')
    for path in a.variants:
        for line in open(path, encoding='utf-8', errors='replace'):
            parts = line.split()
            if len(parts) < 4 or parts[0] != 'vs' or parts[2] != 'ps':
                continue
            spec = {}
            for p in parts[4:]:
                k, _, v = p.partition('=')
                if k.isdigit() and v.isdigit():
                    spec[int(k)] = int(v) & 0xFFFFFFFF
            spec[FLAG_TESS] = 1
            if 'depth' in parts:
                at = parts.index('depth')
                if at + 1 < len(parts):
                    try:
                        spec[FLAG_DEPTH_WRITES] = depth_writes(int(parts[at + 1], 16))
                    except ValueError:
                        pass
            if 'gs' in parts:
                at = parts.index('gs')
                if at + 1 < len(parts) and parts[at + 1].isdigit():
                    spec[FLAG_GS] = int(parts[at + 1])
            pipelines.append(((parts[1], parts[3]), spec))
    if a.raw_inputs:
        raw = {}
        for path in a.raw_inputs:
            for vs, sets in read_raw_inputs(path, a.glsl).items():
                for s in sets:
                    if s not in raw.setdefault(vs, []):
                        raw[vs].append(s)
        out, unknown = [], set()
        predicted_old, predicted_at = predicted_at, set()
        for i, (h, sp) in enumerate(pipelines):
            if any(1430 <= k < 1480 for k in sp) or h[0] == '0' * 16:
                sets = [{}]
            elif h[0] in raw:
                sets = raw[h[0]]
            else:
                sets = [{}]
                unknown.add(h[0])
            for s in sets:
                if i in predicted_old:
                    predicted_at.add(len(out))
                out.append((h, {**sp, **s}))
        print(f'deko3d_variant_cache: --raw-inputs: layouts of {len(raw)} vertex shaders; {len(unknown)} others in these pipelines have none known')
        pipelines = out
    if a.drop:
        ids = set()
        for part in a.drop.split(','):
            lo, _, hi = part.partition('-')
            ids.update(range(int(lo), int(hi or lo) + 1))
        dropped = sum(1 for _, sp in pipelines if ids & sp.keys())
        pipelines = [(h, {k: v for k, v in sp.items() if k not in ids}) for h, sp in pipelines]
        print(f'deko3d_variant_cache: --drop {a.drop}: {dropped} of {len(pipelines)} pipelines had one of them')
    if not pipelines and not a.generic and not a.runtime_log:
        sys.exit('deko3d_variant_cache: no pipelines (--list, --variants or --runtime-log)')

    todo = {}

    names = {}
    seen = set()
    missing = 0
    lines = len(pipelines)
    for at, ((vs_hash, ps_hash), spec) in enumerate(pipelines):
        vs_shader = glsl_of('vs', vs_hash)
        no_ps = ps_hash == '0000000000000000'
        ps_shader = None if no_ps else glsl_of('ps', ps_hash)
        for prefix, h, stage in (('vs', vs_hash, 'vert'), ('ps', ps_hash, 'frag')):
            if h == '0000000000000000':
                continue
            shader = vs_shader if prefix == 'vs' else ps_shader
            if shader is None:
                missing += 1
                continue
            sspec = stage_spec(prefix, spec, vs_shader[0] if vs_shader else None,
                               ps_shader[0] if ps_shader else None, not no_ps)
            sspecs = list(round_vs_specs(prefix, config_specs(prefix, shader[1], sspec)))
            if at in predicted_at or a.shipped_only:
                sspecs = sspecs[:1]
            if a.generic:
                sspecs += [g for g in ({k: v for k, v in s.items() if not generic_drops(k)} for s in sspecs)
                           if g not in sspecs]
            for sspec in sspecs:
                defines = variant_defines(shader[1], sspec)
                if (prefix, h, defines) in seen:
                    continue
                seen.add((prefix, h, defines))
                name = f'{prefix}_{h}.glsl'
                mk = f'{name}|{signature[name]}|{defines}'
                key = memo.get(mk)
                if key is None:
                    key = fnv1a64(variant_text(shader[0], defines).encode('utf-8'))
                memo_new[mk] = key
                todo.setdefault(key, (key, stage, lambda g=shader[0], d=defines: variant_text(g, d).encode('utf-8')))
                names.setdefault(key, f'{name} {defines}')
    if a.generic:
        gen_added = 0
        for name in sorted(os.listdir(a.glsl)):
            m = re.fullmatch(r'(vs|ps)_([0-9A-F]{16})\.glsl', name)
            if not m:
                continue
            prefix, h = m.group(1), m.group(2)
            shader = glsl_of(prefix, h)
            if shader is None:
                continue
            for sspec in config_specs(prefix, shader[1], {}):
                defines = variant_defines(shader[1], sspec)
                if (prefix, h, defines) in seen:
                    continue
                seen.add((prefix, h, defines))
                mk = f'{name}|{signature[name]}|{defines}'
                key = memo.get(mk)
                if key is None:
                    key = fnv1a64(variant_text(shader[0], defines).encode('utf-8'))
                memo_new[mk] = key
                todo.setdefault(key, (key, 'vert' if prefix == 'vs' else 'frag',
                                      lambda g=shader[0], d=defines: variant_text(g, d).encode('utf-8')))
                names.setdefault(key, f'{name} {defines} (generic)')
                gen_added += 1
        print(f'deko3d_variant_cache: generic variants: {gen_added} the lists did not have')
    rt_added = rt_unmatched = rt_known = 0
    if a.runtime_log:
        by_size = {}
        for name in os.listdir(a.glsl):
            if re.fullmatch(r'(vs|ps)_[0-9A-F]{16}\.glsl', name):
                by_size.setdefault(os.path.getsize(os.path.join(a.glsl, name)), []).append(name)
        fnv_of = {}
        rt_re = re.compile(r'run-time variant \(stage (\d+), \d+ bytes, base (\d+) bytes ([0-9a-f]{16})\): (.*)$')
        for path in a.runtime_log:
            for line in open(path, encoding='utf-8', errors='replace'):
                m = rt_re.search(line)
                if not m:
                    continue
                stage, size, want = int(m.group(1)), int(m.group(2)), int(m.group(3), 16)
                match = None
                for name in by_size.get(size, []):
                    if name not in fnv_of:
                        fnv_of[name] = fnv1a64(open(os.path.join(a.glsl, name), 'rb').read())
                    if fnv_of[name] == want:
                        match = name
                        break
                if match is None:
                    rt_unmatched += 1
                    continue
                defines, last = '', -1
                for item in [x.strip() for x in m.group(4).split(';') if x.strip()]:
                    parts = item.split()
                    if len(parts) != 2 or not parts[0].isdigit() or int(parts[0]) <= last:
                        break
                    last = int(parts[0])
                    defines += f'#define SPIRV_CROSS_CONSTANT_ID_{parts[0]} {parts[1]}\n'
                prefix = match[:2]
                if (prefix, match[3:19], defines) in seen:
                    rt_known += 1
                    continue
                seen.add((prefix, match[3:19], defines))
                text = open(os.path.join(a.glsl, match), 'rb').read().decode('utf-8')
                key = fnv1a64(variant_text(text, defines).encode('utf-8'))
                todo.setdefault(key, (key, 'vert' if stage == 0 else 'frag',
                                      lambda g=text, d=defines: variant_text(g, d).encode('utf-8')))
                names.setdefault(key, f'{match} {defines}')
                rt_added += 1
        print(f'deko3d_variant_cache: run-time log variants: {rt_added} added, {rt_known} the lists had already, '
              f'{rt_unmatched} without their GLSL (another shader package)')
    os.makedirs(os.path.dirname(memo_path), exist_ok=True)
    json.dump(dict(memo, **memo_new), open(memo_path + '.tmp', 'w', encoding='utf-8'))
    os.replace(memo_path + '.tmp', memo_path)

    if a.export_variants:
        define_re = re.compile(r'#define SPIRV_CROSS_CONSTANT_ID_(\d+) (\d+)u\n')
        lines_out = []
        for key in sorted(todo):
            name = names.get(key)
            if name is None:
                sys.exit(f'deko3d_variant_cache: --export-variants: no name for {key:016X}')
            stem, _, rest = name.partition('.glsl ')
            rest = rest.replace(' (generic)', '')
            pairs = define_re.findall(rest)
            defines = ''.join(f'#define SPIRV_CROSS_CONSTANT_ID_{i} {v}u\n' for i, v in pairs)
            if defines != rest:
                sys.exit(f'deko3d_variant_cache: --export-variants: unexpected defines for {stem}: {rest!r}')
            glsl = open(os.path.join(a.glsl, stem + '.glsl'), 'rb').read().decode('utf-8')
            actual = fnv1a64(variant_text(glsl, defines).encode('utf-8'))
            if actual != key:
                sys.exit(f'deko3d_variant_cache: --export-variants: {stem} {pairs} gives {actual:016X}, not {key:016X}')
            lines_out.append(f'{stem} ' + ','.join(f'{i}={v}' for i, v in pairs))
        with open(a.export_variants, 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(lines_out) + '\n')
        print(f'deko3d_variant_cache: {len(lines_out)} variants written to {a.export_variants} (every key checked)')
    entries = read_cache(a.merge)
    if a.dry_run:
        known = sum(1 for key in entries if key in todo)
        print(f'deko3d_variant_cache: {lines} pipelines, {len(todo)} stage variants, {missing} stages without GLSL; '
              f'{known} of the {len(entries)} in the merged cache are among them')
        return 0
    work = [item for key, item in todo.items() if key not in entries]
    print(f'deko3d_variant_cache: {lines} pipelines, {len(todo)} stage variants ({len(work)} to compile, '
          f'{len(todo) - len(work)} in the merged cache), {missing} stages without GLSL')
    if a.merge and len(work) <= 32:
        for key, _, _ in work:
            print(f'  to compile: {key:016X} {names.get(key, "?")}')
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        for i, (key, dksh, err) in enumerate(ex.map(compile_one, work)):
            if dksh is None:
                failed += 1
                if failed <= 10:
                    print(f'  uam failed for {key:016X}: {err}')
            else:
                entries[key] = dksh
            if (i + 1) % 200 == 0:
                print(f'  {i + 1}/{len(work)}', flush=True)
    if a.prune:
        entries = {k: v for k, v in entries.items() if k in todo}
    dict_bytes = open(a.dksh_dict, 'rb').read() if a.dksh_dict else None
    size = write_cache(a.out, entries, dict_bytes, a.dksh_level, a.jobs)
    print(f'deko3d_variant_cache: {len(entries)} variants, {size >> 10} KB -> {a.out} ({failed} failed'
          + (f'; version 2, compressed at zstd {a.dksh_level} against {a.dksh_dict})' if dict_bytes else ')'))


if __name__ == '__main__':
    sys.exit(main())
