# P03 report - psyqo skeleton, polled DMA2 chain, overlays, FILES.TBL, debug overlay and harness

Status: done (2026-11-30)
Scope: sonic-rush

Phase: [P03](p03-psyqo-skeleton-and-harness.md). Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §6-§9.
Work 2026-11-30, autonomous. Every number below is measured on the built image; no estimate unless it says so.

## What exists now

| Piece | File | Measure |
|---|---|---|
| `psyqo` application on the P00 SDK pin | `ps1/Makefile`, `ps1/build.mk` | `../SonicRush_nugget/psyqo/psyqo.mk` (`7210b4da`), `-I../psxzam/include`, `-Wl,--wrap=memcpy,--wrap=memset`, `RAM_SIZE=2M` |
| `.bss` main stack, canary, low-water | `ps1/platform/stack.*` | 8 KiB, paint `0x57ACC0DE`, 4 guard words; free 7,656 B of 8,192 after boot |
| Cooperative fiber | `ps1/fiber.*`, `ps1/fiber_switch.S` | 12 KiB, paint `0x5AFE57AC`, 8 guard words; resumes == frames (153/153 in the perf run), no guard hit |
| Fixed arenas | `ps1/platform/arena.*` | OverlaySlot 256 KiB at `0x801C0000`, PackArena 544 KiB, PoolArena 208 KiB; allocation, refusal and reset tested at boot |
| Polled GPU DMA2 chain + 1,024-bucket OT | `ps1/gpu_chain.*`, `ps1/platform/ot.hh` | no 14-word fragment split: one linked list a frame, `CHCR=0x01000401`, polled; 61-62 primitives / 185-193 words a frame |
| `PS1DetectGpu()` + flip-rect readback | `ps1/gpu_detect.*` | PCSX-Redux: type 0 (old GPU, readback skipped, as designed); DuckStation SCPH-101: type 2, readback `0x12345678`, flip rectangles on |
| Lost-IRQ guard | `ps1/irq_guard.*` | installed before boot tests; `g_ps1CdIrqKicks`/`g_ps1DmaIrqKicks` in the perf block |
| Stray-`INT2` CD reader | `ps1/platform/cdread.*` | psyqo's read action with the stock PCSX-Redux stray Complete dropped and counted |
| `FILES.TBL` (SRFT, FNV-1a) and two-pass mastering | `tools/ps1/mkdisc.sh`, `tools/ps1/filetable.py` | 16 KiB table, 5 files, 1 directory, CRC-32 `0x72d19801`; `SRUSH.EXE` and `TEST.OVL` found by hash |
| Overlay loader | `ps1/overlay.ld`, `ps1/heapcap.ld`, `ps1/main.cpp` | `.testovl` at `0x801C0000`, objcopy'd out of the EXE as `Overlay.testovl` = 16 bytes, mastered as `TEST.OVL`; read by LBA, `syscall_flushCache()`, call returns `0x48ca01d4` |
| Input | `ps1/platform/pad.*` | `PS1Pad` port 1 + port 2 (`setPollPort2(true)`), edge-latched L2+R2 overlay toggle |
| Debug overlay | `ps1/debug_overlay.*` | `gamedbg` kinds only; box + one line `fps arenaKiB stackKiB spuKiB` and a 1 Hz `[PERF]` line; absent from the release EXE (`nm` finds no `g_srDbgVisible`) |
| Harness | `tools/ps1/{headless,shot,perf,ds_boot,gdb_run}.sh`, `tools/ps1/{filetable,ovlgraph}.py` | windowless, muted, scripted pads, focus sampled; PCSX-Redux OpenBIOS `-2mb` and DuckStation SCPH-101 |
| Test scene | `ps1/demo.*` | 60 fps GTE octahedral emerald (RTPS/RTPT, NCLIP, AVSZ3), SPRT_16 checkerboard, 7 boot-test cells, one system-font line |

## Boot tests (both emulators)

`g_srPass = 0x7f`, `g_srFail = 0`: arena placement/refusal/reset, GPU detection, CD reset + ISO parser, `FILES.TBL`
magic/size/CRC/lookups, `TEST.OVL` read through the table + I-cache flush + call, stack canary + low-water movement,
fiber resume + canary. The `TEST.OVL` lookup costs **0 directory seeks** (the boot's only directory lookup is
`FILES.TBL;1` itself: `g_srDirSeeks = 1`, `g_srOvlSeeks = 0`).

## Frame budget (PCSX-Redux, `tools/ps1/perf.sh`)

| Word | Measured |
|---|---|
| Vertical blanks a frame | median **1** (max 17: the first frame after the boot coroutine's CD waits) |
| Build lines (header to chain queued) | 12 |
| GPU tail at the next frame's start | 0 |
| Primitives / chain words | 62 / 189 |
| Main stack free | 7,656 of 8,192 B |
| Fiber resumes | == frames (133 in the run) |

DuckStation SCPH-101: `ds_boot.sh` reports frames 1,447 (2,400 vsync cap), boot done, pass `0x7f`, overlay
`0x48ca01d4`, 1 directory seek, **1 vertical blank a frame** (slow 1: the boot frame), stack guard clear. Fastboot
passed too (2,146 frames). Focus samples: 0 with the emulator frontmost on both hosts.

## Reproducibility and assembly

- `make -C ps1 clean && make -C ps1 dist` twice from clean: `b0bbccd8706b894e9b87f4ad0c1c8740de7a73c759a7af4d9520818c504865fe`
  both times, disc 2,554,272 bytes (`SYSTEM.CNF`, `FILES.TBL`, `SRUSH.EXE`, `TEST.OVL`, `PAD.BIN` = the fixed
  1,024-sector lead-out pad).
- EXE: 59,392 bytes; `.text` 46,764 B, `.data` 12,644 B, `.bss` 878,460 B. Heap `__bss_end` `0x800f477c` to the overlay
  slot `0x801C0000` = 803.5 KiB, with the 256 KiB slot outside `.bss`.
- `check_asm.py srush.elf` = **0 violations** (11,199 instructions, 93 COP2); `ovlgraph.py --check` = PASS (`.testovl`
  16 bytes at `0x801c0000`, no direct `jal` into it).
- `make dist` refuses a `g_srDbgVisible`/`g_srTestBuild`/`g_srPerfBuild` symbol; the debug kind carries
  `g_srDbgVisible`, the release kind's `nm` has none.

## Two measured gotchas (recorded for the later phases)

1. **GP0(`02h`) fast fill ignores the drawing offset.** The frame's clear must name the back buffer's y itself
   (`gpu().getParity() ? 256 : 0`). With y=0 the clear always hit the displayed buffer, the drawn buffer accumulated
   emerald frames and the sprite page/text appeared garbled. The `psyqo` `getClear()`/`getNextClear()` distinction is
   exactly this; the polled chain now mirrors it (`ps1/demo.cpp fill()`).
2. **`psyqo`'s immediate `Font::print` reuses one glyph fragment** (`getGlyphFragment(false)`). Two prints in one frame
   overwrite each other before the GPU reads them. The P03 scene prints one line a frame; later HUDs must use one line,
   `chainprintf`, or their own fragments. The debug overlay does the same.

## Gate G1 and next

The user started P03, so the P02 census stands; the **4bpp stage-tileset** choice remains the working assumption for
P04/P05 until the converter rebuilds the tile pages and P05 measures them. P04 (`rushconv`: 2D, 3D `.pm1`, XA/SRB) is
next and can run with P03's console foundation as is.
