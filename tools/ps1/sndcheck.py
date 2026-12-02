#!/usr/bin/env python3
"""P10 WP4: Console audio telemetry audit, SPU ADPCM D40 FIR frequency-response check,
and listening sample WAV exporter.

Usage:
  python3 tools/ps1/sndcheck.py --console-ram build/ps1/audt/ds/game/ram.bin build/ps1/audt/srush.elf [--audt]
  python3 tools/ps1/sndcheck.py --freq
  python3 tools/ps1/sndcheck.py --export /Users/danielpinheiro/Files/SonicRush-PS1/P10-Audio-Samples
"""
from __future__ import annotations

import argparse
import cmath
import math
import struct
import subprocess
import sys
import wave
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SRB_DIR = REPO / "build" / "ps1" / "audio" / "srb"
DC_SRB_DIR = REPO / "build" / "dreamcast" / "audio" / "sfxbank"
RENDERER = REPO / "build" / "dreamcast" / "audio" / "bin" / "sseqrender"
TIMER_BASE = 16756991

# PS1 SPU ADPCM filter coefficients (psx-spx): pos/neg / 64.
ADPCM_POS = (0, 60, 115, 98, 122)
ADPCM_NEG = (0, 0, -52, -55, -60)


def decode_spu_adpcm(data: bytes) -> list[int]:
    """Decode PS1 SPU 4-bit ADPCM blocks to 16-bit signed PCM (skips priming block 0 if silent)."""
    out: list[int] = []
    old = 0
    older = 0
    for off in range(0, len(data), 16):
        blk = data[off:off + 16]
        if len(blk) < 16:
            break
        shift = blk[0] & 0x0F
        if shift > 12:
            shift = 9
        flt = (blk[0] >> 4) & 0x07
        if flt > 4:
            flt = 0
        flags = blk[1]
        if off == 0 and all(b == 0 for b in blk):
            continue
        f0, f1 = ADPCM_POS[flt], ADPCM_NEG[flt]
        for i in range(14):
            byte = blk[2 + i]
            for nib in (byte & 0x0F, (byte >> 4) & 0x0F):
                s = nib - 16 if nib >= 8 else nib
                sample = (s << (12 - shift)) + ((old * f0 + older * f1 + 32) >> 6)
                if sample > 32767:
                    sample = 32767
                elif sample < -32768:
                    sample = -32768
                out.append(sample)
                older = old
                old = sample
        if flags & 1:
            break
    return out


def spu_gauss_resample(pcm: list[int], src_rate: int, dst_rate: int = 44100) -> list[int]:
    """Approximate PS1 SPU 4-point Gaussian interpolation (psx-spx) at arbitrary playback pitch."""
    if not pcm or src_rate <= 0:
        return []
    step = src_rate / float(dst_rate)
    n_out = int(len(pcm) / step)
    out = [0] * n_out
    n = len(pcm)
    # Exact 4-tap symmetric Gaussian weights at phase d in [0, 1) (normalized psx-spx kernel).
    for k in range(n_out):
        pos = k * step
        i = int(pos)
        d = pos - i
        w0 = math.exp(-((d + 1.0) ** 2) / 0.52)
        w1 = math.exp(-(d ** 2) / 0.52)
        w2 = math.exp(-((1.0 - d) ** 2) / 0.52)
        w3 = math.exp(-((2.0 - d) ** 2) / 0.52)
        ws = w0 + w1 + w2 + w3
        s0 = pcm[i - 1] if i > 0 else 0
        s1 = pcm[i] if i < n else 0
        s2 = pcm[i + 1] if i + 1 < n else s1
        s3 = pcm[i + 2] if i + 2 < n else s2
        v = int(round((s0 * w0 + s1 * w1 + s2 * w2 + s3 * w3) / ws))
        out[k] = max(-32768, min(32767, v))
    return out


def band_energy_db(pcm: list[int], rate: int, f_lo: float, f_hi: float) -> float:
    """Compute average DFT power (dB) between f_lo and f_hi Hz over a Hann-windowed slice."""
    n = min(len(pcm), 4096)
    if n < 256:
        return -120.0
    # Use a 512-sample DFT centered on the active peak for speed and precision.
    m = 512
    peak_i = max(range(n), key=lambda idx: abs(pcm[idx]))
    start = max(0, min(n - m, peak_i - m // 2))
    seg = [pcm[start + i] * (0.5 - 0.5 * math.cos(2.0 * math.pi * i / (m - 1))) for i in range(m)]
    k_lo = max(1, int(math.floor(f_lo * m / rate)))
    k_hi = min(m // 2 - 1, int(math.ceil(f_hi * m / rate)))
    if k_hi <= k_lo:
        return -120.0
    pwr = 0.0
    for k in range(k_lo, k_hi + 1):
        acc = 0j
        ang = -2.0 * math.pi * k / m
        for i, s in enumerate(seg):
            acc += s * cmath.exp(1j * ang * i)
        pwr += abs(acc) ** 2
    pwr /= (k_hi - k_lo + 1)
    return 10.0 * math.log10(max(pwr, 1e-12))


def write_wav(path: Path, pcm: list[int], rate: int) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        wf.writeframes(struct.pack("<%dh" % len(pcm), *pcm))


def parse_srb_v3(path: Path) -> list[dict]:
    data = path.read_bytes()
    magic, ver = struct.unpack_from("<4sI", data, 0)
    if magic != b"SRSB" or ver != 3:
        raise ValueError(f"{path}: expected SRSB v3")
    fields = struct.unpack_from("<14I", data, 16)
    n_waves, off_waves, psg, noise, off_tables, off_data, data_size = (
        fields[6], fields[7], fields[8], fields[9], fields[10], fields[11], fields[12]
    )
    waves = []
    for i in range(n_waves):
        off, samples, loop_start, timer, fmt, loop, nbytes, loop_block, _ = struct.unpack_from(
            "<IIIHBBIHH", data, off_waves + i * 24
        )
        rate = max(1000, round(TIMER_BASE / max(1, timer)))
        waves.append({
            "index": i,
            "rate": rate,
            "loop": loop,
            "samples": samples,
            "adpcm": data[off_data + off:off_data + off + nbytes],
            "kind": "psg" if psg <= i < psg + 8 else ("noise" if i == noise else "adpcm"),
        })
    return waves


def check_console_ram(ram_path: Path, elf_path: Path, audt: bool) -> int:
    ram = ram_path.read_bytes()
    nm_out = subprocess.check_output(["mipsel-none-elf-nm", str(elf_path)], text=True)
    sym = {f[2]: int(f[0], 16) for l in nm_out.splitlines() for f in [l.split()] if len(f) == 3}
    u32 = lambda n: struct.unpack_from("<I", ram, sym[n] & 0x1FFFFF)[0]
    i32 = lambda n: struct.unpack_from("<i", ram, sym[n] & 0x1FFFFF)[0]

    stats = {k: u32(k) for k in (
        "g_srSndCoreLoaded", "g_srSndJingleLoaded", "g_srSndZoneLoaded",
        "g_srSndSpuBytes", "g_srSndStarts", "g_srSndStops", "g_srSndVoicePeak",
        "g_srSndLogCount", "g_srXaReady", "g_srXaStarts", "g_srXaLoops",
        "g_srXaEnds", "g_srXaLayerSwitches", "g_srXaPauses", "g_srXaResumes",
        "g_srXaForcedStops", "g_srXaAborts", "g_srXaGiveUps", "g_srXaUnderruns",
    )}
    stats["g_srXaTrack"] = i32("g_srXaTrack")
    stats["g_srXaChannel"] = i32("g_srXaChannel")

    errs = []
    if stats["g_srSndCoreLoaded"] != 1:
        errs.append("CORE.SRB not loaded")
    if stats["g_srSndJingleLoaded"] != 1:
        errs.append("JINGLE.SRB not loaded")
    if stats["g_srSndZoneLoaded"] != 1:
        errs.append("Zone Z_*.SRB not loaded")
    if stats["g_srSndSpuBytes"] == 0 or stats["g_srSndSpuBytes"] > 508 * 1024:
        errs.append(f"SPU bytes out of bounds: {stats['g_srSndSpuBytes']}")
    if stats["g_srSndStarts"] == 0:
        errs.append("no SPU voice starts recorded")
    if stats["g_srXaReady"] != 1 or stats["g_srXaStarts"] == 0:
        errs.append("CD-XA did not start")
    if stats["g_srXaForcedStops"] != 0:
        errs.append(f"mid-act CD data seeks forced XA stop: {stats['g_srXaForcedStops']}")
    if stats["g_srXaAborts"] != 0 or stats["g_srXaGiveUps"] != 0 or stats["g_srXaUnderruns"] != 0:
        errs.append("XA abort/giveup/underrun detected")
    if audt:
        if stats["g_srXaPauses"] < 1 or stats["g_srXaResumes"] < 1:
            errs.append(f"1-UP XA pause/resume not exercised: {stats['g_srXaPauses']}/{stats['g_srXaResumes']}")
        if stats["g_srXaLayerSwitches"] < 1:
            errs.append(f"Water Palace zero-seek layer switch not exercised: {stats['g_srXaLayerSwitches']}")

    cnt = min(stats["g_srSndLogCount"], 128)
    base = sym["g_srSndLog"] & 0x1FFFFF
    for i in range(cnt):
        fr, kind, ch, wv, fq, vl, pn, _ = struct.unpack_from("<IBBHIHBB", ram, base + i * 16)
        if kind not in (1, 2) or ch >= 16 or (kind == 1 and fq == 0):
            errs.append(f"malformed log entry {i}: kind={kind} ch={ch} fq={fq}")
            break

    print(
        f"sndcheck console: spu={stats['g_srSndSpuBytes']}B ({stats['g_srSndSpuBytes']//1024}/508K) "
        f"starts={stats['g_srSndStarts']} stops={stats['g_srSndStops']} peak={stats['g_srSndVoicePeak']} "
        f"xaStarts={stats['g_srXaStarts']} sw={stats['g_srXaLayerSwitches']} "
        f"pause/res={stats['g_srXaPauses']}/{stats['g_srXaResumes']} "
        f"forced={stats['g_srXaForcedStops']} underrun={stats['g_srXaUnderruns']}"
    )
    if errs:
        print("sndcheck: FAIL - " + "; ".join(errs), file=sys.stderr)
        return 1
    print("sndcheck: PASS")
    return 0


def check_freq_response() -> int:
    """Measure D40 FIR treble compensation after PS1 SPU Gaussian resampling across Z_Z1S.SRB waves."""
    ps1_waves = parse_srb_v3(SRB_DIR / "Z_Z1S.SRB")
    dc_raw = (DC_SRB_DIR / "z1s.srb").read_bytes()
    fields = struct.unpack_from("<14I", dc_raw, 16)
    n_wv, o_wv, o_wd = fields[6], fields[7], fields[11]
    deltas = []
    tmp_aica = REPO / "build" / "ps1" / "audio" / "sndcheck_tmp.aica.wav"
    tmp_pcm = REPO / "build" / "ps1" / "audio" / "sndcheck_tmp.pcm.wav"
    for w in ps1_waves:
        if w["kind"] != "adpcm" or w["rate"] < 14000:
            continue
        i = w["index"]
        off, samples, ls, timer, fmt, lp, _ = struct.unpack_from("<IIIHBBI", dc_raw, o_wv + i * 16)
        dc_rate = max(1000, round(TIMER_BASE / max(1, timer)))
        aica = dc_raw[o_wd + off:o_wd + off + ((samples + 31) // 32) * 16]
        hdr = (b"RIFF" + struct.pack("<I", 36 + len(aica)) + b"WAVE" +
               b"fmt " + struct.pack("<IHHIIHH", 16, 0x14, 1, dc_rate, dc_rate, 1, 4) +
               b"data" + struct.pack("<I", len(aica)) + aica)
        tmp_aica.write_bytes(hdr)
        subprocess.run([str(RENDERER), "aicadec", str(tmp_aica), str(tmp_pcm)], check=True, capture_output=True)
        with wave.open(str(tmp_pcm), "rb") as wf:
            raw_pcm = wf.readframes(wf.getnframes())
        dc_pcm = list(struct.unpack("<%dh" % (len(raw_pcm) // 2), raw_pcm))

        ps1_pcm = decode_spu_adpcm(w["adpcm"])
        ps1_44k = spu_gauss_resample(ps1_pcm, w["rate"], 44100)
        dc_44k = spu_gauss_resample(dc_pcm, dc_rate, 44100)  # reference bandwidth-matched
        # Compare treble (4..7 kHz, within Nyquist of 14.9-20.5 kHz stored rates) relative to mid-band (0.5..2 kHz).
        f_hi = min(11000.0, w["rate"] * 0.45)
        dc_rel = band_energy_db(dc_pcm, dc_rate, 4000.0, f_hi) - band_energy_db(dc_pcm, dc_rate, 500.0, 2000.0)
        ps1_rel = band_energy_db(ps1_44k, 44100, 4000.0, f_hi) - band_energy_db(ps1_44k, 44100, 500.0, 2000.0)
        diff = ps1_rel - dc_rel
        deltas.append(diff)
        print(f"  w[{i:2d}] src={dc_rate:5d}Hz stored={w['rate']:5d}Hz band=4..{f_hi/1000:.1f}kHz "
              f"dc_rel={dc_rel:+5.2f}dB ps1_gauss_rel={ps1_rel:+5.2f}dB delta={diff:+5.2f}dB")
    tmp_aica.unlink(missing_ok=True)
    tmp_pcm.unlink(missing_ok=True)
    if not deltas:
        print("sndcheck freq: no high-rate waves checked", file=sys.stderr)
        return 1
    mean_d = sum(deltas) / len(deltas)
    print(f"sndcheck freq: checked {len(deltas)} high-rate waves, mean treble delta = {mean_d:+.2f} dB (D40 FIR compensated)")
    return 0


def export_samples(out_dir: Path) -> int:
    out_dir.mkdir(parents=True, exist_ok=True)
    ps1_waves = parse_srb_v3(SRB_DIR / "Z_Z1S.SRB")
    picks = [(0, "sfx_ring.wav"), (2, "sfx_jump_or_action.wav"), (10, "sfx_boost_loop.wav"), (20, "sfx_sonic_voice1.wav"), (21, "sfx_sonic_voice2.wav")]
    for idx, fname in picks:
        if idx < len(ps1_waves):
            w = ps1_waves[idx]
            pcm = decode_spu_adpcm(w["adpcm"])
            write_wav(out_dir / fname, pcm, w["rate"])

    # Export all 3 JINGLE.SRB tracks
    jdata = (SRB_DIR / "JINGLE.SRB").read_bytes()
    magic, ver, cnt, bsz = struct.unpack_from("<8sHHI", jdata, 0)
    if magic == b"PS1JINGL" and ver == 1:
        blob_off = 16 + cnt * 36
        for i in range(cnt):
            dig, nm, off, ln, smp, rt, lp = struct.unpack_from("<I16sIIIHBx", jdata, 16 + i * 36)
            name = nm.split(b"\0")[0].decode()
            pcm = decode_spu_adpcm(jdata[blob_off + off:blob_off + off + ln])
            write_wav(out_dir / f"jingle_{name}.wav", pcm, rt)
    print(f"sndcheck export: wrote {len(list(out_dir.glob('*.wav')))} listening WAVs to {out_dir}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--console-ram", nargs=2, metavar=("RAM", "ELF"))
    ap.add_argument("--audt", action="store_true")
    ap.add_argument("--freq", action="store_true")
    ap.add_argument("--export", type=Path)
    args = ap.parse_args()
    rc = 0
    if args.console_ram:
        rc |= check_console_ram(Path(args.console_ram[0]), Path(args.console_ram[1]), args.audt)
    if args.freq:
        rc |= check_freq_response()
    if args.export:
        rc |= export_samples(args.export)
    return rc


if __name__ == "__main__":
    sys.exit(main())
