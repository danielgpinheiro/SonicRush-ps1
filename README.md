# Sonic Rush — PlayStation port (`ps1` branch)

This branch is a port of *Sonic Rush* to the **unmodified Sony PlayStation**, made on top of the Dreamcast port and the
decompilation described below. To build and play it: **[PlayStation port](#playstation-port-this-fork)**.

# Sonic Rush — native Sega Dreamcast port (`dreamcast-port` branch)

<img width="800" height="800" alt="boxart" src="https://github.com/user-attachments/assets/649b1bfb-05d9-4ff0-b498-ed6ef0de8ff0" />
<img width="400" height="280" alt="sheet1" src="https://github.com/user-attachments/assets/95e05d08-337f-4462-a840-d29d4b755aa8" />
<img width="400" height="280" alt="sheet2" src="https://github.com/user-attachments/assets/8bfe2bb6-8e22-452e-b32f-4d28b75c9fd9" />

**Do be aware; this is all vibeslop. If you do not agree with the usage of AI, move along.**

This branch adds a native Dreamcast port of *Sonic Rush* (EUR) to the
[matching decompilation](https://github.com/Wangblows2000/Sonic-Rush-Decomp)
on `main`. The game logic is the decompiled C, translated to run directly on
KallistiOS: no DS emulator or compatibility layer. Both DS screens are combined
into one 640×480 4:3 view.

The repository contains **no game code from the ROM, no assets and no ROM
data**. Every asset is converted from your own legally dumped ROM.

## Build a disc

<img width="619" height="704" alt="RUSHDISC" src="https://github.com/user-attachments/assets/ac24a80c-ad36-483a-a77c-8ecf7d891029" />



**Windows 10 / 11:** download [`dist/windows/SonicRushDC-Windows.zip`](dist/windows/SonicRushDC-Windows.zip)
(the "Download raw file" button on GitHub), unzip it, double-click
`SonicRushDC.exe`, choose your ROM and press **Make my Dreamcast disc!** About five minutes later
`SonicRushDC.cdi` is in the folder *Your Dreamcast disc*. Nothing to install (it brings its own
Python and tools); instructions in the zip's `README.txt`. To build the zip:
`sh tools/dreamcast/winkit/make_winkit.sh`.

**Linux / WSL:** the kit: `tools/dreamcast/kit/make_kit.sh` packs the
Dreamcast program and the converters (no game data) into `srdc_kit.zip`; on
any Linux or WSL machine, `sh make_disc.sh <your rom.nds>` inside the
unpacked kit writes `out/srdc.cdi` (about 3 minutes). Step-by-step
instructions, including Windows/WSL: [tools/dreamcast/kit/README.txt](tools/dreamcast/kit/README.txt).

Building from this repository (toolchain, converters, test discs):
[docs/dreamcast/BUILD.md](docs/dreamcast/BUILD.md).

Supported ROM: Sonic Rush (Europe) `ASCP` rev 0, SHA-1
`52e5024efcf7617a820fa23789b37e5168c3c4fc`.

## State of the port

The whole game runs in the Flycast emulator: title intro and menus, zone map,
Sonic, Blaze and Extra stories with every act, boss, special stage, cutscene,
ending and staff roll, time attack and VMU saves, at 59.9–60 fps. Differences from the DS and known
issues: [docs/dreamcast/KNOWN-ISSUES.md](docs/dreamcast/KNOWN-ISSUES.md).
Port documentation index: [docs/dreamcast/README.md](docs/dreamcast/README.md).

Controls: analog/D-pad move, A jump, B trick, X boost, Y alternate, right/left
trigger = DS R/L, Start pause. Special stages show the Dreamcast button for
each Trick Spring step.

## The decompilation underneath

The DS decompilation on this branch is the same as on `main`: the EUR ROM
rebuilds byte for byte from C, 100 % of ARM9 code matched
([STATUS.md](STATUS.md), open work in [PLAN.md](PLAN.md), setup in
[INSTALL.md](INSTALL.md), full guide in [AGENTS.md](AGENTS.md)).

<!-- dashboard:start -->

_Verified progress, updated 2026-11-23 08:13:22Z ([full dashboard](docs/progress/dashboard.md))._

| Module | Matched code | Bytes | Functions | Remaining |
| ------ | ------------ | ----- | --------- | --------- |
| main | `████████████████████` 100.00% | 449,566 / 449,566 | 2,872 / 2,872 | 0 |
| itcm | `████████████████████` 100.00% | 2,064 / 2,064 | 14 / 14 | 0 |
| ov000 | `████████████████████` 100.00% | 642,724 / 642,724 | 2,799 / 2,799 | 0 |
| ov001 | `████████████████████` 100.00% | 328,118 / 328,118 | 1,723 / 1,723 | 0 |
| **ARM9 total** | `████████████████████` 100.00% | 1,422,472 / 1,422,472 | 7,408 / 7,408 | 0 |

- ROM SHA-1 (`build/eur/rush_eur.sha1.ok`): **OK** — last OK 2026-11-23 08:10:52Z
- GNU relink (`build/eur/reports/gnu_relink.json`): **OK (11/11 sections)** — 2026-11-23 08:11:29Z
- objdiff report: `build/eur/report.json` — 2026-11-23 08:11:31Z

<!-- dashboard:end -->

## Layout

```
dreamcast/game/    the port: engine (KOS platform, render, audio, input, loading),
                   player, objects, camera, zonefx, boss, special, cutscene, menus,
                   ui, demo, save, sound, model; build_disc.sh, Makefile
dreamcast/foundation/  first hardware test disc (KOS boot, PVR, AICA, maple)
tools/dreamcast/   asset converters (stages, sprites, models, audio), mkpak.py, kit/
docs/dreamcast/    port documentation
config/ src/ include/ tools/ docs/   the DS decompilation (see main)
extract/           your ROM + extracted files (gitignored)
build/             all build output, converted assets and discs (gitignored)
```

## Acknowledgements

Decompilation architecture informed by [zeldaret/ph](https://github.com/zeldaret/ph),
[pret/pokediamond](https://github.com/pret/pokediamond),
[tangosdev/sm64ds-decomp](https://github.com/tangosdev/sm64ds-decomp),
[XorTroll/mkds-re](https://github.com/XorTroll/mkds-re),
[mariopartyrd/mariopartyDS](https://github.com/mariopartyrd/mariopartyDS) and
[RushRE/SonicRushAdventure-Decomp](https://github.com/RushRE/SonicRushAdventure-Decomp).
Dreamcast side: [KallistiOS](https://github.com/KallistiOS/KallistiOS),
[img4dc/cdi4dc](https://github.com/Kazade/img4dc), [Flycast](https://github.com/flyinghead/flycast) for testing.
Hardware reference: [GBATEK](https://problemkaputt.de/gbatek.htm).


## PlayStation port (this fork)

The whole game on an unmodified PlayStation (2 MB RAM): every zone, boss, Special Stage and cutscene with Sonic and
Blaze, Time Attack, two-player Battle Play in split screen or against the computer, memory-card saves, vibration, and
the music streamed from the disc. It was tested on DuckStation and PCSX-Redux, and has not been verified on a real
console yet.

No disc image is distributed: you build it from your own dump of the European game with one script.

### Compile it

1. Install the tools: `mipsel-none-elf-gcc`, [mkpsxiso](https://github.com/Lameguy64/mkpsxiso) 2.30,
   [psxavenc](https://codeberg.org/WonderfulToolchain/psxavenc), Python 3 with NumPy and Pillow, a C compiler, `make`
   and `git`.
2. Get the code, with [nugget](https://github.com/pcsx-redux/nugget) (the psyqo SDK) beside it:

   ```bash
   mkdir sonicrush-ps1 && cd sonicrush-ps1
   git clone -b ps1 --single-branch https://github.com/danielgpinheiro/SonicRush-ps1.git SonicRush-ps1
   git clone https://github.com/pcsx-redux/nugget.git nugget
   git -C nugget checkout def3aedeaecc12dd9f879d718c5a564842907a6e
   cd SonicRush-ps1
   ```

3. Build the disc from your ROM (Sonic Rush, Europe, SHA-1 `52e5024efcf7617a820fa23789b37e5168c3c4fc`):

   ```bash
   SR_ROM=/path/to/sonic_rush_eur.nds tools/ps1/build_disc.sh
   ```

4. Open `build/ps1/disc/SonicRush.cue` in an emulator.

The full guide has the versions, the options, running it, and troubleshooting:
**[Build Sonic Rush for PlayStation yourself](docs/ps1/build.md)**.

### PlayStation credits

- **Original game:** *Sonic Rush* (Nintendo DS, 2005) by Dimps and Sonic Team, published by Sega. The game, its characters,
  music, art and trademarks belong to Sega and their respective owners.
- **Decompilation and Dreamcast port:**
  [Wangblows2000/Sonic-Rush-Decomp](https://github.com/Wangblows2000/Sonic-Rush-Decomp), whose game code and converters
  this port is built on, and the projects thanked above.
- **PlayStation port:** [danielgpinheiro](https://github.com/danielgpinheiro).
- **psyqo, nugget and PCSX-Redux:** the [PCSX-Redux authors](https://github.com/grumpycoders/pcsx-redux);
  **EASTL / EABase:** Electronic Arts.
- **PS1 driver reference:** [spicyjpeg](https://github.com/spicyjpeg),
  [ps1-bare-metal](https://github.com/spicyjpeg/ps1-bare-metal).
- **Disc and audio tools:** [Lameguy64](https://github.com/Lameguy64) and contributors (mkpsxiso); Ben “GreaseMonkey” Russell
  and Adrian “asie” Siekierka (psxavenc).
- **Hardware documentation:** Martin “nocash” Korth and contributors to [psx-spx](https://psx-spx.consoledev.net/).

This is a non-commercial fan project, not affiliated with or endorsed by Sega, Nintendo or Sony. Do not sell it, and do
not share the discs you build: they contain the game's data.
