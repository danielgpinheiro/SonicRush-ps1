# P00 report — repository, pins, EUR ROM manifest, shims, emulator instance

Status: done (2026-11-30)
Scope: sonic-rush

Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §9 · brief:
`docs/ports/sonic-rush/execution/p00-repo-pins-and-data.md` · pins: [`pins.md`](pins.md) ·
shared contract: `docs/ports/implementation/README.md`. No PS1 executable exists yet, so no emulator run or build
belongs to this phase.

## Pins (full table in `pins.md`)

| What | Value |
|---|---|
| Source checkout | `/Users/danielpinheiro/Files/Projetos_Infaliveis/Dreamcast/Sonic-Rush-Decomp` = `Wangblows2000/Sonic-Rush-Decomp`: `dreamcast-port` `5acfd299267176b8abf6d82ff1bb42957758cb9c`, `main` `127341e48a92d5ef814cec921516710a13dafbda` |
| Port repository | `ports/SonicRush-ps1`, branch `ps1` at `5acfd299`; remotes `local-dc`, `upstream`; **no `fork`, nothing committed or pushed** |
| SDK | `third_party/nugget-sonicrush` `7210b4da5121e82feb2c3c3fee8ae190ff8cf8ee` (upstream `main`), shim `../SonicRush_nugget` |
| Shared SDK untouched | `third_party/nugget` `af7518f27df8f0237b959a5ddd955dfd2b629a6b`, same dirty submodules (`libcester`, `psxlua`, `xmake-psx`) and untracked `third_party/uC-sdk/` before and after |
| ROM | 67,108,864 B · SHA-1 `52e5024efcf7617a820fa23789b37e5168c3c4fc` · title `SONIC RUSH` · code `ASCP` |
| Toolchain | `mipsel-none-elf-gcc` 16.2.0; Homebrew `clang` 23.1.3; Python 3.15.0; macOS 27.2.1 arm64 |
| Emulator | stock PCSX-Redux app `e3e051ca` (bundle reports no version string); source `emu/pcsx-redux` `e7262118`; instance `emu/pcsx-redux-sonicrush`, GDB 3341 / web 8101, empty |

## Commands that really ran

```bash
# repository
git clone /Users/…/Dreamcast/Sonic-Rush-Decomp ports/SonicRush-ps1
git -C ports/SonicRush-ps1 remote rename origin local-dc
git -C ports/SonicRush-ps1 remote add upstream https://github.com/Wangblows2000/Sonic-Rush-Decomp.git
git -C ports/SonicRush-ps1 switch -c ps1            # at 5acfd299
git -C ports/SonicRush-ps1 branch main 127341e4     # local branch so the DS pin survives without local-dc
mkdir -p ps1/{platform,render,audio,save,debug,overlays} tools/ps1/rushconv docs/ps1 tests/ps1
git clone https://github.com/pcsx-redux/nugget.git third_party/nugget-sonicrush
git -C third_party/nugget-sonicrush checkout 7210b4da…

# shims and relay
printf 'SonicRush_ROM\tdata/0185 - …/*.nds\nSonicRush_nugget\tthird_party/nugget-sonicrush\npcsx-redux-sonicrush\temu/pcsx-redux-sonicrush\tinstance\n' >> tools/workspace_links.txt
tools/shim.sh && tools/shim.sh --check
cp ports/TMC-ps1/tools/ps1/{gdbw,gdbrelay.py} ports/SonicRush-ps1/tools/ps1/ && cmp …

# ROM tools
python3 tools/ps1/manifest.py ../SonicRush_ROM                  # writes tools/ps1/rom_manifest.txt
python3 tools/ps1/manifest.py ../SonicRush_ROM --output /tmp/sonic-rush-rom-manifest.txt && cmp tools/ps1/rom_manifest.txt /tmp/…
tools/ps1/check_rom.sh ../SonicRush_ROM
python3 -m unittest discover -s tests/ps1 -v

# hook
chmod +x .githooks/pre-commit && git config core.hooksPath .githooks
tools/ps1/check_no_rom_data.py --staged --rom ../SonicRush_ROM

# workspace
tools/shim.sh --check && python3 tools/check_docs.py && python3 tools/rewrite_refs.py --check
```

Port collision search before claiming the emulator ports:
`rg -n -w '3341|8101' ports/*/tools tools tests --glob '*.sh' --glob '*.py' --glob '*.json' --glob '*.cc' --glob '*.cpp' --glob '*.h' --glob '*.hh'` → no hits;
`lsof -nP -iTCP:3341 -iTCP:8101 -sTCP:LISTEN` → none (exit 1).

## Exit gate

| Line | Result | Evidence |
|---|---|---|
| Branch `ps1`, HEAD from `5acfd299`, source `main`/`dreamcast-port` retained, remotes only `local-dc`/`upstream` | **PASS** | `git branch --show-current` = `ps1`; `git rev-parse HEAD` = `5acfd2992671…`; `show-ref` = `dreamcast-port` and `ps1` at `5acfd299`, `main` at `127341e4`; `git remote` lists `local-dc`, `upstream` |
| `third_party/nugget-sonicrush` at `7210b4da…`; shared `third_party/nugget` unchanged | **PASS** | `rev-parse` of the clone = `7210b4da5121e82feb2c3c3fee8ae190ff8cf8ee`; shared checkout still `af7518f2` with the same three modified submodules and untracked `third_party/uC-sdk/` |
| Manifest reproducible byte-for-byte | **PASS** | second run to `/tmp` then `cmp` → identical; 2,245 lines |
| `check_rom.sh` full match, exit 0 | **PASS** | `2,245 / 2,245 files verified (0 missing, 0 mismatched)`, exit 0 |
| Wrong ROM exits 2 | **PASS** | one flipped byte at `0x1000`: `not the supported ROM: SHA-1 fb7ce316… != 52e5024e…`, exit 2; missing path exits 2; a malformed manifest exits 2 (`check_rom: …:1: expected fid\|path\|size\|sha256, got 1 fields`) |
| `python3 -m unittest discover -s tests/ps1 -v` passes, incl. the 16-byte positive and 15-byte negative cases | **PASS** | 17 tests, OK, 1.1 s: 16-byte binary run rejected (exit 1), 15-byte run allowed, 64-byte text run rejected, 63-byte text run allowed, `.narc`/`.BAC` rejected, hash-text allowed, missing/wrong ROM fail closed (exit 2), the real hook blocks then allows a commit, the real checkout's index byte-identical afterwards |
| `core.hooksPath` = `.githooks`, hook calls the guard, no global hook shadowed | **PASS** | `git config --get core.hooksPath` = `.githooks`; no global or system `core.hooksPath` and no `.git/hooks/pre-commit` existed, so nothing needed chaining |
| `tools/shim.sh --check`, `check_docs.py`, `rewrite_refs.py --check` exit 0; shims resolve | **PASS** | `shim: 216 links OK`; `check_docs: OK (79 numbered documents, 55 indexes, shims intact)`; `rewrite_refs: 0 file(s) to rewrite`; `ports/SonicRush_ROM` → the EUR `.nds`, `ports/SonicRush_nugget` → the clone, `ports/pcsx-redux-sonicrush` → the empty instance (0 entries) |
| No ROM/extracted file in the tree | **PASS** | `git ls-files` has no `.nds/.srl/.narc/.sdat/.nsbmd/.bac/.pak/.ovl/.xa/.srb`; `git status --short` shows only `.gitignore`, `AGENTS.md`, `CLAUDE.md`, `.githooks/`, `docs/ps1/`, `tests/ps1/`, `tools/ps1/` |
| No emulator or PS1 build | **NOT RUN (by design)** | P00 creates no executable; PCSX-Redux and DuckStation were never launched |

## ROM evidence

- Header: title `SONIC RUSH`, game code `ASCP`, size 67,108,864 B, SHA-1 `52e5024efcf7617a820fa23789b37e5168c3c4fc`.
- NitroFS: 2,247 FAT entries; **2,245 FNT-named files = 61,197,519 B** (matches the master plan's census). Fids 0
  and 1 are unnamed — 671,296 B and 365,504 B — and are covered by the whole-ROM SHA-1 rather than manifest rows.
- `tools/ps1/rom_manifest.txt`: one `fid|path|size|sha256` line per named file in file-ID order (first entry
  `2|/act/ac_dec_algae.bac|572|dbf6f805…`, last `2246|/talk/talk_demo_zone_son7_spa.btk|1120|078d6ec4…`), 2,245
  lines, hashes only. Generation 0.16 s; check 0.2 s.
- Parsing reuses the clone's `tools/ndslib/rom.py` (`Rom.load`, `Rom.header`, `Rom.files`, `Rom.data`), as required.

## Decisions taken

1. **SDK pin is a separate clone.** `third_party/nugget-sonicrush` at upstream `main` `7210b4da` gives the port the
   latest PSYQO the user chose without moving the shared `third_party/nugget` pin; the port reaches it as
   `../SonicRush_nugget`, and P03's makefile line was corrected to include
   `../SonicRush_nugget/psyqo/psyqo.mk`. Master §1, D1, the execution index and P03 now carry that pin; §2.1 keeps
   `8a116567` as the dated survey-time workspace snapshot.
2. **`mkpsxiso` pin recorded from what is on disk.** The brief's `faed944` does not exist in `third_party/mkpsxiso`
   (the `v2.30` tag is `b6f9a25c`, the checkout `v2.30-9-ga6b11ea`); the pin is the 2.30 Darwin bundle the builds use
   (`7ec6f2b2…`), and no shared toolchain was changed to force a match.
3. **Guard scope: staged changes, two thresholds.** Scanning the whole index found 1,137 "ROM runs" in inherited
   `config/` hex and symbol tables — all printable-ASCII text matching the ROM's header/FAT/string areas. The guard now
   checks only the files a commit stages (`git diff --cached --diff-filter=ACMR`) and applies the brief's 16-byte run
   rule to **binary** blobs, where converted game data lives; a **text** blob (no NUL, ≤ 2 % non-printable) needs a
   64-byte run, so only bulk text counts. Measured: 0 hits at 64 bytes across the 20.7 MB of text in the tree, and 0
   at 16 bytes for the code the phase adds. The extension rule applies to every staged path regardless. The
   `>2 distinct bytes` filter and the index/extend algorithm follow `ports/TMC-ps1/tools/ps1/rom_holes.py`. Cost:
   1.3 s for a text-only change (64-byte ROM index), ~2.5 s when a binary blob is staged too (both indexes).
4. **`check_rom.sh` delegates to `check_rom.py`.** The documented entry point stays a shell script; the comparison
   logic is importable and unit-tested, and it shares the pin constants with `manifest.py` instead of duplicating
   them.
5. **Local `main` branch.** The clone's `main` existed only as `local-dc/main`; it is now also a local branch at
   `127341e4`, so the DS reference pin survives even if the Dreamcast checkout moves.

## Cleanup

- Nothing run by this phase left output: no emulator instance state (the instance was created empty and stays empty),
  no build tree, no shadow, no worktree, no disc, no capture. `/tmp` scratch files (`sonic-rush-rom-manifest.txt`, the
  wrong-ROM copy, the malformed manifest) were deleted.
- `__pycache__` directories left by the unit tests were removed after the run.

## Next

P01 (host oracle) and P03 (psyqo skeleton) may run in parallel; P02 needs P01. The port tree is uncommitted work in
progress — P00 does not commit or publish, and no `fork` remote exists yet.
