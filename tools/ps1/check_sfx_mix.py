"""Check a gameplay sound effect in paired SCPH-101 stereo captures with XA playing."""
import argparse
from array import array
import math
import sys
import wave


def read_pcm(path):
    with wave.open(str(path), "rb") as wav:
        if wav.getsampwidth() != 2 or wav.getcomptype() != "NONE":
            raise ValueError(f"{path}: expected PCM16")
        samples = array("h", wav.readframes(wav.getnframes()))
        if sys.byteorder != "little":
            samples.byteswap()
        return wav.getframerate(), wav.getnchannels(), samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("effect")
    parser.add_argument("control")
    parser.add_argument("reference", help="decoded Dreamcast effect PCM16 WAV")
    args = parser.parse_args()
    rate, channels, effect = read_pcm(args.effect)
    idle_rate, idle_channels, idle = read_pcm(args.control)
    ref_rate, ref_channels, ref = read_pcm(args.reference)
    if (rate, channels, len(effect)) != (idle_rate, idle_channels, len(idle)) or channels != 2:
        sys.exit("capture formats or lengths differ")
    onset = next((i for i, (a, b) in enumerate(zip(effect, idle)) if abs(a - b) > 8), None)
    if onset is None:
        sys.exit("no effect signal")
    count = round(len(ref) / (ref_rate * ref_channels) * rate) * channels
    if onset + count > len(effect) or not any(idle[onset:onset + count]):
        sys.exit("incomplete effect or silent music control")
    energy = sum((effect[i] - idle[i]) ** 2 for i in range(onset, onset + count)) / count
    reference = sum(v * v for v in ref) / len(ref)
    db = 10 * math.log10(energy / reference)
    print(f"Effect RMS {math.sqrt(energy):.0f}, reference {math.sqrt(reference):.0f}, delta {db:+.2f} dB")
    if abs(db) > 2.5:
        sys.exit("effect mix outside +/-2.5 dB")


if __name__ == "__main__":
    main()
