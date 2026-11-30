# Oracle trace fields

Status: active
Scope: sonic-rush

The host oracle's output is what every later phase diffs against: a per-tick state trace for the acts, and
the module suites' own event log for the demos, bosses, Special Stages and tours. Both are produced by
`tools/ps1/oracle_run.sh`, which runs every scenario twice and requires byte-identical output
(`ports/SonicRush-ps1/docs/ps1/p01-report.md`).

## Act trace (`build/oracle/acts/<stage>_<chara>.trace`)

One line per simulated tick, written by the replay path of the route tool
(`dreamcast/game/vs/route/vs_route.c`, format in `tools/ps1/oracle_trace.h`):

```
# SRT1 <scenario> <stage> <chara> <rom-sha1>
<tick> <rand> <x> <y> <vx> <vy> <gvel> <anim> <rings> <tension> <angle> <grav> <type> <pf> <pf2> \
       <cam_x> <cam_y> <cam_flags> <objects> <crc8>
```

| Field | Source | Meaning |
|---|---|---|
| `tick` | replay loop | frame index, 1:1 with the route's input record |
| `rand` | `g_dcp_world.rand_seed` | the player module's LCG state before the next draw |
| `x`, `y` | `DcPlayer.x/.y` | 8.8 subpixel position (`>> 8` is the pixel the route records) |
| `vx`, `vy`, `gvel` | `DcPlayer.vel_x/.vel_y/.gnd_vel` | subpixel velocity, ground speed |
| `anim` | `DcPlayer.anim` | current animation id (the player's visible state) |
| `rings`, `tension` | `DcPlayer.rings/.tension` | the two gameplay counters the HUD and boost read |
| `angle`, `grav` | `DcPlayer.angle/.grav_rot` | ground angle and gravity rotation |
| `type` | `DcPlayer.type` | player state byte (the state machine's discriminator) |
| `pf`, `pf2` | `DcPlayer.pf/.pf2` | the flag words the gimmicks, boost and 3D checks read |
| `cam_x`, `cam_y` | `vs_sim_view()` | the camera that follows this player, in 8.8 pixels |
| `cam_flags` | `vs_sim_view()` | the pair's screen position folded into one word |
| `objects` | `objects_model_count()` | live object models the object module would draw |
| `crc8` | trace writer | CRC-32 of the rows since the last multiple of 8 ticks; a reader can verify one block |

8.8 fixed point throughout: positions and velocities are the module's own subpixel values, not pixels, so a
twin that differs by one unit per frame shows on the first divergent line. `crc8` resets at every 8-tick
boundary, so `cmp` of two whole files is the determinism check and `crc8` is the quick block check.

Score, sound events and the object list's *identities* are not in the row: the score is a HUD total the
act replay does not touch, the sound events are the player's `sfx` hook traffic (P10's bus, and its own
trace), and the object identities are the object module's state, which the twin reproduces from the same
converted data. The act row carries the player/camera/counter state that a divergence surfaces in.

## Event traces (`build/oracle/logs/<scenario>.{1,2}.txt`)

The demos, bosses, Special Stages and tours are run by their module suites, whose output is the reference:

| Program | Cases inside | Log |
|---|---|---|
| `dreamcast/game/demo` `host-test` | 4 attract demos, each `N records, M frames played, 0 mismatches` | `logs/demo.*.txt` |
| `dreamcast/game/boss` `host-test` | 8 boss programs (z1x/z2x/z3x/z4x/z6x/z7x/zFx/EX), per-phase events and `checks` | `logs/boss.*.txt` |
| `dreamcast/game/special` `host-test` | 7 Special Stages, quota/emerald assertions | `logs/special.*.txt` |
| `dreamcast/game/menus` `host-test` | menus, flow, Battle Play setup | `logs/tour-flow.*.txt` |
| `dreamcast/game/menus` `story-test` | the story/EXTRA tour flow | `logs/tour-story.*.txt` |

Their event lines are richer than a per-tick row for their domain (boss phase, hit, defeat; Special Stage
quota; demo record index), and the drives are frame-deterministic already (the module's clock is the
simulation step). A twin reproduces the log line for line.

## Regeneration

```bash
cd ports/SonicRush-ps1
tools/ps1/build_oracle_data.sh     # P00 converters: stages, player, objects, sprites (idempotent)
tools/ps1/oracle_run.sh            # 28 acts + 5 suites, each twice, byte-compared
```

`build/oracle/` is regenerable and gitignored; the traces are not committed. A later phase that needs a
frozen reference records the SHA-256 of each file in its report instead.
