# Pins

Revisions and versions every result of the port depends on. Updated when one changes (last: 2026-11-30, P00).

| What | Value |
|---|---|
| Source checkout (DS decompilation + Dreamcast port) | `/Users/danielpinheiro/Files/Projetos_Infaliveis/Dreamcast/Sonic-Rush-Decomp` = `Wangblows2000/Sonic-Rush-Decomp`; `main` @ `127341e48a92d5ef814cec921516710a13dafbda` (100.00 % matched, the DS reference), `dreamcast-port` @ `6d32489e4030a0be8b9849e1f8a86f9cfa517b59` (the port's gameplay C) |
| Port repository | `ports/SonicRush-ps1`, branch `ps1` created at `5acfd299`; remotes `local-dc` (the checkout above) and `upstream` (`https://github.com/Wangblows2000/Sonic-Rush-Decomp.git`), no `fork` yet |
| SDK (PSYQO) | `third_party/nugget-sonicrush` @ `def3aedeaecc12dd9f879d718c5a564842907a6e` (upstream `pcsx-redux/nugget` `main`, 2026-12-23), reached from the port as `../SonicRush_nugget`; the PS1 makefile includes `../SonicRush_nugget/psyqo/psyqo.mk`. The shared `third_party/nugget` (`af7518f2`, dirty submodules and untracked `third_party/uC-sdk/`) is **not** this port's pin and was left untouched |
| PSXZAM | `third_party/psxzam` @ `ee6f7ea` |
| MIPS compiler | `mipsel-none-elf-gcc` 16.2.0 (`/opt/homebrew/bin`) |
| Host compiler | Homebrew `clang` 23.1.3 (`/opt/homebrew/opt/llvm/bin/clang`); `/usr/bin/clang` also present — P01's host oracle must record which one it builds with |
| Python | 3.15.0, standard library only |
| Host | macOS 27.2.1, arm64 |
| Emulator (interactive) | stock `/Applications/PCSX-Redux.app`, binary reports version `e3e051ca` (changeset `e3e051caf7dfc4ca6eb4d309169d7df71ff35bb5`; the bundle carries no `CFBundleShortVersionString`); source checkout `emu/pcsx-redux` @ `e7262118`. Instance `../pcsx-redux-sonicrush` = `emu/pcsx-redux-sonicrush`, GDB **3341**, web **8101**, `-2mb`, OpenBIOS `emu/pcsx-redux-16mb/openbios.bin` |
| OpenBIOS image | `emu/pcsx-redux-16mb/openbios.bin`, SHA-256 `713ea2aed5860628…` |
| Retail BIOS | `data/bios/SCPH101.BIN`, SHA-256 `aca9cbfa974b9336…` |
| Second emulator | `/Applications/DuckStation.app` `0.1-12490-gd38183754` (source checkout `emu/duckstation` @ `bb4e9ac5`); one instance at a time, `pgrep -x DuckStation` first, muted, own PID only |
| Disc tools | `third_party/mkpsxiso-2.30-Darwin/bin/mkpsxiso` 2.30, SHA-256 `7ec6f2b296796fe3…`; `third_party/psxavenc` @ `f6757f8` (`v0.3.1-3-gf6757f8`) |
| Game data (EUR `ASCP` rev 0) | the user's ROM at `data/0185 - Sonic Rush (E)(Wet 'N' Wild)/0185 - Sonic Rush (E)(Wet 'N' Wild).nds` — 67,108,864 B, SHA-1 `52e5024efcf7617a820fa23789b37e5168c3c4fc`, header title `SONIC RUSH`, game code `ASCP`; shim `../SonicRush_ROM` |
| ROM file system | 2,247 FAT entries; the 2,245 FNT-named files total 61,197,519 B (fids 0 and 1 are unnamed — 671,296 B and 365,504 B — and are covered by the whole-ROM SHA-1). Hashes only: `tools/ps1/rom_manifest.txt`, written by `tools/ps1/manifest.py`, checked by `tools/ps1/check_rom.sh` |
| Workspace checks | `tools/shim.sh --check`, `python3 tools/check_docs.py`, `python3 tools/rewrite_refs.py --check` (workspace root) |

## Updates

2026-12-23: psyqo `7210b4da` → `def3aede` (588 commits), Dreamcast port `5acfd299` → `6d32489e` (one commit); the
decompilation had nothing new.

- The Dreamcast changes came in as a plain commit, **not as a git merge**: `dist/windows/SonicRushDC-Windows.zip` of
  `6d32489e` holds runs of ROM bytes, which must not enter this repository's history. Base of the next update: `6d32489e`.
- By hand for the PS1: the player's quarter turn in the arenas of bosses 2 to 4, Altitude Limit's camera, Blaze's boss
  colours (REG-141), the defeat's lines and flashes (REG-142), the character select's white base (REG-143).
- From psyqo: notes that start right after another one (REG-140) and a faster CD sector transfer, both also in the
  port's own drivers. Neither can be seen in an emulator (the loads take as long as before there); not tried on a console.
- Room: release 15,848 B under the overlay slot (18,028 before); the debug build's pool is 348 KiB (352 before).
- Speed: 28 acts and 16 bosses as before, but the fixed key presses of the tests meet the acts one frame later, so in
  z41 and z61 the player dies at other moments. With the presses one frame later the old numbers come back exactly.

## Notes

- **`mkpsxiso` hash.** The P00 brief named `mkpsxiso` 2.30 at `faed944`; that object does not exist in
  `third_party/mkpsxiso` (its `v2.30` tag is `b6f9a25c`, and the checkout is 9 commits past it at `a6b11ea`). The
  recorded pin is therefore the 2.30 release bundle the builds actually use, and no shared toolchain was changed to
  make a hash match.
- **Two SDK checkouts on purpose.** `third_party/nugget-sonicrush` gives this port the latest PSYQO the user chose
  without disturbing the other ports' shared `third_party/nugget`. Anything in a PS1 makefile that resolves `../nugget`
  instead of `../SonicRush_nugget` is a bug.
- **Hook.** `git config core.hooksPath` is repository-local `.githooks` (no global or system `core.hooksPath` exists on
  this machine, so nothing is shadowed); `.githooks/pre-commit` runs `tools/ps1/check_no_rom_data.py`.
