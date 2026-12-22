"""PS1 SFX banks (P04-C): DC SRSB waves -> FIR-pre-emphasised SPU ADPCM.

Input is the Dreamcast `sfxbank.py` output (`build/dreamcast/audio/sfxbank/*.srb`):
the whole SSAR/SBNK/tables metadata is kept byte for byte, only the wave table
and its data are replaced.  Each AICA wave is decoded to PCM, filtered by the
Sonic R D40 15-tap inverse-Gaussian FIR (9 dB cap) plus a 3 ms limiter, then
encoded by psxavenc at a rate chosen to fit the bank's cap.

PS1 SRB v3:

    0   the v2 header (72 B), version = 3, off_waves unchanged,
        off_wavedata/wavedata_size rewritten
    ..  players, SSAR records/data, SBNK blobs and driver tables, unchanged
        (all their offsets stay valid because they sit before off_waves)
    ..  wave table, 24 B each: u32 data_off, u32 samples, u32 loop_start,
        u16 timer, u8 format (3 = SPU ADPCM), u8 loop, u32 spu_bytes,
        u16 loop_block, u16 reserved
    ..  wave data, 16-byte aligned; each stream starts with psxavenc's silent
        priming block, so sample 0 is block 1 and loop_block is relative to
        the stream start

CORE.SRB is `sys_a05` (the system SE/result bank) with a 192 KiB cap; Z*.SRB
are the zone banks with a 146 KiB cap.  JINGLE.SRB is pre-rendered SSEQ jingles
(see `jingle()`), not an SSAR bank.
"""

from __future__ import annotations

import hashlib
import math
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
AUDIO = REPO / "build" / "dreamcast" / "audio"
SRC = AUDIO / "sfxbank"
OUT = REPO / "build" / "ps1" / "audio" / "srb"
RENDERER = AUDIO / "bin" / "sseqrender"
PSXAVENC = REPO.parent.parent / "third_party" / "psxavenc" / "build" / "psxavenc"
SECTOR = 16
WAVE = 24
HEADER = 72
VERSION = 3
FMT_SPU = 3
TIMER_BASE = 16756991
CORE_CAP = 192 * 1024
ZONE_CAP = 146 * 1024
JINGLE_CAP = 32 * 1024
SRB_MAGIC = b"SRSB"

sys.path.insert(0, str(REPO.parent.parent / "ports" / "SonicR-ps1" / "tools" / "ps1" / "srconv"))
import sound  # noqa: E402  (D40 FIR and limiter; workspace tool)


def _wav(rate: int, pcm: bytes) -> bytes:
    return (b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVE"
            + b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16)
            + b"data" + struct.pack("<I", len(pcm)) + pcm)


def _aica_wav(rate: int, data: bytes) -> bytes:
    return (b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE"
            + b"fmt " + struct.pack("<IHHIIHH", 16, 0x14, 1, rate, rate, 1, 4)
            + b"data" + struct.pack("<I", len(data)) + data)


def _decode(aica: bytes, samples: int, timer: int, tmp: Path, key: str) -> tuple[list[int], int]:
    rate = max(1000, round(TIMER_BASE / max(1, timer)))
    src = tmp / (key + ".aica.wav")
    pcm = tmp / (key + ".pcm.wav")
    src.write_bytes(_aica_wav(rate, aica))
    subprocess.run([str(RENDERER), "aicadec", str(src), str(pcm)], check=True, capture_output=True)
    src.unlink()
    data = pcm.read_bytes()
    pcm.unlink()
    body = data[data.index(b"data") + 8:]
    vals = list(struct.unpack("<%dh" % (len(body) // 2), body[:len(body) // 2 * 2]))
    return vals, rate


def _emph(pcm: list[int], src: int, stored: int) -> list[int]:
    taps = sound.emph_taps(src, stored)
    half = len(taps) // 2
    padded = [0] * half + pcm + [0] * half
    raw = [sum(t * padded[i + k] for k, t in enumerate(taps)) for i in range(len(pcm))]
    out, _turned, _db = sound.limit(raw, src)
    return out


def _encode(pcm: list[int], src: int, stored: int, loop_start: int, loop: bool,
            tmp: Path, key: str) -> bytes:
    values = _emph(pcm, src, stored)
    pcmw = tmp / (key + ".wav")
    pcmw.write_bytes(_wav(src, struct.pack("<%dh" % len(values), *values)))
    args = [str(PSXAVENC), "-q", "-t", "spu", "-f", str(stored), "-a", "16"]
    if loop:
        args += ["-l", "%.3f" % (loop_start * 1000.0 / src)]
    args += [str(pcmw), str(pcmw) + ".spu"]
    subprocess.run(args, check=True, capture_output=True)
    data = Path(str(pcmw) + ".spu").read_bytes()
    Path(str(pcmw) + ".spu").unlink()
    pcmw.unlink()
    return data


def _parse(data: bytes) -> dict:
    magic, version, sdat = struct.unpack_from("<4sI8s", data, 0)
    fields = struct.unpack_from("<14I", data, 16)
    (n_players, off_players, n_ssar, off_ssar, n_banks, off_banks, n_waves, off_waves,
     psg, noise, off_tables, off_wavedata, wavedata_size, mix) = fields
    if magic != SRB_MAGIC or version != 2:
        raise ValueError("unexpected SRB version %d" % version)
    waves = [struct.unpack_from("<IIIHBBI", data, off_waves + i * 16) for i in range(n_waves)]
    tables = data[off_tables:off_wavedata]
    return {"header": data[:HEADER], "prefix": data[:off_waves], "tables": tables, "sdat": sdat,
            "n": n_waves, "waves": waves, "off_tables": off_tables, "off_wavedata": off_wavedata,
            "off_waves": off_waves, "n_players": n_players, "n_ssar": n_ssar, "n_banks": n_banks, "mix": mix}


def convert(src: Path, cap: int) -> bytes:
    raw = src.read_bytes()
    bank = _parse(raw)
    waves = bank["waves"]
    tables = bank["tables"]
    # decode once per unique wave
    pad_wd = (- (len(bank["prefix"]) + bank["n"] * WAVE + len(tables))) % 16
    meta = len(bank["prefix"]) + bank["n"] * WAVE + len(tables) + pad_wd
    natives = []
    for off, samples, loop_start, timer, fmt, loop, _pad in waves:
        if fmt == 0:
            size = (samples + 31) // 32 * 16
        elif fmt == 1:
            size = samples * 2
        elif fmt == 2:
            size = samples
        else:
            raise ValueError("%s: wave format %d is unknown" % (src.name, fmt))
        data = raw[bank["off_wavedata"] + off:bank["off_wavedata"] + off + size]
        natives.append((samples, loop_start, timer, loop, fmt,
                        hashlib.sha1(data).hexdigest()))
    rates = [max(1000, round(TIMER_BASE / max(1, w[2]))) if w[4] == 0 else 22050
             for w in natives]
    est = 0
    for w, r in zip(natives, rates):
        if w[4] == 0:
            est += ((w[0] + 27) // 28) * 16 + 16
        else:
            est += ((round(w[0] * 22050 / r) + 27) // 28) * 16 + 16
    factor = min(1.0, max(0.15, (cap - meta - 256) / max(1, est)))
    stored_rates = [max(4000, int(round(r * factor / 100.0)) * 100) if w[4] == 0 else 22050
                    for w, r in zip(natives, rates)]

    tmp = OUT / "tmp"
    tmp.mkdir(parents=True, exist_ok=True)
    cache: dict[tuple[str, int], bytes] = {}

    def work(item):
        i, (samples, loop_start, timer, loop, fmt, digest) = item
        stored = stored_rates[i]
        if samples == 0:                  # a wave nothing plays (sp_bank.py): the priming block and an end block
            return i, bytes(16) + b"\0\1" + bytes(14)
        key = "%s_%d" % (digest[:12], stored)
        if (digest, stored) in cache:
            return i, cache[(digest, stored)]
        off = waves[i][0]
        if fmt == 0:
            size = (samples + 31) // 32 * 16
            aica = raw[bank["off_wavedata"] + off:bank["off_wavedata"] + off + size]
            pcm, src_rate = _decode(aica, samples, timer, tmp, key + "_d")
        else:
            size = samples * (2 if fmt == 1 else 1)
            data = raw[bank["off_wavedata"] + off:bank["off_wavedata"] + off + size]
            if fmt == 1:
                pcm = list(struct.unpack("<%dh" % samples, data))
            else:
                pcm = [b << 8 for b in struct.unpack("<%db" % samples, data)]
            src_rate = rates[i]
        data = _encode(pcm, src_rate, stored, loop_start, bool(loop), tmp, key)
        cache[(digest, stored)] = data
        return i, data

    with ThreadPoolExecutor(max_workers=6) as pool:
        encoded = dict(pool.map(work, enumerate(natives)))

    for _attempt in range(10):
        table, blob = bytearray(), bytearray()
        for i, (samples, loop_start, timer, loop, fmt, digest) in enumerate(natives):
            data = encoded[i]
            blob.extend(b"\0" * (-len(blob) % 16))
            stored = stored_rates[i]
            is_pcm = fmt != 0
            n_samples = samples if is_pcm else max(1, round(samples * stored / rates[i]))
            n_loop = 0 if is_pcm else (round(loop_start * stored / rates[i]) if loop else 0)
            timer_out = 1 if is_pcm else max(1, round(TIMER_BASE / stored))
            loop_block = (n_loop // 28 + 1) if loop else 0
            table += struct.pack("<IIIHBBIHH", len(blob), n_samples, n_loop, timer_out,
                                 FMT_SPU, loop, len(data), loop_block, 0)
            blob.extend(data)
        total = meta + len(blob)
        if total <= cap:
            break
        # shrink every rate by the remaining ratio and re-encode what changed
        ratio = max(0.2, (cap - meta) / max(1, len(blob)))
        new_rates = [stored_rates[i] if natives[i][4] != 0
                     else max(4000, int(round(r * ratio / 100.0)) * 100 - 100)
                     for i, r in enumerate(stored_rates)]
        changed = [(i, natives[i]) for i in range(len(natives)) if new_rates[i] != stored_rates[i]]
        stored_rates = new_rates
        with ThreadPoolExecutor(max_workers=6) as pool:
            for i, data in pool.map(work, changed):
                encoded[i] = data
    if total > cap:
        raise ValueError("%s: %d B does not fit the %d B cap" % (src.name, total, cap))

    new_off_tables = bank["off_waves"] + len(table)
    new_off_wavedata = new_off_tables + len(tables) + pad_wd
    header = bytearray(bank["header"])
    struct.pack_into("<I", header, 4, VERSION)
    struct.pack_into("<I", header, 40, len(natives))          # n_waves
    struct.pack_into("<I", header, 44, bank["off_waves"])     # off_waves
    struct.pack_into("<I", header, 56, new_off_tables)        # off_tables (preserved!)
    struct.pack_into("<I", header, 60, new_off_wavedata)      # off_wavedata (16-byte aligned)
    struct.pack_into("<I", header, 64, len(blob))             # wavedata_size
    image = bytes(header) + bank["prefix"][HEADER:] + bytes(table) + tables + (b"\0" * pad_wd) + bytes(blob)
    if len(image) != total:
        raise ValueError("%s: rebuilt size %d != %d" % (src.name, len(image), total))
    return image


def jingle() -> bytes:
    """Pre-rendered 1-UP / invincibility / drowning jingles, mono SPU ADPCM.

    The three SSEQ renders are stereo at 32,728 Hz; they are downmixed and the
    stored rate is lowered until the whole bank fits 32 KiB (the brief's cap).
    The invincibility jingle keeps its loop; the other two are one-shots."""
    names = ["SEQ_1up", "SEQ_muteki", "SEQ_brethless"]
    srcs = [AUDIO / "music" / "z2b" / (n + ".wav") for n in names]
    for p in srcs:
        if not p.exists():
            raise SystemExit("jingle: missing %s" % p)
    tmp = OUT / "tmp"
    tmp.mkdir(parents=True, exist_ok=True)
    tracks = []
    for path in srcs:
        key = "jingle_" + path.stem
        pcm_path = tmp / (key + ".pcm.wav")
        subprocess.run([str(RENDERER), "aicadec", str(path), str(pcm_path)], check=True,
                       capture_output=True)
        rate, inter = sound.wav_pcm(pcm_path)
        body = pcm_path.read_bytes()
        pcm_path.unlink()
        channels = struct.unpack_from("<H", body, 22)[0]
        if channels == 2:
            pcm = [(inter[i] + inter[i + 1]) // 2 for i in range(0, len(inter) - 1, 2)]
        else:
            pcm = inter
        loop = path.stem == "SEQ_muteki"
        tracks.append({"name": path.stem, "rate": rate, "pcm": pcm, "loop": loop})
    total_samples = sum(len(t["pcm"]) for t in tracks)
    stored = 8000
    while True:
        est = sum(((round(len(t["pcm"]) * stored / t["rate"]) + 27) // 28) * 16 + 16 for t in tracks)
        if est + 16 + 34 * len(tracks) <= JINGLE_CAP or stored <= 2000:
            break
        stored -= 500
    records, blob = [], bytearray()
    for t in tracks:
        data = _encode(t["pcm"], t["rate"], stored, 0, t["loop"], tmp, "jingle_" + t["name"])
        blob.extend(b"\0" * (-len(blob) % 16))
        records.append(struct.pack("<I16sIIIHBx", int.from_bytes(hashlib.sha1(t["name"].encode()).digest()[:4], "little"),
                                   t["name"].encode()[:16].ljust(16, b"\0"), len(blob), len(data),
                                   round(len(t["pcm"]) * stored / t["rate"]), stored, t["loop"]))
        blob.extend(data)
    header = struct.pack("<8sHHI", b"PS1JINGL", 1, len(records), len(blob))
    image = header + b"".join(records) + bytes(blob)
    if len(image) > JINGLE_CAP:
        raise ValueError("JINGLE.SRB is %d B, over the %d B cap" % (len(image), JINGLE_CAP))
    return image


def build() -> dict:
    OUT.mkdir(parents=True, exist_ok=True)
    sources = sorted(SRC.glob("*.srb"))
    zones = [p for p in sources if p.stem.startswith("z")]
    core_src = SRC / "sys_a05.srb"
    if not zones or not core_src.exists():
        raise SystemExit("srb: the DC sfxbank output is missing")
    results = {}
    jobs = [(core_src, "CORE", CORE_CAP)] + [(p, "Z_" + p.stem.upper(), ZONE_CAP) for p in zones]
    for src, name, cap in jobs:
        image = convert(src, cap)
        (OUT / (name + ".SRB")).write_bytes(image)
        results[name] = {"bytes": len(image), "cap": cap}
    j = jingle()
    (OUT / "JINGLE.SRB").write_bytes(j)
    results["JINGLE"] = {"bytes": len(j), "cap": JINGLE_CAP}
    info = check()
    return {"banks": len(results), "bytes": info["bytes"], "waves": info["waves"], **results}


def check(expected: dict | None = None) -> dict:
    banks = 0
    total = 0
    waves = 0
    for path in sorted(OUT.glob("*.SRB")):
        data = path.read_bytes()
        if path.name == "JINGLE.SRB":
            magic, version, count, size = struct.unpack_from("<8sHHI", data, 0)
            if magic != b"PS1JINGL" or version != 1 or len(data) > JINGLE_CAP:
                raise ValueError("%s: bad jingle header" % path.name)
            pos = 16
            for _ in range(count):
                digest, name, off, length, samples, rate, loop = struct.unpack_from(
                    "<I16sIIIHBx", data, pos)
                if off + length > len(data) or length % 16 or not samples:
                    raise ValueError("%s: jingle record is out of bounds" % path.name)
                pos += 36
            banks += 1
            total += len(data)
            continue
        magic, version, sdat = struct.unpack_from("<4sI8s", data, 0)
        fields = struct.unpack_from("<14I", data, 16)
        n_waves, off_waves = fields[6], fields[7]
        off_tables = fields[10]
        off_data, data_size = fields[11], fields[12]
        if (magic != SRB_MAGIC or version != VERSION or off_tables != off_waves + n_waves * WAVE or
                off_data < off_tables + 2840 or off_data + data_size != len(data)):
            raise ValueError("%s: bad v3 header/tables" % path.name)
        order = list(data[off_tables + 256 + 256 + 724 + 19 + 33:off_tables + 256 + 256 + 724 + 19 + 33 + 16])
        if sorted(order) != list(range(16)):
            raise ValueError("%s: corrupt SrbTables order %r" % (path.name, order))
        cap = CORE_CAP if path.name == "CORE.SRB" else ZONE_CAP
        if len(data) > cap:
            raise ValueError("%s: %d B over cap %d" % (path.name, len(data), cap))
        for i in range(n_waves):
            off, samples, loop_start, timer, fmt, loop, nbytes, loop_block, _pad = struct.unpack_from(
                "<IIIHBBIHH", data, off_waves + i * WAVE)
            if fmt != FMT_SPU or nbytes == 0 or nbytes % 16 or off + nbytes > data_size:
                raise ValueError("%s: wave %d is malformed" % (path.name, i))
            if loop and (loop_block == 0 or loop_block >= nbytes // 16):
                raise ValueError("%s: wave %d loop block is out of bounds" % (path.name, i))
            waves += 1
        banks += 1
        total += len(data)
    info = {"banks": banks, "bytes": total, "waves": waves}
    if expected:
        for key in ("banks", "bytes", "waves"):
            if info[key] != expected.get(key):
                raise ValueError("srb: %s differs from the manifest (%r != %r)"
                                 % (key, info[key], expected.get(key)))
    return info
