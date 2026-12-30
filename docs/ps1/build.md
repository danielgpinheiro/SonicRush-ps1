# Build Sonic Rush for PlayStation yourself

*Back to the [project README](../../README.md). Looking for the Dreamcast version? See the
[Dreamcast build guide](../dreamcast/BUILD.md).*

> **You supply your own ROM.** This repository contains no Sonic Rush ROM, no converted PlayStation assets, no disc
> image and no Sony licence data, and none of them are distributed. You build the disc on your own computer, from your
> own dump of the game. The disc you build contains the game's data: do not share it or sell it.

## What you get

The whole game on an **unmodified PlayStation** (2 MB RAM):

- all seven zones and the two extra stories, every act and boss, with Sonic and Blaze;
- the seven Special Stages, the cutscenes, the endings and the staff rolls;
- Time Attack, and Battle Play in split screen with two pads or against the computer;
- the music streamed from the disc (CD-XA), the sound effects on the SPU, and DualShock vibration;
- saves on a standard memory card (one block);
- six languages.

Both DS screens are combined into one picture. The acts, menus and Special Stages aim at 60 fps, the 3D bosses,
3D cutscenes and Battle Play at 30 fps.

It was tested on DuckStation (with a retail SCPH-101 BIOS) and on PCSX-Redux. The first run on a real console
(2026-12-29) showed graphics and reading errors; they are fixed since, but the fixes have **not been verified on a console
yet**.

## What you need

| What | Version this guide was checked with | Where |
|---|---|---|
| Sonic Rush (Europe), Nintendo DS, `ASCP` rev 0 | SHA-1 `52e5024efcf7617a820fa23789b37e5168c3c4fc` | your own dump, as a 64 MB `.nds` file |
| MIPS toolchain `mipsel-none-elf-gcc` | 16.2.0 | macOS: `brew install pcsx-redux/mips/mipsel-none-elf-gcc`; Linux: nugget's [guide](https://github.com/pcsx-redux/nugget/blob/main/psyqo/GETTING_STARTED.md) |
| [nugget](https://github.com/pcsx-redux/nugget) (psyqo, the SDK) | commit `def3aedeaecc12dd9f879d718c5a564842907a6e` | cloned beside this repository (below) |
| [mkpsxiso](https://github.com/Lameguy64/mkpsxiso) | 2.30 | its releases page, or build it; on `PATH` or `MKPSXISO=` |
| [psxavenc](https://codeberg.org/WonderfulToolchain/psxavenc) | `f6757f8` (needs FFmpeg libraries and Meson) | `meson setup build && meson compile -C build`; on `PATH` or `PSXAVENC=` |
| Python with NumPy and Pillow | 3.15, NumPy 2.5, Pillow 13.0 | `python3 -m pip install numpy pillow` |
| A host C compiler, `make`, `git` | Apple clang | Xcode command-line tools, or `build-essential` |

Only this ROM works. The American and Japanese versions have other files, and the converters were written against this
one, so the build stops there instead of making a disc that may not work.

Host systems:
- **macOS** (Apple silicon) is where this guide was checked.
- **Linux** should work, but it has not been tested yet.
- **Windows**: use WSL with the Linux instructions; also untested.

Space: about 2.5 GB free in the repository's folder. Time: about seven minutes for the first build on a recent Mac, less
after that.

## Build

1. Get the code. nugget goes **beside** this repository, at the commit above:

   ```bash
   mkdir sonicrush-ps1 && cd sonicrush-ps1
   git clone -b ps1 --single-branch https://github.com/danielgpinheiro/SonicRush-ps1.git SonicRush-ps1
   git clone https://github.com/pcsx-redux/nugget.git nugget
   git -C nugget checkout def3aedeaecc12dd9f879d718c5a564842907a6e
   cd SonicRush-ps1
   ```

   nugget can live elsewhere: set `NUGGET=/path/to/nugget`.

2. Build the disc, pointing `SR_ROM` at your ROM:

   ```bash
   SR_ROM=/path/to/sonic_rush_eur.nds tools/ps1/build_disc.sh
   ```

   If mkpsxiso or psxavenc are not on `PATH`, add `MKPSXISO=/path/to/mkpsxiso PSXAVENC=/path/to/psxavenc` in front.
   The script checks every requirement first and names each one it cannot find.

3. The disc is `build/ps1/disc/SonicRush.bin` + `SonicRush.cue`. The script prints its SHA-256.

The first build converts everything from the ROM. The next ones keep the converted data and only compile the game and
make the disc. After you update the repository, run it once with `--clean-data` to convert the data again.

### What the script runs

```bash
tools/ps1/check_rom.sh "$SR_ROM"                      # 1. the ROM is the supported one
python3 tools/ps1/extract_rom.py "$SR_ROM"            # 2. its files -> extract/eur
python3 tools/dreamcast/audio/sdat2dc.py ...          # 3. music and sounds (also sfxbank.py, musictab.py)
tools/ps1/build_oracle_data.sh                        # 4. stages, sprites, models, tables -> build/dreamcast
python3 dreamcast/game/boss/tools/bossexdata.py ...   # 5. the extra boss
python3 tools/ps1/rushconv/cli.py all                 # 6. the PlayStation files -> build/ps1/packs, build/ps1/audio
tools/ps1/mkdisc.sh playmenu                          # 7. the game and the disc -> build/ps1/playmenu
```

The PlayStation files are made from the output of the Dreamcast port's converters, so those run first. No Dreamcast
toolchain is needed. The log of each step is in `build/ps1/logs/`.

### Optional

- `SR_LICENSE=/path/to/LICENSEA.DAT`: writes a licence file of your own (for example the PsyQ SDK's) to the disc.
- `SR_LOADGIF=/path/to/picture.gif`: an animated GIF for the loading picture in the corner. None is included, so
  without it the loads show no picture.

## Run it

- **Emulators:** open `SonicRush.cue` in DuckStation or PCSX-Redux, with a PlayStation BIOS of your own.
- **CD-R on a console** (not verified yet): burn the `.cue` in disc-at-once mode, at a low speed. A console needs a
  modchip or another way to boot burned discs. The cold boot of a real console also checks the licence sectors. This
  build leaves them empty, because that data is Sony's and is not included (see `SR_LICENSE` above).
- **Memory card:** the game saves to one block of the card in slot 1. It works without a card too, but does not save.

## Troubleshooting

| What you see | What to do |
|---|---|
| `build_disc: MISSING …` | install what the line names, or set the variable it mentions |
| `this is not the ROM the port expects` | the file must be the European version, 67,108,864 bytes, with the SHA-1 above, and not zipped |
| `build_disc: failed: …` | read the log it names, in `build/ps1/logs/` |
| the game does not compile | `build/ps1/playmenu/make.log`; check nugget is at the commit above (`git -C ../nugget log -1`) |
| wrong pictures or sounds after an update | run it once with `--clean-data` |

The other documents in this folder are the port's phase reports and measurements. The bug list and its tests are in
[REGRESSIONS.md](REGRESSIONS.md). Some of the test tools expect the author's workspace around this repository.

## Credits

- **Original game:** *Sonic Rush* (Nintendo DS, 2005), developed by Dimps and Sonic Team and published by Sega. The game,
  its characters, music, art and trademarks belong to Sega and their respective owners.
- **Decompilation and Dreamcast port:** [Wangblows2000/Sonic-Rush-Decomp](https://github.com/Wangblows2000/Sonic-Rush-Decomp).
  The PlayStation port runs that project's Dreamcast C code and starts from its converters; its matching DS
  decompilation is the reference for the original behaviour. The projects it credits are in the
  [README](../../README.md#acknowledgements).
- **PlayStation port:** [danielgpinheiro](https://github.com/danielgpinheiro).

Shared PlayStation tools and references:

- **psyqo, nugget and PCSX-Redux:** the [PCSX-Redux authors](https://github.com/grumpycoders/pcsx-redux);
  **EASTL / EABase:** Electronic Arts.
- **PS1 driver reference:** [spicyjpeg](https://github.com/spicyjpeg) and the
  [ps1-bare-metal](https://github.com/spicyjpeg/ps1-bare-metal) project.
- **Disc and audio tools:** [Lameguy64](https://github.com/Lameguy64) and contributors for
  [mkpsxiso](https://github.com/Lameguy64/mkpsxiso); Ben “GreaseMonkey” Russell and Adrian “asie” Siekierka for
  [psxavenc](https://codeberg.org/WonderfulToolchain/psxavenc).
- **Hardware documentation:** Martin “nocash” Korth and contributors to [psx-spx](https://psx-spx.consoledev.net/) and
  GBATEK.
- **Testing:** [DuckStation](https://github.com/stenzek/duckstation) and PCSX-Redux.

This is a non-commercial fan project. It is not affiliated with or endorsed by Sega, Nintendo or Sony.
