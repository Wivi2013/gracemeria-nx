# Hand-written natives

Every hand-written native of the ports made from this base and of the ports around it: guest functions of an Xbox 360
game replaced by C++ written for the Switch's CPU. 281 natives from 29 games, 82 of them of XDK library code (the C
runtime, Direct3D, XAudio2) that every game links, 199 of the games' own code.

**This is a reference library. Nothing in this folder is built.** The natives in use are in the port's own
`app/src/cpu/hot`; the base's are Katamari's, with the natives its shared header already carries.

## Find what your game can use

```text
python tools/natives_find.py out/renut_image.bin --xdk 2.0.6132 --csv out/natives_found.csv
```

`out/renut_image.bin` is the image dump `tools/codegen.ps1` writes. The tool looks for each native's original function by
signature and prints its address in your game, the native, the registers it leaves exact and where its code is. A match is the
same function, instruction for instruction, at another address: the native serves, once the table addresses inside it are
your game's (step 3). With `--xdk` it then lists the
library functions it did not find with the nearest XDK build that has a native, to adapt by hand. Six ports with no native of
their own (Halo 3, Wik, ilomilo, Pac-Man CE DX, Viva Pinata, World of Keflings) had 7 to 14 matches each. The natives of
the PopCap ports, F3NX, nier-nx and blacklight_reswitch have no signature (no image here): look those up by function.

## Put one in

1. Check that the base's `app/src/cpu/hot/banjo_hand_natives.h` does not have it: the code column of `natives.csv` then names
   that file, and steps 2 and 4 are enough.
2. Add its line to `app/src/cpu/hot/hand.txt`: the address in **your** game, `id=` the native's id when it differs, `exact=` as
   `natives.csv` gives it, and in the comment which game it came from.
3. Copy its `namespace n_<id>` block, and the helpers it calls from the top of the same file, to the end of
   `banjo_hand_natives.h`. A native of another tree's form (a file with its own `Native(ctx, base)` and `Writes`) gets the base's
   form: `template <class S> ... bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s)`, false to decline. Constants and
   table addresses inside a native are its own game's: change each to yours.
4. Give it a key in `app/src/cpu/banjo_hot_guest.cpp`, then run `tools/localize_native.py`.
5. Check it: `tools/run_pc_verify.ps1` with 0 differences and counts that show it ran, then the guard build on the console.
   Then run the game without the guard too (`banjo_hot_guard_calls = 0`, the Switch's default) and play for a few minutes: a
   native that calls guest code declines under the guard, so the guard never checks it. One of Blur's passed every guarded
   run and stopped the music on the Switch; it is not in this library. docs/optimising-functions.md has the whole method. One that a console A/B shows to be slower comes out again.

A native declines what it does not cover exactly, and the machine copy runs. Step 5 is what shows that it is right: no native
is on without it.

## What is here

- `natives.csv`: one row a native: game, port, XDK, address, id, kind, function, exact registers, what it is with its evidence,
  and where its code is.
- `<game>/`: that port's native headers, only what they hold beyond the base's header and the folders before them.
- `signatures.json`: for `tools/natives_find.py`. Hashes of the original functions with their addresses masked out; no game
  code (the form of `tools/crt_signatures.py`).

**39 of the 281 have a row and no code.** Their code is the game's own, recompiled, with a few lines changed, and this
repository holds no code generated from a game. Their rows say what was slow and what the change was. They are made from your
own copy with the port's tools, or written anew.

Title updates move addresses: each address is in the executable its port was built from (the `title_update` column).

## Licence and credits

GPL-3.0, as the ports they come from. By ChanseyIsTheBest's ports, and:

- [F3NX](https://github.com/YottaImoto/F3NX) by YottaImoto: Fallout 3's rows (its code is the base's own natives).
- [nier-nx](https://github.com/LoLrD/nier-nx) by LoLrD: NieR's rows (the same).
- [blacklight_reswitch](https://github.com/lemasterxar5/blacklight_reswitch) by lemasterxar5: `blacklight/`.

## By game

| Game | XDK | Natives | With code here | Of XDK library code | Where |
|---|---|---|---|---|---|
| A Kingdom for Keflings | 2.0.7645 | 16 | 16 | 4 | `natives/keflings/` |
| Bangai-O HD: Missile Fury | 2.0.20209 | 5 | 5 | 5 | `natives/bangai-o/` |
| Banjo-Kazooie: Nuts & Bolts | 2.0.7645 | 8 | 8 | 8 | `app/src/cpu/hot/`, `natives/banjo/` |
| Beautiful Katamari | 2.0.5632 | 21 | 21 | 3 | `app/src/cpu/hot/` |
| Bejeweled 3 | 2.0.20764 | 6 | 5 | 2 | `natives/bejeweled-3/` |
| Bejeweled Blitz LIVE | 2.0.20209 | 12 | 7 | 4 | `natives/bejeweled-blitz/` |
| Blacklight: Tango Down | not read | 1 | 1 | 0 | `natives/blacklight/` |
| Blur | 2.0.11164 | 38 | 37 | 3 | `natives/blur/` |
| Culdcept Saga | 2.0.3424 | 2 | 2 | 0 | `natives/culdcept/` |
| Fallout 3 | not read | 4 | 4 | 4 | `app/src/cpu/hot/` |
| Feeding Frenzy | 2.0.2571 | 6 | 6 | 5 | `natives/feeding-frenzy/` |
| Feeding Frenzy 2: Shipwreck Showdown | 2.0.6534 | 7 | 7 | 4 | `natives/feeding-frenzy-2/` |
| Hexic 2 | 2.0.5426 | 5 | 5 | 0 | `natives/hexic-2/` |
| Hexic HD | 2.0.1884 | 5 | 5 | 2 | `natives/hexic-hd/` |
| Kameo: Elements of Power | 2.0.2099 | 6 | 6 | 4 | `natives/kameo/` |
| Ketsui: Kizuna Jigoku Tachi | 2.0.9328 | 16 | 0 | 0 | - |
| NieR | 2.0.9328 | 2 | 2 | 2 | `app/src/cpu/hot/` |
| NiGHTS into Dreams... | 2.0.21173 | 5 | 5 | 2 | `natives/nights/` |
| Peggle | 2.0.7776 | 2 | 2 | 2 | `natives/peggle/` |
| Peggle 2 | 2.0.21256 | 2 | 2 | 2 | `natives/peggle-2/` |
| Poker Smash | 2.0.6534 | 14 | 14 | 0 | `app/src/cpu/hot/`, `natives/poker-smash/` |
| Project Gotham Racing 3 | 2.0.2099 | 18 | 16 | 2 | `app/src/cpu/hot/`, `natives/pgr3/` |
| Project Gotham Racing 4 | 2.0.6132 | 41 | 36 | 9 | `natives/pgr4/` |
| Ridge Racer 6 | 2.0.2135 | 4 | 4 | 1 | `natives/ridge-racer-6/` |
| Sonic & All-Stars Racing Transformed | 2.0.21119 | 5 | 2 | 0 | `natives/sasrt/` |
| Sonic & SEGA All-Stars Racing | 2.0.9328 | 13 | 7 | 1 | `natives/ssasr/` |
| Sonic Adventure 2 | 2.0.21076 | 5 | 5 | 5 | `natives/sonic-adventure-2/` |
| Zuma | 2.0.2135 | 6 | 6 | 4 | `natives/zuma/` |
| Zuma's Revenge! | 2.0.20871 | 6 | 6 | 4 | `natives/zumas-revenge/` |

## XDK library code, by function

The first ones to look for in a new game: every game links this code from its XDK.

| Function | Library | XDK builds (game) |
|---|---|---|
| _finite | C runtime | 6132 (Project Gotham Racing 4) |
| _stricmp | C runtime | 2135 (Zuma), 2571 (Feeding Frenzy), 6534 (Feeding Frenzy 2: Shipwreck Showdown), 20209 (Bejeweled Blitz LIVE), 20871 (Zuma's Revenge!) |
| memcpy | C runtime | ? (Fallout 3), 1884 (Hexic HD), 2099 (Kameo: Elements of Power), 2099 (Project Gotham Racing 3), 2135 (Ridge Racer 6), 2135 (Zuma), 2571 (Feeding Frenzy), 5632 (Beautiful Katamari), 6132 (Project Gotham Racing 4), 6534 (Feeding Frenzy 2: Shipwreck Showdown), 7645 (A Kingdom for Keflings), 7645 (Banjo-Kazooie: Nuts & Bolts), 7776 (Peggle), 9328 (NieR), 9328 (Sonic & SEGA All-Stars Racing), 11164 (Blur), 20209 (Bangai-O HD: Missile Fury), 20209 (Bejeweled Blitz LIVE), 20764 (Bejeweled 3), 20871 (Zuma's Revenge!), 21076 (Sonic Adventure 2), 21173 (NiGHTS into Dreams...), 21256 (Peggle 2) |
| memmove | C runtime | 2135 (Zuma), 2571 (Feeding Frenzy), 6132 (Project Gotham Racing 4), 6534 (Feeding Frenzy 2: Shipwreck Showdown), 20209 (Bangai-O HD: Missile Fury), 20209 (Bejeweled Blitz LIVE), 20871 (Zuma's Revenge!), 21076 (Sonic Adventure 2) |
| memset | C runtime | ? (Fallout 3), 1884 (Hexic HD), 2099 (Kameo: Elements of Power), 2099 (Project Gotham Racing 3), 2135 (Zuma), 2571 (Feeding Frenzy), 5632 (Beautiful Katamari), 6534 (Feeding Frenzy 2: Shipwreck Showdown), 7645 (A Kingdom for Keflings), 7645 (Banjo-Kazooie: Nuts & Bolts), 7776 (Peggle), 9328 (NieR), 11164 (Blur), 20209 (Bangai-O HD: Missile Fury), 20209 (Bejeweled Blitz LIVE), 20764 (Bejeweled 3), 20871 (Zuma's Revenge!), 21076 (Sonic Adventure 2), 21173 (NiGHTS into Dreams...), 21256 (Peggle 2) |
| small memcpy | C runtime | 6132 (Project Gotham Racing 4) |
| strstr | C runtime | 2571 (Feeding Frenzy) |
| wcscmp | C runtime | 7645 (A Kingdom for Keflings) |
| word copy | C runtime | 5632 (Beautiful Katamari) |
| SetPixelShaderConstantF (the float constants' writer) | Direct3D / XGraphics | ? (Fallout 3), 2099 (Kameo: Elements of Power), 6132 (Project Gotham Racing 4), 7645 (Banjo-Kazooie: Nuts & Bolts), 20209 (Bangai-O HD: Missile Fury), 21076 (Sonic Adventure 2) |
| SetVertexShaderConstantF (the float constants' writer) | Direct3D / XGraphics | ? (Fallout 3), 2099 (Kameo: Elements of Power), 6132 (Project Gotham Racing 4), 7645 (Banjo-Kazooie: Nuts & Bolts), 20209 (Bangai-O HD: Missile Fury), 21076 (Sonic Adventure 2) |
| the state flush: dirty float constants into packets | Direct3D / XGraphics | 7645 (Banjo-Kazooie: Nuts & Bolts) |
| the state flush: dirty register words into packets | Direct3D / XGraphics | 7645 (A Kingdom for Keflings), 7645 (Banjo-Kazooie: Nuts & Bolts) |
| xaudio per-voice state-variable filter | XAudio2 / XMA | 7645 (Banjo-Kazooie: Nuts & Bolts) |
| xaudio reverb | XAudio2 / XMA | 6132 (Project Gotham Racing 4) |
| xaudio routine | XAudio2 / XMA | 6132 (Project Gotham Racing 4) |
| xaudio submix effect | XAudio2 / XMA | 6132 (Project Gotham Racing 4), no code |
| xaudio's ramped channel mix | XAudio2 / XMA | 7645 (Banjo-Kazooie: Nuts & Bolts) |

## Game code, by game

What each one does; natives.csv has the registers and the evidence.

<details><summary>A Kingdom for Keflings (12)</summary>

| Address | What | Code |
|---|---|---|
| 820BC7A8 | a font's advance width of one character (code-table search, scale * size * width + 0.5) | banjo_hand_natives.h |
| 820BCB70 | a font's glyph index of one character | banjo_hand_natives.h |
| 820BF340 | box against six planes | banjo_hand_natives.h |
| 820C96C0 | animation track time step | banjo_hand_natives.h |
| 820CC0E0 | sum of a word over 88-byte records | banjo_hand_natives.h |
| 820D9A48 | sphere against the six planes of a frustum | banjo_hand_natives.h |
| 8213AA78 | scalar 4x4 matrix product | banjo_hand_natives.h |
| 82149560 | bounding sphere merge: no merge or a copy of the other sphere; a real merge runs the copy | banjo_hand_natives.h |
| 82149B08 | bounding box merge (min / max of an object's box or centre) | banjo_hand_natives.h |
| 8214A1D0 | collision pair test: flag, group-id and sphere exits; touching spheres run the copy | banjo_hand_natives.h |
| 82180D78 | index of the n-th list element with a given id | banjo_hand_natives.h |
| 821FCD50 | VMX128 4x4 matrix product | banjo_hand_natives.h |

</details>

<details><summary>Beautiful Katamari (18)</summary>

| Address | What | Code |
|---|---|---|
| 8223A970 | translate then multiply: copy, translation and product in registers | banjo_hand_natives.h |
| 82265C08 | visibility manager's box test (sub_822683D0's hot loop): no stack round trip per corner, the next object pr... | banjo_hand_natives.h |
| 82277E70 | objects' world transform: the matrix chain in registers, the next object prefetched (checks itself: no guar... | banjo_hand_natives.h |
| 82316A78 | sphere test against a box (job threads, 1.3 % of the console's guest samples) | banjo_hand_natives.h |
| 824E97F0 | sine (range reduction and polynomial) | banjo_hand_natives.h |
| 8266AF60 | string hash, Jenkins' one-at-a-time [ARM 187] | banjo_hand_natives.h |
| 8270FE40 | four vectors, a scale and a flag into an object | banjo_hand_natives.h |
| 8271FAD0 | 4-float parameter set with change detection [ARM 157] | banjo_hand_natives.h |
| 827595D0 | identity matrix [ARM 27] | banjo_hand_natives.h |
| 827596B0 | 4x4 matrix product, three operands | banjo_hand_natives.h |
| 82759780 | 4x4 matrix multiply, three operands | banjo_hand_natives.h |
| 827598C0 | 4x4 matrix multiply in place (ARM 81) | banjo_hand_natives.h |
| 82759A00 | matrix comparison within a tolerance (PC hot) | banjo_hand_natives.h |
| 82759C98 | 4x4 matrix copy (PC rank 1; ARM 141) | banjo_hand_natives.h |
| 82759D20 | translation matrix | banjo_hand_natives.h |
| 8275A828 | N vectors turned by a 3x3 matrix | banjo_hand_natives.h |
| 8275AA88 | N points by a 4x4 matrix with the divide by w (job threads, 1.1 %) | banjo_hand_natives.h |
| 8276E3D8 | integration step of N bodies (positions, rotations normalised) | banjo_hand_natives.h |

</details>

<details><summary>Bejeweled 3 (4)</summary>

| Address | What | Code |
|---|---|---|
| 822DFF80 | hand-written native app/src/cpu/hot/h_822DFF80.h (tools/hand_natives.py form) | h_822DFF80.h |
| 82453938 | hand-written native app/src/cpu/hot/h_82453938.h (tools/hand_natives.py form) | h_82453938.h |
| 824D8FF8 | hand-written native app/src/cpu/hot/h_824D8FF8.h (tools/hand_natives.py form) | - |
| 8255EF98 | hand-written native app/src/cpu/hot/h_8255EF98.h (tools/hand_natives.py form) | h_8255EF98.h |

</details>

<details><summary>Bejeweled Blitz LIVE (8)</summary>

| Address | What | Code |
|---|---|---|
| 8225FD48 | hand-written native app/src/cpu/hot/h_8225FD48.h (tools/hand_natives.py form) | - |
| 82262CB8 | hand-written native app/src/cpu/hot/h_82262CB8.h (tools/hand_natives.py form) | - |
| 82304C90 | hand-written native app/src/cpu/hot/h_82304C90.h (tools/hand_natives.py form) | - |
| 8230B9D0 | hand-written native app/src/cpu/hot/h_8230B9D0.h (tools/hand_natives.py form) | h_8230B9D0.h |
| 8232AA58 | hand-written native app/src/cpu/hot/h_8232AA58.h (tools/hand_natives.py form) | h_8232AA58.h |
| 8235E5E0 | hand-written native app/src/cpu/hot/h_8235E5E0.h (tools/hand_natives.py form) | h_8235E5E0.h |
| 82405930 | hand-written native app/src/cpu/hot/h_82405930.h (tools/hand_natives.py form) | - |
| 82B343D0 | hand-written native app/src/cpu/hot/h_82B343D0.h (tools/hand_natives.py form) | - |

</details>

<details><summary>Blacklight: Tango Down (1)</summary>

| Address | What | Code |
|---|---|---|
| 8281B940 | prototype-nx (2026-12-06, the goal of 30 fps at 50 % crowd): the crowd's four-bone CPU skinning (run108: ~6... | prototype_natives.cpp |

</details>

<details><summary>Blur (35)</summary>

| Address | What | Code |
|---|---|---|
| 82244170 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, JQ Worker 4 33 %, 0 22 %, 2 22 %, 0.56% of a core:... | blur_hand_natives_batch2.h |
| 822BEDD0 | nx race: 2.3 ms a frame with its inlined effects on JQ3/4, the effect stage: the dispatch over the 14 effec... | blur_hand_natives_audio.h |
| 822CBAD0 | 2026-11-17 (24-hour run, audio native 1): the sound update's child walk, 0.8-1.0 ms a frame on its XThread... | blur_hand_natives_audio2.h |
| 822CD2B0 | 2026-11-17 (audio native 2): the 8-byte entry list, 0.6-1.0 ms a frame on JQ3 / JQ4; entries read whole fir... | blur_hand_natives_audio2.h |
| 822D79A8 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers 3 and 4, 0.74% of a core: 64 passes of... | blur_hand_natives_batch3b.h |
| 822D7DF0 | nx race (2026-11-13 abN5_1), JQ3/4, ~16 of the resampler copy's samples: int16 stereo -> two float rows x 2... | blur_hand_natives_resampler.h |
| 822D9040 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers 3 and 4, 0.80% of a core: 32 passes of... | blur_hand_natives_batch3b.h |
| 822D92D8 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers 3 and 4, 1.42% of a core: int16 -> flo... | blur_hand_natives_batch3b.h |
| 822DA210 | nx race (2026-11-13 abN5_1): the hottest code in the effect stage 822BEDD0 copy (its fmadds chain at +0x32d... | blur_hand_natives_audio.h |
| 822E17C8 | nx race: 2.2 ms a frame on JQ3/4, the voice node; 47 % on a vtable load (a cache miss); the native runs its... | blur_hand_natives_audio.h |
| 822E29A8 | nx race (2026-11-13 abN5_1), JQ3/4, ~51 of the resampler copy's 221 samples (2.06 ms a frame): a recursive... | blur_hand_natives_resampler.h |
| 822E4698 | console 2026-11-11 race, job workers 3/4, 4.4 % of a core: 91 % on the dcbzl zero stores (each line read be... | blur_hand_natives_jq34.h |
| 822E48F8 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, JQ Worker 3 78 %, 4 22 %, 1.42% of a core: the ind... | blur_hand_natives_batch2.h |
| 822E4CE0 | console 2026-11-11 race, job workers 3/4, 3.0 % of a core: 65 % on the lwz after fctiwz / stfd (no store fo... | - |
| 822E98B0 | nx race: 1.2 ms a frame with its inlined callees on JQ3/4, the convolution reverb; the steady-state call (t... | blur_hand_natives_audio.h |
| 822E9F20 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, JQ Worker 3 64 %, 4 36 %, 0.68% of a core: 64 byte... | blur_hand_natives_batch2.h |
| 822EA3C0 | console 2026-11-11 race, job workers 3/4, 5.5 % of a core: a 1 KB vector copy, 17 % on a store-card mark af... | blur_hand_natives_jq34.h |
| 822EA500 | console 2026-11-11 race, job workers 3/4, 7.6 % of a core (the hottest game function): dst = s*b + a over 1... | blur_hand_natives_jq34.h |
| 822EB500 | 2026-11-17 (audio native 5): a gain from two parameters (exp through 82954F28), ~0.45 ms a frame | blur_hand_natives_audio2.h |
| 822EE628 | console 2026-11-11 race, an XThread, 4.8 % of a core: a job of 1 KB vector adds, 21 % on address arithmetic... | blur_hand_natives_jq34.h |
| 82302950 | 2026-11-17 (audio native 4): the frame-kept parameter product, ~0.45 ms a frame; the parameters' modulators... | blur_hand_natives_audio2.h |
| 8230A4D8 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers 3 and 4, 1.42% of a core: a loop of n... | blur_hand_natives_batch3b.h |
| 8230AD50 | nx race (2026-11-13 abN5_1), JQ Worker 3 64 % / 4 35 %, 5.0 ms a frame: flat (node fields missing the cache... | blur_hand_natives_audio.h |
| 8230B5E8 | 2026-11-17 (audio native 3): a node's four sends (through 823016D0 / 823040B8), ~0.4 ms a frame; 822EEF78's... | blur_hand_natives_audio2.h |
| 8230B778 | nx race: 1.0 ms a frame on JQ3/4, the output node: dispatch and the row copy loop; the native copies all ro... | blur_hand_natives_audio.h |
| 8230CBB8 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, JQ Worker 3 61 %, 4 39 %, 2.04% of a core, 166 ins... | blur_hand_natives_batch2.h |
| 82432918 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers, 0.56% of a core: hot path only (slot... | blur_hand_natives_batch3c.h |
| 82500AC0 | caller of sub_82954478 (the sine, 2.3% of a core, JQ Worker 4 37%/0/1): console 2026-11-11 15:18 (rebased b... | blur_hand_natives_batch3a.h |
| 8251D238 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers 0-2, 3.8% of a core: flat profile (no... | blur_hand_natives_jq012.h |
| 8251E438 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers, 0.80% of a core: a card mark after ea... | blur_hand_natives_batch3c.h |
| 82520D78 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, JQ Worker 4 33 %, Game Master 22 %, 1 22 %, 0.56%... | blur_hand_natives_batch2.h |
| 82521E68 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers 0, 1, 4, 2.5% of a core: the hand-over... | blur_hand_natives_jq012.h |
| 82526568 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers, 0.8% of a core: four inlined callees... | blur_hand_natives_batch3c.h |
| 82954478 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, job workers 4, 0, 1, 2.3% of a core: the sine's 12... | blur_hand_natives_jq012.h |
| 82954F28 | console 2026-11-11 15:18 (rebased build 46b3f6d6), race, JQ Worker 3 58 %, 4 37 %, 1.17% of a core: stfd/lh... | blur_hand_natives_batch2.h |

</details>

<details><summary>Culdcept Saga (2)</summary>

| Address | What | Code |
|---|---|---|
| 8234DED8 | rc4 console (prof1, the board replay), main thread in its slow frames 9.5 % here and 1.2 % in its | banjo_hand_natives.h |
| 82353820 | rc4 console (out/console_runs/prof1, the board replay), main thread in its slow frames (40 ms or more of | banjo_hand_natives.h |

</details>

<details><summary>Feeding Frenzy (1)</summary>

| Address | What | Code |
|---|---|---|
| 82256198 | hand-written native app/src/cpu/hot/h_82256198.h (tools/hand_natives.py form) | h_82256198.h |

</details>

<details><summary>Feeding Frenzy 2: Shipwreck Showdown (3)</summary>

| Address | What | Code |
|---|---|---|
| 820B00B8 | wmemcmp: hand-written native n_820B00B8.h (reads r3, r4, r5; returns r3) | n_820B00B8.h |
| 82106E48 | hand-written native app/src/cpu/hot/h_82106E48.h (tools/hand_natives.py form) | h_82106E48.h |
| 821E7AC8 | hand-written native app/src/cpu/hot/h_821E7AC8.h (tools/hand_natives.py form) | h_821E7AC8.h |

</details>

<details><summary>Hexic 2 (5)</summary>

| Address | What | Code |
|---|---|---|
| 9211A0A0 | inside sub_923BA9B8, main thread 3.1 %, and sub_923B54C8: vertex constants, each vector through lvlx + lvrx... | banjo_hand_natives.h |
| 9211A1A8 | the same, pixel constants | banjo_hand_natives.h |
| 923B8E00 | inside sub_923B54C8: a matrix copied word by word through float registers; removable | banjo_hand_natives.h |
| 923B9060 | inside sub_923B54C8, main thread 15.0 %: 16 dot products one by one, 32 pairwise adds and result merges; re... | banjo_hand_natives.h |
| 923B9148 | the same, the transposed result | banjo_hand_natives.h |

</details>

<details><summary>Hexic HD (3)</summary>

| Address | What | Code |
|---|---|---|
| 92055D00 | main thread 2.5 %, 2,300 calls a frame: a hook and every register handed over for one decrement; removable | banjo_hand_natives.h |
| 9206C070 | main thread 9.1 %: 60 % of its samples on the loads of each child and its object, cache misses; read ahead... | banjo_hand_natives.h |
| 9206C9F8 | main thread 2.7 %: 80 % of its samples on the same loads; read ahead, the copy unchanged | banjo_hand_natives.h |

</details>

<details><summary>Kameo: Elements of Power (2)</summary>

| Address | What | Code |
|---|---|---|
| 820E0CE0 | The same multiply with the result in row order. Same statements, same evidence | banjo_hand_natives.h |
| 820E0DC8 | 4x4 matrix multiply, transposed result, the bone palette's loop inside sub_820E7F10. At least 67 of that fu... | banjo_hand_natives.h |

</details>

<details><summary>Ketsui: Kizuna Jigoku Tachi (16)</summary>

| Address | What | Code |
|---|---|---|
| 82341900 | hand-written native app/src/cpu/hot/h_82341900.h (tools/hand_natives.py form) | - |
| 82392478 | hand-written native app/src/cpu/hot/h_82392478.h (tools/hand_natives.py form) | - |
| 828C8A28 | hand-written native app/src/cpu/hot/h_828C8A28.h (tools/hand_natives.py form) | - |
| 828C9AA8 | hand-written native app/src/cpu/hot/h_828C9AA8.h (tools/hand_natives.py form) | - |
| 828C9BB8 | hand-written native app/src/cpu/hot/h_828C9BB8.h (tools/hand_natives.py form) | - |
| 828C9EC8 | hand-written native app/src/cpu/hot/h_828C9EC8.h (tools/hand_natives.py form) | - |
| 828CB248 | hand-written native app/src/cpu/hot/h_828CB248.h (tools/hand_natives.py form) | - |
| 829DC0F0 | hand-written native app/src/cpu/hot/h_829DC0F0.h (tools/hand_natives.py form) | - |
| 829DEC00 | hand-written native app/src/cpu/hot/h_829DEC00.h (tools/hand_natives.py form) | - |
| 82BF52B0 | hand-written native app/src/cpu/hot/h_82BF52B0.h (tools/hand_natives.py form) | - |
| 82BF5460 | hand-written native app/src/cpu/hot/h_82BF5460.h (tools/hand_natives.py form) | - |
| 82BF6AF8 | hand-written native app/src/cpu/hot/h_82BF6AF8.h (tools/hand_natives.py form) | - |
| 82C0D218 | hand-written native app/src/cpu/hot/h_82C0D218.h (tools/hand_natives.py form) | - |
| 82C0E4E8 | hand-written native app/src/cpu/hot/h_82C0E4E8.h (tools/hand_natives.py form) | - |
| 82C68600 | hand-written native app/src/cpu/hot/h_82C68600.h (tools/hand_natives.py form) | - |
| 82C687A0 | hand-written native app/src/cpu/hot/h_82C687A0.h (tools/hand_natives.py form) | - |

</details>

<details><summary>NiGHTS into Dreams... (3)</summary>

| Address | What | Code |
|---|---|---|
| 822D9CB0 | matrix-stack point transform with the divide by w (main thread) | banjo_hand_natives.h |
| 822D9DD8 | matrix-stack direction transform, 3x3 (main thread) | banjo_hand_natives.h |
| 823EAFD8 | float-buffer reset (second game thread) | banjo_hand_natives.h |

</details>

<details><summary>Poker Smash (14)</summary>

| Address | What | Code |
|---|---|---|
| 820E1188 | 682 / 685: 32 % on the cset after the store-exclusive; the count's line asked for with intent to write (no... | banjo_hand_natives.h |
| 820E25C0 | rc4 console, gameplay, threads 685 / 682: 30 % on the cset after a store-exclusive (the reference counts);... | banjo_hand_natives.h |
| 821A1450 | main 6.4 %: +264 first (16.5 %), then the lines +192 after 3 calls and +0 / +48 after 19; key banjo_hand_st... | banjo_hand_natives.h |
| 821AA1B8 | rc4 console, gameplay, main thread 5.0 %: the keys' loads (+96 10.9 %, +224 4.5 %, +272 3.8 %) made twice,... | banjo_hand_natives.h |
| 821AA498 | rc4 console, gameplay, main thread 6.0 %: 28.9 % on one load, the owner word at +8, waiting behind the firs... | banjo_hand_natives.h |
| 821AAA08 | 685 3.7 %: its object's line +2176 after 2 calls; key banjo_hand_draw_object_prefetch | banjo_hand_natives.h |
| 821AB518 | rc4 console, gameplay, main thread: 74.6 % of its samples on loads; the weak-reference list's 16-byte entri... | banjo_hand_natives.h |
| 821AEA68 | 685 8.9 %: its object's lines +192, +256, +320 after 2, 25, 27 calls, the second argument's +320 / +640 aft... | banjo_hand_natives.h |
| 821B2D10 | main 7.0 %: the 16-bit entry and the 6-byte table it reads through two words of its object, after calls; ke... | banjo_hand_natives.h |
| 821E4C60 | 705 31.9 % with its memcpy: its object's line +128 after a call; the matrix it writes (+48 of the object at... | banjo_hand_natives.h |
| 821E5F50 | rc4 console, gameplay, thread 705 39.5 % (18.8 % of a core): 85 % of its samples on loads, the element fiel... | banjo_hand_natives.h |
| 8221F790 | rc4 console, gameplay: 11.6 % of a core over all threads (thread 705 16.8 %, main 3.2 %, draw submission 1.... | banjo_hand_natives.h |
| 822D94A8 | 685 4.4 %: its object's line +0 after 3 calls, the resource and the copy's source; key banjo_hand_resource_... | banjo_hand_natives.h |
| 822D9E48 | 685 4.0 %: its object's line +192 after 11 calls, the second argument's +64 after 4; key banjo_hand_draw_se... | banjo_hand_natives.h |

</details>

<details><summary>Project Gotham Racing 3 (16)</summary>

| Address | What | Code |
|---|---|---|
| 821B12D0 | zlib 1.2.1 inflate(): the archives' blocks (.stream2 .pak ...); a whole stream on a fresh state decoded by... | pgr3_hand_inflate.h |
| 82233B40 | con4_stereo race, Main XThread, 213 of 3840 thread samples, 1.7 % of a core (its hottest game function): ~1... | pgr3_hand_main.h |
| 82251088 | con44 Tokyo driving, Main XThread: 148 of 3673 thread samples (4.0 %, 2.2 % of a core), its hottest guest f... | - |
| 8227BE80 | con4_stereo race, XT@822819E8, 45 of 758 thread samples, 1.7 % of a core (in the sub_8227D090 copy): the hi... | pgr3_hand_worker.h |
| 8227D090 | con4_stereo race, XT@822819E8, 2.1 % of a core (report below 20 fps): the skin palette; 19 stvx of intermed... | pgr3_hand_worker.h |
| 8227D688 | con4_stereo race, XT@822819E8, 37 of 758 thread samples, 1.3 % of a core: a pose set; flat over the per-rec... | pgr3_hand_worker.h |
| 823974B0 | 4-band crossover compressor: con2 race 4.0 %, con4 278 samples (the thread's largest effect); 9 dot product... | pgr3_hand_audio_fx.h |
| 8239A5D0 | first-order filter: con2 race 3.6 %, con4 95 samples; the fmul/fmadd chain and five byte-swapped stores wit... | pgr3_hand_audio_fx.h |
| 8239AA98 | level meter: con2 race 1.4 %, con4 91 samples (26 of 28 in the hottest window on the accumulator's reload t... | pgr3_hand_audio_fx.h |
| 8239BCF8 | rear-channel matrix + level follower: con2 race 1.1 % (57 of 582 from report 1), con4 115 samples; slot acc... | pgr3_hand_audio_fx.h |
| 8239D0E0 | biquad low-pass: con2 race 7.6 % of a core, con4 258 samples; 16 dot products (fmul + 2 faddp) a block, the... | pgr3_hand_audio_fx.h |
| 82410420 | con4_stereo race: 826 of 3277 Audio Worker samples (10.9 % of a core), flat: 207 byte-swapped stack accesse... | - |
| 82412BF8 | con4_stereo race: 747 of 3277 Audio Worker samples (9.3 % of a core), 657 in the ramp loop (3 tbl swaps, a... | pgr3_hand_audio.h |
| 82414798 | con4_stereo race: 122 of 3277 Audio Worker samples (1.0 % of a core), 114 in the inlined memset (four word... | pgr3_hand_audio.h |
| 8242A3A8 | mono 16-bit PCM source: con2 race 4.3 %, con4 147 samples (63 at +0xc40: the lvlx halfword gathers); native... | pgr3_hand_audio_fx.h |
| 8242A488 | stereo 16-bit PCM source: con2 race 2.2 %, con4 18 samples; as 8242A3A8 (kernel 8241E450, right channel +1024) | pgr3_hand_audio_fx.h |

</details>

<details><summary>Project Gotham Racing 4 (32)</summary>

| Address | What | Code |
|---|---|---|
| 822BFEA8 | Main XThread, 5 [16]: world-to-screen projection; user's request | - |
| 822C18E0 | Main XThread, 4 [12]: six frustum planes of a matrix; user's request | banjo_hand_natives.h |
| 822C2198 | Main XThread, 14: twelve-plane test; user's request | banjo_hand_natives.h |
| 822C2278 | Main XThread, 131 (11 % of it in the front end): six-plane test; removable: the planes reloaded and byte-sw... | banjo_hand_natives.h |
| 822C31D0 | Main XThread, 4: 4x4 copy with its w column made (0, 0, 0, 1); removable: each lane through a stack slot an... | banjo_hand_natives.h |
| 82343198 | Main XThread, 3: a texture stage's filter setter; user's request | banjo_hand_natives.h |
| 82343348 | Main XThread, 3: its other filter; user's request | banjo_hand_natives.h |
| 823C64A0 | Main XThread, 24: per-slot table refresh; user's request | - |
| 824B1BC8 | XT@828A05F8, 12 [20]: constraint solver passes; user's request | - |
| 826A4B88 | e50 race, the audio threads about 45 (inside n_82801120 24, n_82805820 15, n_827EB728 / n_827EC6E0 5) and m... | pgr4_hand_audio2.h |
| 826A50F0 | XT@82938C60, 5 [51]: the game's VMX memset; removable: a card check per store and the line loops -> one fil... | banjo_hand_natives.h |
| 826E1EB8 | Main XThread, 18: unaligned 4x4 product; user's request | banjo_hand_natives.h |
| 826E2048 | Main XThread, 6 [25]: unaligned 4x4 transpose; user's request | banjo_hand_natives.h |
| 827E35D0 | e50 race, XT@827FF688, 61 inside the node copy n_827E5CD0 (2.1 % of the thread), on the reloads after each... | pgr4_hand_audio.h |
| 827E3878 | XT@827FF688, 7 [158]: 1 KB add; removable: a card check per 16-byte store | banjo_hand_natives.h |
| 827E3AC0 | XT@827FF688, 11 [250]: 1 KB multiply-add; removable: a card check per 16-byte store | banjo_hand_natives.h |
| 827E3D10 | e50 race, XT@827FF688, 18 inside n_827E5CD0: a 1 KB gain ramp storing its eight indices to the stack each p... | pgr4_hand_audio.h |
| 827FF840 | XT@827FF688, 78: 1 KB copy behind eight dcbz; removable: a card check per 16-byte store -> one copy and one... | banjo_hand_natives.h |
| 828057D0 | e50 race, XT@827FF688, 19 in its generated function (no copy until this round's localized.txt line): a voic... | pgr4_hand_audio3.h |
| 82805FC0 | e50 race, XT@827FF688, 22 (its in-place symbol), 13 in the position step: 6 on the lwz of the stack word it... | pgr4_hand_audio3.h |
| 8280B878 | e50 race, XT@827FF688, 476 (16.6 % of the thread, 12 % of a core), all in the sample loop: the clamps' fsel... | - |
| 8280C500 | e50 race, XT@827FF688, 13 inside n_827E45A8 (322 in earlier profiles' bulk list): a 1 KB block's finite / /... | pgr4_hand_audio.h |
| 8280F230 | XT@827FF688, 49: 1 KB block clears; removable: eight dcbz128 a block with the base and counter stored to an... | banjo_hand_natives.h |
| 82816A40 | e50 race, XT@827FF688, 31 (its in-place symbol): 22 in its 5 KB clear, the KB address and number stored to... | pgr4_hand_audio3.h |
| 82817EA0 | XT@827FF688, 11: one-pole audio filter; removable: a guard note per float store; the filter chain stays | banjo_hand_natives.h |
| 82818178 | e50 race, XT@827FF688, 30 (its in-place symbol): 9 of the 28 in its 32-sample loop on the eight vector stor... | pgr4_hand_audio2.h |
| 82855030 | Main XThread, 17: 112-byte record update; user's request | banjo_hand_natives.h |
| 828550E8 | Main XThread, 15: record integration step; user's request | banjo_hand_natives.h |
| 828551B8 | Main XThread, 127 (3.3-4.4 % of it in the races): distance constraints; user's request (the estimates' exac... | banjo_hand_natives.h |
| 828CCA40 | XT@828A05F8, 3 [6]: red-black tree iterator step; user's request (pointer chasing) | banjo_hand_natives.h |
| 828D8CA0 | XT@8291DA20, 27 [427]: byte fill; removable: a card check per byte / word store, byte and word loops -> one... | banjo_hand_natives.h |
| 82929768 | XT@8291DA20, 17 [74]: audio deinterleave with a gain ramp; removable: a guard note and card check per float... | banjo_hand_natives.h |

</details>

<details><summary>Ridge Racer 6 (3)</summary>

| Address | What | Code |
|---|---|---|
| 820E33B0 | 4x4 matrix product: both operands stored to the red zone as doublewords and reloaded as vectors (not forwar... | banjo_hand_natives.h |
| 8213EAB0 | vector by a 4x4 matrix: the same red-zone round trip [4 calls in sub_82218290] | banjo_hand_natives.h |
| 82153688 | 4x4 matrix transpose: the same red-zone round trip [7 calls in sub_82218290] | banjo_hand_natives.h |

</details>

<details><summary>Sonic & All-Stars Racing Transformed (5)</summary>

| Address | What | Code |
|---|---|---|
| 82720840 | audio resampler (0.8 %): 20 of 64 samples in the stvlx / stvrx byte loops | - |
| 8279A888 | bounding sphere fit (SlRenderer, 0.6 %): 17 of 57 samples on two msr fpcr a point | - |
| 8286C230 | water simulation step (the hottest, 2.3 %): about 70 of 207 samples in four misaligned vector stores a step | - |
| 82872180 | water table lookup (2nd hottest, 1.9 %): 22 of 143 samples on its two msr fpcr | banjo_hand_natives.h |
| 82C92CC8 | stack cookie check: the equal path writes nothing (r11, cr6 are locals); 73 copies made a real call to it | banjo_hand_natives.h |

</details>

<details><summary>Sonic & SEGA All-Stars Racing (12)</summary>

| Address | What | Code |
|---|---|---|
| 8212EAC0 | ssasr-nx (2026-11-26, the second batch: "10 more hand natives ... on the main game thread"; rc7's console r... | - |
| 8237BE40 | race (out/console_runs/gpu1/rex_profile_race.log, windows 19-38): 6.45 ms a game frame, 62 % of the audio t... | banjo_hand_natives.h |
| 8244F008 | an animation sampler: 0.38 / 0.85 ms; 4 stack reloads forwarded, 6 vector copies | - |
| 824507D8 | an animation sampler: 0.32 ms; 24 stack reloads forwarded (the integers' conversions), 6 vector copies | - |
| 82456A70 | an object's draw preparation: 0.60 / 0.84 ms; its vector copies as bytes | - |
| 82456D90 |  | banjo_hand_natives.h |
| 82468C28 | and the eight tools/ssasr_native_gen.py makes from their copies (app/src/cpu/hot/ssasr_natives.txt has the... | banjo_hand_natives.h |
| 82469D78 | the matrix builder: 0.69 / 1.04 ms (generated code in rc7: a copy now); its vector copies as bytes | - |
| 82508480 | vector state copies: 0.16 ms; 10 vector copies as bytes, 2 stack reloads forwarded | banjo_hand_natives.h |
| 825405D8 | an object update: 0.18 ms; 4 vector copies, 2 stack reloads forwarded | banjo_hand_natives.h |
| 8262A918 | ssasr-nx (2026-11-26): the trail vertex writer (1.14 ms a frame on the main thread in rc7's race; its sampl... | banjo_hand_natives.h |
| 8263C5A0 | a culling loop: 0.25 ms; its vector copies as bytes | - |

</details>

<details><summary>Zuma (2)</summary>

| Address | What | Code |
|---|---|---|
| 82073B70 | hand-written native app/src/cpu/hot/h_82073B70.h (tools/hand_natives.py form) | h_82073B70.h |
| 820E4300 | hand-written native app/src/cpu/hot/h_820E4300.h (tools/hand_natives.py form) | h_820E4300.h |

</details>

<details><summary>Zuma's Revenge! (2)</summary>

| Address | What | Code |
|---|---|---|
| 821C5098 | hand-written native app/src/cpu/hot/h_821C5098.h (tools/hand_natives.py form) | h_821C5098.h |
| 826067D8 | hand-written native app/src/cpu/hot/h_826067D8.h (tools/hand_natives.py form) | h_826067D8.h |

</details>
