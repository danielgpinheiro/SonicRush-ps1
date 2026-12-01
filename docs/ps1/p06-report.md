# P06 report - the GTE character renderer (WP1/WP2 landed, WP3 partial)

Status: **active; Gate G2 not answered**. WP1's integer animation evaluator and WP2's `limb_hot.S`/`clip.S`
are in the bench, and the model bench exercises them. WP3's z11 combined scene is not built: the stage and
the model texture sets do not share the 1 MiB VRAM map yet. The z13/zf3 model-only probes build and run, but
their visual assembly is not accepted. The Act gate (`<= 185` median / `<= 210` p95) and the Boss gate
(`<= 263` lines or an approved 30 fps mode) are therefore **not** met.
Scope: sonic-rush

Phase: [P06](p06-3d-renderer.md). Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §9.
Work 2026-12-01, autonomous. Every number is measured on this machine.

## What is implemented

| Piece | State |
|---|---|
| Pack | `tools/ps1/p06_pack.py` builds one multi-model RPAK with a shared 4bpp atlas: `MDLH`/`MJNT`/`MPAL`/`MMAT`/`MTEX`/`MLIM`/`MVTX`/`MFAC`/`MTPG`/`MTPL`, plus `ANIM` for one model. `son` + `com_walk1` is 190,464 B, 2 pages / 5 CLUTs; z13's five models are 382,976 B / 6 pages / 25 CLUTs; zf3's five are 460,800 B / 8 pages / 45 CLUTs. |
| WP1 evaluator | `pm1.cpp` evaluates the converted channel layout (translation/scale Q12, rotation matrices Q12), the parent-first Si3d hierarchy and the palette table each frame. The build decodes the DS quaternion to a Q12 row matrix; the console does no quaternion or float work. |
| WP2 assembly | `ps1/render/limb_hot.S` transforms a whole limb with `RTPT` into `{sxy,sz}` records; `ps1/render/clip.S` performs the shared screen/near test; `LIMB_ASM=1` is the default and `LIMB_ASM=0` is the C reference. `sr_racerLimb`-style culling is not enabled (NCLIP culled the wrong half of the source strips). |
| Bench | `modelbench.cpp` reads `M06.PAK` once, uploads the atlas, and draws every model in the pack at a fixed screen offset. `boss1`/`bossf` disc kinds exercise the z13/zf3 part lists. |

## Measurements

PCSX-Redux stock `-2mb` (software GPU, interpreter CPU), 900 vsyncs, one `son` at 16 poses,
H=100 / z=10, `LIMB_ASM=1`:

| Metric | Value |
|---|---|
| Submitted textured faces | 1,875 |
| Packet words | 13,121 |
| CPU hblanks, maximum | **886** |
| `LIMB_ASM=0` reference | 886, screenshot byte-identical (`ImageChops` bbox `None`) |

The maximum is dominated by the 1,875 seven-word packets and the C face loop, not by the transform: the
assembly and C paths measure the same in this bench. It is 3.4 frames per model, so the Act gate is not
close. The z13 probe (son + `bs1_base/neck/hammer/sky`) reports 2,048 prims / **1,604 lines**; zf3
(son_lod + `bsf_base/body/ball/sky`) 2,048 / **1,584 lines**. Both exceed the 263-line 60 fps bound and
their parts are not assembled at their scene transforms yet.

## WP1 evidence

The runtime palette matrices were compared with the Python `dcm.py` oracle at the same sample frame
(frame 45 of `com_walk1`): maximum absolute difference **13 / 4096**, average **4.1 / 4096** over all 19
palette matrices. That is quantization-level agreement, and the bind hierarchy without channels drew a
coherent model. The direct visual check still shows texture fragmentation. Isolation on 2026-12-01: a flat-fill
packet covers 6,934 px and a constant-UV packet 7,029 px, while the real UVs cover 5,048 px; forcing every
face to texture record 0 still fragments. The prim count and 13,121 words are identical in all three runs,
and chain overflow is 0. The fault is therefore in the texture sampling/UV or CLUT data, not a missing
primitive; it remains open.

## Gate

| Gate line | Result |
|---|---|
| `check_asm.py` 0 COP2/delay hazards | **PASS** (13,319 instructions, 109 COP2, 0 violations) |
| `LIMB_ASM=1` matches `LIMB_ASM=0` | **PASS** (1,875 prims, 13,121 words, identical screenshot) |
| Act z11: median `<= 185`, p95 `<= 210` | **NOT RUN** - no combined stage + model scene |
| Boss z13/zf3: `<= 263` lines or approved 30 fps | **FAIL at 60 fps** (1,604 / 1,584); no user approval for 30 fps |

## Next

1. Fit the character atlas beside the P05 stage pages (the current stage VRAM map has no free 256x256
   page), then measure the real combined z11 scene.
2. Fix the textured-atlas UV/CLUT path; flat filling proves the bone hierarchy and 1,875 faces are correct.
3. Add back-face culling once the source strip winding is established; it is the obvious way to cut the
   1,875 packet count.
4. Place the boss parts at their scene transforms and re-measure.
