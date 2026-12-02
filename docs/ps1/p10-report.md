# P10 Report — Hybrid Audio: 24-Voice SPU Sequencer, D40 Pre-Emphasis & Dual-Channel CD-XA

Status: active (P10 **done** 2026-12-02)
Scope: sonic-rush

Phase: `docs/ports/sonic-rush/execution/p10-audio.md` · Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §9.

## Pins
- Port branch: `ps1` (parent `c36f7f07`)
- SDK: `third_party/nugget-sonicrush` (`7210b4da`) + `third_party/psxzam`
- Compiler: `mipsel-none-elf-gcc` / `g++` (`-Os`, `-march=mips1`, `-mabi=32`, `-EL`, `-mfp32`)
- Reference emulator: headless retail `SCPH-101` DuckStation (`emu/duckstation-gh3-headless/duckstation-regtest`, software renderer, stock 2 MiB RAM, `BIOS/PathNTSCU=SCPH101.BIN`)

## What Was Built
1. **Bare-Metal 24-Voice SPU Driver (`ps1/audio/spu.hh`, `ps1/audio/spu.cpp`)**:
   - Strictly 16-bit halfword MMIO writes via `common/hardware/spu.h` and blocking 16-word SPU DMA4 transfers (with 16-byte tail handling).
   - Silent looping ADPCM park block at `0x7FFE0`, reverb disabled (`0x7FFF0`), and **8 pre-built 56-sample (`7 × 8`) DS PSG duty-cycle ADPCM loops** (`filter 0`, zero predictor ringing, exact DS pitch) parked at `0x7F800..0x7F9FF`.
   - Voice completion polled strictly via `ENVX == 0` (`SPU_VOICES[v].currentVolume`), never `ENDX`.
2. **Real `dreamcast/game/sound/` Sequencer on PS1 (`ps1/audio/snd_out_ps1.cpp`, `snd_internal.h`, `snd_bank.c`)**:
   - Linked real `sound.c`, `snd_nns.c`, `snd_drv.c`, `snd_bank.c`, `sound_hooks.c`, and `bgm.c` (`0` COP1 FPU instructions, `0` soft-float helpers).
   - Fixed `tools/ps1/rushconv/srb.py` to preserve the `2,848 B` `SrbTables` block (`off_tables` + channel allocation order `0..15` validation) and regenerated all 33 FIR-pre-emphasized SRSB v3 banks (`859` waves, `4,638,588 B`).
   - Streamed `.SRB` wave blobs directly from CD into SPU DMA4 through transient `OverlaySlot` scratch (`0` permanent RAM for wave blobs):
     - `CORE.SRB` (`165,296 B`) resident at `0x01000..0x30FFF` (`192 KiB` cap) from boot.
     - `JINGLE.SRB` (`30,432 B`, `SEQ_1up`, `SEQ_muteki`, `SEQ_brethless`) resident at `0x31000..0x38FFF` (`32 KiB` cap) from boot.
     - Active stage `Z_*.SRB` (`<= 146 KiB`, e.g. `Z_Z1S.SRB` `135,120 B`, `Z_Z1B.SRB` `135,344 B`) streamed into `0x39000..0x68FFF` on stage load.
   - Live SPU usage (`~323 / 508 KiB` = `63%`) reported directly to `sr_dbgSpuSet()`.
3. **Hardened CD-XA Streamer + `bgm.c` Adapter (`ps1/audio/xa_music.cpp`, `ps1/audio/audio_ps1.cpp`, `bgm.c`)**:
   - Ported `RSDKv5-ps1/ps1/xa_music.cpp` with `MUSIC.TBL` v2 (`121` tracks across `12` 8×-interleaved Mode2 Form2 `.XA` files), custom `DemuteAction` (`CDL::UNMUTE` INT3 ack), bounded two-stage `CdlPause` recovery (`XA_WAIT_HBL`), exact row loop jumps with SPU CD-volume seam ramps, and `cdread.cpp` pre-read coordination (`PS1XaStopForFileRead`).
   - **Zero-seek dual-layer switching (`PS1XaSetChannel`)**: issues `CdlSetfilter(fileNo, newChannel)` inside `XaState::PLAYING` for Water Palace underwater and Dead Line anti-gravity (`Ch0 ↔ Ch1`, zero CD seek).
   - **Pauseable SPU jingles on voices `16..17`**: `SEQ_1up` (`AUDIO_JINGLE_1`) pauses CD-XA + mutes CD input, plays from `JINGLE.SRB`, and automatically resumes CD-XA at the exact paused row when `ENVX == 0`; `SEQ_muteki` / `SEQ_brethless` (`AUDIO_JINGLE_0`) support sample-exact SPU pause/resume (`pitch = 0, vol = 0`).
   - Truncated upload-only `BGPL`/`BGCH` (`~34 KiB`) off `Z*.PAK` after `stageUpload()` and filtered silent `-` rows in `bgm_init()` (`841 → 121` rows = `5.2 KiB`), keeping comfortable free heap headroom on `z11`, `z12`, and Blaze.
4. **Audio Verification Tool (`tools/ps1/sndcheck.py`)**:
   - Audits console RAM audio telemetry (`g_srSnd*`, `g_srXa*`, `g_srSndLog[]`), measures `D40` 15-tap FIR frequency response after PS1 SPU Gaussian resampling, and exports audition WAVs.

## Verification & Exit Gate

| Gate Item | Result | Evidence / Numbers |
| --- | --- | --- |
| `audt` (`z11` SFX + `1-UP` pause/resume + `Invincibility` + `Drowning` pause + Water Palace `Ch0↔Ch1`) on `SCPH-101` | **PASS** | `mod=1 obj=1 ui=1 aud=1 vcache=1`, `ds_boot: PASS`, `spu=331,120 B (323/508K)`, `starts=33 stops=28 peak=10` (incl. PCM rings `w[0]`, exact `440 Hz` PSG `w[25]` on ch 8/9, LFSR noise `w[30]` on ch 14/15), `xaStarts=2`, `xaLayerSwitches=1` (`Ch0→Ch1`), `xaPauses=1`, `xaResumes=1`, `forcedStops=0`, `aborts=0`, `giveUps=0`, `underruns=0`, `heap=45K` flat |
| `playz11dbg` / `playz12dbg` / `playblzdbg` on `SCPH-101` | **PASS** | All 3 boot cleanly with `mod=1 obj=1 ui=1 aud=1 vcache=1`, `SPU 323–324/508K`, `RAM 1642–1724/2048K`, `forcedStops=0`, `underruns=0`; `playblzdbg` `sndcheck: PASS` (`starts=7 stops=6 peak=7`) |
| `D40` 15-tap FIR treble response (`tools/ps1/sndcheck.py --freq`) | **PASS** | Mean treble delta across 5 high-rate `Z_Z1S.SRB` waves after PS1 SPU Gaussian resampling = **`+0.73 dB`** (within `±1.5 dB` gate) |
| Zero-float / COP1 / COP2 static checks | **PASS** | `floatcheck.py`: `0` soft-float helpers (`53` C files); `objdump`: `0` COP1 ops; `check_asm.py`: `96,123` insns, `166` COP2, `0` violations |
| Host Twin & Python unit suites | **PASS** | `17/17` `tests/ps1` OK; `15/15` `host_tests.sh --ps1sim` OK (including `sound`) |
| Release build exclusion (`make -C ps1 dist`) | **PASS** | `ovlgraph: PASS`, `0` test/perf/debug symbols in release EXE |

## Budgets
- **Main RAM (`2 MiB` stock)**: `playz11dbg` `1,642 / 2,048 KiB` (`80%`, `heap=45 KiB`), `playblzdbg` `1,698 / 2,048 KiB` (`82%`), `playz12dbg` `1,724 / 2,048 KiB` (`84%`).
- **SPU RAM (`508 KiB` usable)**: `323–324 / 508 KiB` (`63%` — `CORE 165 KiB` + `JINGLE 30 KiB` + `Z_Z1S/B 135 KiB` + `PSG/dummy 272 B`).
- **VRAM (`1 MiB`)**: `799–911 / 1,024 KiB` (`0` bytes used by audio).

## Cleanup
- Deleted per-run DuckStation dumps (`build/ps1/{audt,playz11dbg,playz12dbg,playblzdbg}/ds/`).
- Exported audition WAVs (`P10-Audio-Samples/`) and updated playable BIN/CUE discs with live BGM + SFX to `/Users/danielpinheiro/Files/SonicRush-PS1/`.

## Next Step
- **P11**: Remaining 6 zones (`z21`–`z72`, `z81`–`z92`), zone-specific gimmicks, Water Palace underwater physics/tint, Altitude Limit glider, and Dead Line anti-gravity inside `ZONE2..7.OVL`.
