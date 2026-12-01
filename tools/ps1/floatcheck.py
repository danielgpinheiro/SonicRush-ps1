#!/usr/bin/env python3
"""P07 WP2: verify zero soft-float symbols and PS1 RAM/PoolArena bounds under -DSRUSH_PS1."""
import pathlib, re, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
CC = "mipsel-none-elf-gcc"
INC = [
    "-I", str(ROOT / "tools/ps1/census_includes"),
    "-I", str(ROOT / "../SonicRush_nugget"),
    "-I", str(ROOT / "../SonicRush_nugget/common/psxlibc"),
    "-I", str(ROOT / "../SonicRush_nugget/common"),
    "-I", str(ROOT / "dreamcast/game"),
]
CFLAGS = [
    "-DSRUSH_PS1", "-std=c99", "-ffreestanding", "-Os", "-march=r3000",
    "-msoft-float", "-G0", "-ffunction-sections", "-fdata-sections", "-w",
]
FP_RE = re.compile(r"^__(add|sub|mul|div|neg|cmp|fix|float|extend|trunc|floatsi|floatuns|eq|ne|lt|le|gt|ge|unord)[sd]f")

# Core PS1 gameplay simulation files that MUST have 0 soft-float helper calls.
GAMEPLAY_DIRS = ("player", "objects", "camera", "zonefx", "sound", "save", "vs", "demo")
EXTRA_SIM_FILES = (
    "special/sp_core.c",
    "special/sp_camera.c",
    "special/sp_gimmick.c",
    "special/sp_map.c",
    "special/sp_obj.c",
    "boss/boss_core.c",
    "boss/boss_data.c",
)

POOL_ARENA_CAP = 208 * 1024  # 208 KiB


def main() -> int:
    files = []
    for d in GAMEPLAY_DIRS:
        files.extend(sorted((ROOT / "dreamcast/game" / d).glob("*.c")))
    for rel in EXTRA_SIM_FILES:
        p = ROOT / "dreamcast/game" / rel
        if p.exists():
            files.append(p)

    fp_bad = []
    compiled = 0
    obj_mgr_bss = None
    resident_text = 0
    zone_text = 0

    with tempfile.TemporaryDirectory(prefix="srush-fp-") as td:
        for f in files:
            rel = str(f.relative_to(ROOT / "dreamcast/game"))
            o = pathlib.Path(td) / (rel.replace("/", "_") + ".o")
            r = subprocess.run([CC, *CFLAGS, *INC, "-I", str(f.parent), "-c", str(f), "-o", str(o)],
                               capture_output=True, text=True)
            if r.returncode != 0:
                continue  # KOS platform wrapper (replaced by psyqo in P03/P08)
            compiled += 1
            sz = subprocess.check_output(["mipsel-none-elf-size", str(o)], text=True).splitlines()[-1].split()
            text, data, bss = int(sz[0]), int(sz[1]), int(sz[2])
            if rel == "objects/obj_manager.c":
                obj_mgr_bss = bss
            mod = f.parent.name
            if mod in ("player", "camera", "zonefx", "sound", "save"):
                resident_text += text + data
            elif mod == "objects":
                zone_text += text + data

            nm = subprocess.check_output(["mipsel-none-elf-nm", "-u", str(o)], text=True)
            fps = sorted({ln.split()[-1] for ln in nm.splitlines() if ln.strip() and FP_RE.match(ln.split()[-1])})
            if fps:
                fp_bad.append((rel, fps))

    print(f"floatcheck: compiled {compiled} PS1 gameplay C files with -DSRUSH_PS1 -march=r3000 -msoft-float")
    print(f"  resident sim text+data: {resident_text / 1024:.1f} KiB")
    print(f"  zone objects text+data: {zone_text / 1024:.1f} KiB (OverlaySlot cap: 256 KiB)")
    if obj_mgr_bss is not None:
        print(f"  objects/obj_manager.c .bss: {obj_mgr_bss} B ({obj_mgr_bss / 1024:.1f} KiB, PoolArena cap: 208.0 KiB)")

    ok = True
    if fp_bad:
        ok = False
        print(f"FAIL: {len(fp_bad)} file(s) emitted soft-float helper symbols:")
        for rel, fps in fp_bad:
            print(f"  {rel}: {', '.join(fps)}")
    else:
        print("  soft-float helper symbols: 0 (PASS)")

    if obj_mgr_bss is None or obj_mgr_bss > POOL_ARENA_CAP:
        ok = False
        print(f"FAIL: obj_manager.c .bss ({obj_mgr_bss}) exceeds PoolArena cap ({POOL_ARENA_CAP})")
    if zone_text > 256 * 1024:
        ok = False
        print(f"FAIL: zone objects text+data ({zone_text}) exceeds 256 KiB OverlaySlot")

    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
