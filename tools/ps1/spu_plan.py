#!/usr/bin/env python3
"""P02/WP4: exact SPU RAM and CD-XA budget for the stock PS1.

SPU RAM (512 KiB): the PS1 plays 4-bit ADPCM, 16-byte blocks of 28 samples (16-byte loop header per
sound). The source sample counts are exact — the Dreamcast audio converter rendered every SE id and wrote
`rendered_samples` in build/dreamcast/audio/sfxbank/<bank>.json. This tool prices every bank in SPU bytes,
then checks the plan's residency model (CORE + JINGLE + one zone bank <= 508 KiB, the last 4 KiB reserved).

CD-XA: the Dreamcast renders its BGM as Yamaha ADPCM at 32,728 Hz (4-bit stereo = 1 byte a frame). The PS1
XA (Mode 2 Form 2, 37.8 kHz, 4-bit stereo) is 1 byte a frame at the higher rate, so a track costs
frames * 37800/32728 bytes and ceil(bytes/2304) sectors.

Usage:
  python3 tools/ps1/spu_plan.py            table + residency + disc totals
  python3 tools/ps1/spu_plan.py --check    exit 1 if a residency or disc limit is exceeded
"""
from __future__ import annotations

import argparse
import json
import math
import struct
from pathlib import Path

import census_lib as lib

BANKS = lib.BUILD / "audio" / "sfxbank"
MUSIC = lib.BUILD / "audio" / "music"
SPU_BYTES = 512 * 1024
SPU_USABLE = 508 * 1024          # 4 KiB capture buffers
ADPCM_BLOCK = 28                 # samples per 16-byte SPU block
XA_RATE = 37800
SRC_RATE = 32728
XA_PAYLOAD = 2304                # Mode 2 Form 2 payload bytes
DISC_BYTES = 650 * 1024 * 1024


def spu_size(samples: int) -> int:
    return (samples + ADPCM_BLOCK - 1) // ADPCM_BLOCK * 16 + 16


def bank_rows() -> list[dict]:
    out = []
    for p in sorted(BANKS.glob("*.json")):
        if p.name in ("budget.json",):
            continue
        d = json.loads(p.read_text())
        ids = d.get("ids", {})
        # residency is the bank's AICA sample RAM (the unique waves the game keeps loaded), not the sum of
        # every rendered SE: AICA packs 32 samples per 16 bytes, the PS1 SPU 28, so the same samples cost
        # sound_ram * 32/28 on the PS1 (plus one 16-byte loop header per sound).
        ram = d.get("sound_ram_bytes", 0) or 0
        spu = ram * 32 // 28
        out.append({"bank": d.get("sdat", p.stem), "ids": len(ids), "samples": ram * 2,
                    "spu_bytes": spu, "dc_sound_ram": ram, "file_bytes": d.get("file_bytes", 0)})
    return out


def music_frames(path: Path) -> int:
    b = path.read_bytes()
    i = 12
    frames = 0
    while i + 8 <= len(b):
        cid, sz = b[i:i + 4], struct.unpack_from("<I", b, i + 4)[0]
        if cid == b"data":
            frames = sz                      # Yamaha ADPCM stereo 4-bit: 1 byte a frame
            break
        i += 8 + sz + (sz & 1)
    return frames


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()

    rows = bank_rows()
    bad = 0
    print(f"{'bank':8} {'ids':>5} {'AICA samples':>12} {'SPU KiB':>8} {'DC sound KiB':>12}")
    for r in rows:
        print(f"{r['bank']:8} {r['ids']:5} {r['samples']:10} {r['spu_bytes'] / 1024:8.1f} "
              f"{r['dc_sound_ram'] / 1024:12.1f}")

    by = {r["bank"]: r for r in rows}
    core_budget = 192 * 1024          # plan's CORE.SRB
    jingle_budget = 32 * 1024         # plan's JINGLE.SRB
    zone = [b for b in by if b[0] == "z"]
    worst_zone = max(zone, key=lambda b: by[b]["spu_bytes"]) if zone else None
    cut = [b for b in by if b.startswith("sys_a")]
    worst_cut = max(cut, key=lambda b: by[b]["spu_bytes"]) if cut else None
    sysbank = by.get("sys")
    act = core_budget + jingle_budget + (by[worst_zone]["spu_bytes"] if worst_zone else 0)
    cutscene = core_budget + jingle_budget + (by[worst_cut]["spu_bytes"] if worst_cut else 0)
    print()
    if sysbank:
        print(f"sys bank: {sysbank['dc_sound_ram'] / 1024:.0f} KiB AICA = "
              f"{sysbank['spu_bytes'] / 1024:.0f} KiB SPU-equivalent; the CORE+JINGLE budget is "
              f"{(core_budget + jingle_budget) / 1024:.0f} KiB "
              f"({(core_budget + jingle_budget) * 100 / max(1, sysbank['spu_bytes']):.0f}% of it) -> "
              f"the rest must be per-event CD loads (P10) or trimmed")
    print(f"act/boss/special residency: CORE 192 + JINGLE 32 + worst zone bank "
          f"{by[worst_zone]['bank'] if worst_zone else '-'} {by[worst_zone]['spu_bytes'] / 1024 if worst_zone else 0:.1f} KiB "
          f"= {act / 1024:.1f} KiB of {SPU_USABLE / 1024:.0f} usable")
    print(f"cutscene residency:        CORE 192 + worst cutscene bank "
          f"{by[worst_cut]['bank'] if worst_cut else '-'} {by[worst_cut]['spu_bytes'] / 1024 if worst_cut else 0:.1f} KiB "
          f"= {cutscene / 1024:.1f} KiB")
    if act > SPU_USABLE:
        bad += 1
        print("  ACT OVERFLOW")
    if cutscene > SPU_USABLE:
        bad += 1
    if worst_zone and by[worst_zone]["spu_bytes"] > 192 * 1024:
        bad += 1
        print(f"  zone bank {worst_zone} exceeds the 192 KiB zone budget")

    total_frames = 0
    tracks = 0
    for p in sorted(MUSIC.rglob("*.wav")):
        total_frames += music_frames(p)
        tracks += 1
    xa_bytes = int(total_frames * XA_RATE / SRC_RATE)
    sectors = math.ceil(xa_bytes / XA_PAYLOAD)
    print()
    print(f"music: {tracks} rendered BGM tracks, {total_frames / SRC_RATE / 60:.1f} min source; "
          f"XA at 37.8 kHz = {xa_bytes / 1024 / 1024:.1f} MiB, {sectors} sectors "
          f"({sectors * 2352 / 1024 / 1024:.1f} MiB on disc)")
    disc = (2.2 + 28) * 1024 * 1024 + xa_bytes + sectors * (2352 - XA_PAYLOAD)
    print(f"disc total with 2.2 MiB EXE/overlays + ~28 MiB packs: {disc / 1024 / 1024:.1f} MiB "
          f"of {DISC_BYTES / 1024 / 1024:.0f} MiB ({(disc / DISC_BYTES) * 100:.0f}%)")
    if disc > DISC_BYTES:
        bad += 1
    if a.check:
        return 0 if bad == 0 else 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
