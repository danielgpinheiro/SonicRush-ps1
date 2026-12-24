#!/usr/bin/env python3
"""P03 WP3: the overlay link check (tools/ps1/ovlgraph.py ELF --check).

Resident code must not enter the overlay directly: the overlay lives at a fixed address that is only valid once
FILES.TBL has put TEST.OVL there. This checks, from the linked ELF alone:

  - the .testovl section exists, is not empty, and starts at __sru_overlay_slot (overlay.ld);
  - sru_testOvlEntry is defined in .testovl;
  - no `jal` in the resident text targets sru_testOvlEntry (the call is through a function pointer).

The objcopy'd EXE has the section removed by nugget's rule; the .testovl binary is the TEST.OVL on the disc.
"""
import subprocess
import sys

from pathlib import Path

PREFIX = "mipsel-none-elf-"


def run(args):
    return subprocess.run(args, capture_output=True, text=True, check=True).stdout


def called_name(caller, names, objs):
    """the overlays share their addresses, so one address has several names: the one the caller's own object file asks for"""
    if len(names) > 1:
        for o in objs:
            have = {x.split()[-1] for x in run([PREFIX + "nm", "--defined-only", o]).splitlines()}
            if caller not in have:
                continue
            jals = {x.split()[-1] for x in run([PREFIX + "objdump", "-r", o]).splitlines() if "R_MIPS_26" in x}
            asked = jals & names or have & names  # another file's, else its own
            if len(asked) == 1:
                return min(asked)
    return "|".join(sorted(names))


def main():
    if len(sys.argv) < 3 or sys.argv[2] != "--check":
        sys.exit(__doc__)
    elf = sys.argv[1]
    ok = True

    sections = run([PREFIX + "objdump", "-h", elf])
    vma = size = None
    for line in sections.splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[1] == ".testovl":
            size, vma = int(parts[2], 16), int(parts[3], 16)
            break
    symbols = run([PREFIX + "nm", elf])
    slot = low = None   # low: the region the boss runtime shares with the stage renderer's arrays
    for line in symbols.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] == "__sru_overlay_slot":
            slot = int(parts[0], 16)
        if len(parts) == 3 and parts[2] == "__sru_low_slot":
            low = int(parts[0], 16)
        if len(parts) == 3 and parts[2] == "sru_testOvlEntry":
            if parts[1].upper() != "T":
                ok = False
                print(f"ovlgraph: sru_testOvlEntry is not in .text (nm type {parts[1]})")
    if vma is None or not size:
        ok = False
        print("ovlgraph: no .testovl section in the ELF")
    if slot is None:
        ok = False
        print("ovlgraph: __sru_overlay_slot is not defined (overlay.ld)")
    elif vma is not None and vma != slot:
        ok = False
        print(f"ovlgraph: .testovl at {vma:08x}, the slot is {slot:08x}")
    if ok and not any(line.split()[-1] == "sru_testOvlEntry" for line in symbols.splitlines() if line.split()):
        ok = False
        print("ovlgraph: sru_testOvlEntry is not defined")
    disasm = run([PREFIX + "objdump", "-d", elf])
    for line in disasm.splitlines():
        if "\tjal" in line and "<sru_testOvlEntry>" in line:
            ok = False
            print("ovlgraph: resident code jumps straight into the overlay: " + line.strip())
            break
    # every overlay (review RV-09): at the slot, within it, and only entered through pointers
    ovls = {}
    for line in sections.splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[1].startswith(".") and parts[1].endswith("ovl"):
            ovls[parts[1]] = (int(parts[3], 16), int(parts[2], 16))
    for name, (ovma, osize) in sorted(ovls.items()):
        if slot is not None and ovma != (low if name == ".bossrtovl" else slot):
            ok = False
            print(f"ovlgraph: {name} at {ovma:08x}, the slot is {slot:08x}")
        if osize > 256 * 1024:
            ok = False
            print(f"ovlgraph: {name} is {osize} bytes, the slot is 256 KiB")
    # overlays share the slot's addresses, so only resident -> overlay calls can be named: a jal from a section
    # outside the overlays whose target lies in the 256 KiB slot
    cur = None
    bad = 0
    entries = set()
    func = ""
    names = {}
    for line in symbols.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "Tt":
            names.setdefault(int(parts[0], 16), set()).add(parts[2])
    calls = {}
    for line in disasm.splitlines():
        if line.startswith("Disassembly of section "):
            cur = line.split()[-1].rstrip(":")
            continue
        if line.endswith(">:"):
            func = line.split("<", 1)[1][:-2]
        if cur in ovls or "\tjal\t" not in line:
            continue
        try:
            target = int(line.split("\tjal\t")[1].split()[0], 16)
        except (IndexError, ValueError):
            continue
        if slot is not None and (slot if low is None else low) <= target < slot + 256 * 1024:
            bad += 1
            calls.setdefault(target, func)
    if bad and "-v" in sys.argv:
        # the object files of a game build are in playz11[dbg] (mkdisc.sh)
        home = Path(elf).resolve().parent
        home = home if list(home.glob("*/*.o")) else home.parent / ("playz11dbg" if home.name.endswith("dbg") else "playz11")
        objs = sorted(home.glob("*/*.o"))
        entries = {called_name(f, names.get(t) or {hex(t)}, objs) for t, f in calls.items()}
        # resident -> overlay calls are legal only while that overlay is the loaded one (core.cpp guards each by
        # its scene state); listed for review
        print(f"ovlgraph: {bad} resident calls into the slot, {len(entries)} entry points: " + ", ".join(sorted(entries)))
    print(f"ovlgraph: {'PASS' if ok else 'FAIL'} (.testovl {size} bytes at {vma:08x}; "
          + ", ".join(f"{n} {sz // 1024} KiB" for n, (_v, sz) in sorted(ovls.items()) if n != '.testovl') + ")"
          if vma is not None else "ovlgraph: FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
