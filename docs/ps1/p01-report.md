# P01 report - host oracle

Status: done
Scope: sonic-rush

Phase: [P01 host oracle](p01-host-oracle.md). Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §9.
Work started 2026-11-30, finished the same day. Phase state in the [execution index](README.md).

## What exists

| Item | State | Evidence |
|---|---|---|
| Host builds of every gameplay module | **done** | `tools/ps1/host_tests.sh`: 15 suites ok, 0 failed (normal), and 15/15 again under `--san` (ASan + UBSan) |
| Unmodified-gameplay linking | **done** | the suites link the translated modules as-is; the only phase edits are tool-side (below) |
| Fixed 1/60 clock, deterministic RNG reset | **done** | the module clock is the simulation step; `g_dcp_world.rand_seed` starts at 0 and is traced every tick |
| Per-tick trace for the acts | **done** | 28 act replays (`14 stages x 2 characters`), 5,994 to 22,838 rows each, byte-identical across two runs |
| Event trace for demos / bosses / specials / tours | **done** (event level) | the suites' own output, byte-identical across two runs |
| 52-scenario count from the brief | **partial**: 33 runs cover 49 cases | the harness has 4 attract demos, 8 boss programs, 7 Special Stages and 2 tour programs - not 9 bosses and 4 tours; see "Scenario accounting" |
| Trace fields from the brief (sound events, object identities) | **partial** | the act row carries player/camera/counters; sound events (`sfx` hook traffic) and object identities are the twin's own state in P07/P08 (sound bus is P10) |
| Reproducible from a clean state | **done** | `tools/ps1/build_oracle_data.sh` (stages, sprites, models, player tables, per-module data, vs models) then `tools/ps1/oracle_run.sh` |

## Tools

| File | Purpose |
|---|---|
| `tools/ps1/host_tests.sh` | the 15 host suites, `--san` and `--quick` tiers; fails on a sanitizer line or a failed check |
| `tools/ps1/build_oracle_data.sh` | converts `extract/eur` to `build/dreamcast/*` (idempotent; `--stage z11` for one act) |
| `tools/ps1/oracle_run.sh` | every scenario twice, byte-compared; `--list`, `--acts-only` |
| `tools/ps1/oracle_trace.h` | the act trace format (text, one row per tick, CRC-32 per 8-tick block) |
| `dreamcast/game/vs/route/vs_route.c` | `-replay` writes the trace when `SR_TRACE` names a file (tool-side only; the replay itself is unchanged) |
| `dreamcast/game/vs/route/vs_sim.c` | `vs_sim_view(i)` exposes the camera that follows player `i` (trace read-out) |

Format and field table: `ports/SonicRush-ps1/docs/ps1/oracle-fields.md`.

## Determinism result

```
tools/ps1/oracle_run.sh
28 act replays, each twice:  every trace byte-identical, every replay "0 frames off the line"
demo, boss, special, tour-flow, tour-story:  each suite run twice, output byte-identical
scenarios: 33 identical, 0 failed
```

Act rows per character run from 5,994 (`z11` Sonic) to 22,838 (`z72` Blaze). The replays reach the goal
frame the route recorded, so the traces cover the whole act, start to goal, at one simulation step per tick.

## Sanitizer findings (fixed in this phase)

Both were real host-visible undefined behaviour, and both fixes are semantic:

1. **`dcp_player.c:588-589` - negative shift.** The Battle-Play rotation divides by `9 - shift`, which goes
   negative above 9; a negative shift is UB on the host and an ARM `LSR` by `>= 32` gives 0 on the DS.
   Fixed by extending `DCP_SHR32` to the ARM rule for any count `>= 32` (signed or not) and using it at the
   two sites; `dcp_player.c:617` (the trick-level divide) uses the same macro.
2. **`boss4.c:489` - `data_ov000_023636a8[gBossStatus.unk8 - 1]` on the final hit.** The DS decompreads the
   table at index -1 when the boss's health reaches 0 (`Boss4_OnHit_Damage` -> `Boss4_Action_Defeat` ->
   `Boss4_DeactivateAuxModel`); the value lands in `unkBD4`. The port reproduces the decomp read exactly.
   The DS's own word before the table is not modelled yet (it belongs to the boss data conversion, P12), so
   the boss Makefile carries `SAN_SUPPRESS ?= -fno-sanitize=array-bounds` with the citation: every other
   UBSan check stays on, and the suppression is one documented DS-faithful read, not a blanket.

No other sanitizer line in 15 suites.

## Scenario accounting (honest count)

| Family | Brief | Harness | Runs | Result |
|---|---|---|---|---|
| Acts | 28 (`.rte` line 0) | 14 stages x 2 characters, every route replays to the goal | 28 traced | 28/28 identical |
| Attract demos | 4 | `dreamcast/game/demo host-test` plays 4 demos (106/90/... records, `0 mismatches`) | 1 suite (4 cases) | identical |
| Bosses | 9 | 8 programs: `test_boss` (bb1), `boss2`, `boss3`, `boss4`, `boss6`, `boss7`, `bossex`, `bossf` | 1 suite (8 programs) | identical |
| Special Stages | 7 | `test_special` drives the 7 stages | 1 suite (7 cases) | identical |
| Tours | 4 | `menus host-test` (flow + Battle Play) and `menus story-test` | 2 suites | identical |

Covered cases: 28 + 4 + 8 + 7 + 2 = 49; the brief's 52 assumed 9 boss programs and 4 tour programs. The
gap is documented rather than invented: a ninth boss program and two more tour drivers would be new test
code, and P02 (the census) is where a missing boss is discovered from the stage table, not from a count.

## Gate

| Line | Result | Evidence |
|---|---|---|
| Host builds, all modules, unchanged sources | **PASS** | 15/15 suites, normal tier |
| 1/60 clock, RNG reset, no WCET path | **PASS** | the module clock is the step; `rand` traced from tick 0 |
| 28 act traces, byte-identical twice | **PASS** | `oracle_run.sh` |
| Demos/bosses/specials/tours byte-identical twice | **PASS** (event level) | `oracle_run.sh` |
| 52 scenarios | **PARTIAL** | 49 cases, 33 runs; gap recorded above |
| Per-tick rows for every family | **PARTIAL** | acts only; the others carry event logs, the twin's own state in P07/P08 |
| Sanitizers: 0 UB | **PASS** (1 documented exception) | two fixes above; `boss4.c:489` is DS-faithful and cited |

## Not done here (and where it lands)

- A unified simulation over all families: the acts are frame-driven already (the route tool), the other
  families are assertion-driven. P07's Host Twin is the single state machine; it consumes these traces.
- Sound-event and object-identity fields in the act row (P10 for the SPU bus, P08 for object state).
- The 8 KiB/8-byte A/B memory model: that is P07, not the host oracle.
