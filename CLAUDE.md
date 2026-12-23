# CLAUDE.md — resume protocol (read first, every session)

This checkout is branch **`ps1`**: Sonic Rush on the stock PlayStation 1. The decompilation and Dreamcast-port
resume protocols this repository inherited do not apply here; `AGENTS.md` opens with the PS1 branch override.

## 1. Read, in this order

1. Workspace rules `PS1/AGENTS.md` (stock 2 MiB budget, emulator discipline, disk hygiene, regression suite).
2. This repository's `AGENTS.md` — the PS1 override at the top, then the inherited DS guide as reference.
3. The plan of record `PS1/docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §1–§8.
4. The phase index `PS1/docs/ports/sonic-rush/execution/README.md`: its State column is the only phase-state
   authority. Open the first brief whose state is not done and whose prerequisites are done; its work packages
   are the task list.

## 2. Repository state

```sh
git status                 # another session may have uncommitted work: keep it
git log --oneline -10
```

Pins (source branches, SDK, compilers, emulators) live in `docs/ps1/pins.md`. The SDK is the port-specific clone
`third_party/nugget-sonicrush`, reached as `../SonicRush_nugget`. Build commands arrive with `P03`; do not invent
them before that brief establishes them.

## 3. Rules that still apply on this branch

- **1:1 Dreamcast fidelity, zero placeholders**: always link real `dreamcast/game/` C99 modules behind thin integer PS1 adapters — never invent stub objects, text HUDs, or single-anim placeholders. Follow the P04–P09 hardware/rendering checklist in `AGENTS.md` (3D quad winding + 2-tri `NCLIP`, `DCA_CF_ROT_MATRIX` + `hookModelSpeed` + last-frame snap, `StageObj_LoadModelSimple` semi-transparent 3D effects, `<=254/255` UV wrap limit, 64 distinct OAM OT buckets, `STP=0x8000` on semi-trans CLUTs, streamed `MTPG/MTPL` VRAM tails, `CHRE`/`CHRO` out of Scratchpad).
- **Mandatory visual verification on `SCPH-101` DuckStation**: inspect real captured frames side-by-side against Dreamcast for every visual feature/fix — logs alone never close a phase.
- No ROM, asset or converted bytes in Git; the pre-commit hook enforces it.
- No runtime asset decoding: everything converts offline in `tools/ps1/rushconv`.
- 2 MiB retail budget always; frame skip is not a performance strategy; `0` COP1 FPU instructions, `0` soft-float helpers, `0` COP2 hazards.
- Report each phase in `docs/ps1/pNN-report.md`, then delete the run's dumps, captures and emulator state.

## 4. Regression tests

`docs/ps1/REGRESSIONS.md` lists every bug found so far (REG-nnn) with its cause, its fix and its test.

```sh
make -C ps1 test        # fast: build, data and unit checks on this computer, under a minute
make -C ps1 test-full   # the same plus the host suites and every emulator scenario, about 13 minutes
python3 tools/ps1/regress.py full -k REG_031    # one entry
```

- Before changing a subsystem, read its entries in the list: most bugs that came back did so through a change elsewhere.
- Run the fast suite before every commit, and the full one before saying that a feature is done.
- Every new bug gets an entry and a test in the same commit as the fix. The test must fail before the fix and pass after it.
- Never edit, weaken, skip or delete a test, or change `tests/ps1/emu/baseline.json`, to get a pass without asking the user.
- `KNOWN` = the test of an open bug; it fails as expected. When it passes, turn it into a normal test and update the entry.
- `NOT RUN` is never a pass: say it in the report. Checks by hand: `docs/ps1/regression-manual.md`.
