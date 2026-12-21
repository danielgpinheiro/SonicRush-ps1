# P16 Report — Memory Card & DualShock Vibration

**Status:** DONE (2026-12-21) in the emulators; not tried on a console. Progress, records, language and the vibration
setting are saved in one block of a standard memory card, and the game vibrates a DualShock.
Brief: `docs/ports/sonic-rush/execution/p16-memory-card.md` (decisions D16-1 … D16-12).

## 1. The save

- **File** `BESLES-00000SRUSH`, one block (8 KiB): frame 0 title, frame 1 icon, generation A at frames 4–10,
  generation B at 36–42. A generation is a 32 B header (`SRMC`, version, length, counter, language, vibration, CRC-32)
  and the exact 788 B `gSaveData` of the DS game. The DS backup image (8,012 B) stays in RAM and is rebuilt from it.
- **A save** checks that the card still holds the file and the generation last loaded or saved, writes the *other*
  generation, reads it back, and only then counts it as the newest: 16 sectors, one every second vertical blank,
  about half a second. A small line says "SAVING…"; the menus keep running.
- **When**: every commit of the DS game's own (`SaveData_Commit`). One made while the menus are not loaded (after a
  cutscene) goes to the card when they open; one pending when the menus close is finished first. A changed language or
  vibration setting is saved after 1.5 s of rest.
- **Code**: `ps1/save/card_ovl.cpp` in `MENUS.OVL` (212 → 224 KiB of the 256 KiB slot, debug build). Resident: 20 B of
  state, the vibration code, and no card driver. The sector transfer is psyqo's polled one with every wait bounded.

## 2. What the player is told

Six languages (Japanese in kana), SELECT changes the language on the spot. Slot 1 first, then slot 2.

| Situation | Screen | Choices |
|---|---|---|
| card with room, no save | asks before creating the file | yes / no |
| no card, unformatted, full | progress will not be saved | continue / retry |
| newest generation damaged | the one before was restored (the next save repairs the pair) | continue |
| both damaged | start new save data? | yes / no |
| a save failed | check the card | retry / continue |
| another card with its own Sonic Rush save | overwrite it? | yes / no |

The game never formats a card and never writes to one it was not allowed to.

## 3. Vibration

- `ps1/platform/pad.cpp`: the DualShock is unlocked one packet a vertical blank (43h, 4Dh, 43h) and again after the pad
  is reconnected or its Analog button resets it. Older pads get the one-motor method (`40h 01h`).
- Large motor: boost, damage, death, launch out of a cannon, boss hits, screen shakes (scaled with the shake). Small
  motor: pulses on rails and in Tension Rush. None in the attract demos; pause stops it. Pulses are counted by the
  vertical-blank poll, so one ends even while a load blocks the main loop.
- SELECT on the Options list switches it (a line at the bottom says so).
- In analog mode the left stick also works as the d-pad.

The DS game has no vibration: these events are the port's choice (brief WP3), and how they feel needs a real pad.

## 4. Checks

| Check | Result |
|---|---|
| `tools/ps1/card_test.sh` (DuckStation SCPH-101, 27 s) | 19 / 19: create, no card, unformatted, full, slot 2, progress saved and loaded with the same CRC by a new boot, newest / both generations damaged, pulled while saving, put back, swapped card |
| PCSX-Redux `-2mb` | creates a file and loads it in a second boot; loads the DuckStation save (CRC `ac09ff98`) |
| SCPH-101 card manager | icon and title shown |
| Motor bytes (`SRDEBUG rumble=1`) | DualShock unlocked; rail, boost, shake and death traced, pause stops them; digital pad gets the old method. Damage, cannon and boss-hit pulses were not seen in a trace |
| Menus soak | 20 cycles, drift 0, guard 0 |
| Every act 1 and 2, both characters, booted | 36 / 36 with their objects, no heap request refused |
| Bosses booted on the full disc | all nine load; with Blaze 4, 5, 6, 7, F and the extra boss on the final loader, the others before it |
| Host suites | sim 15 / 15, menus 223 / 223, cutscene 2,684 / 2,684, unit tests OK |
| Static gates | COP2 0 violations, soft-float 0, overlay graph PASS, `dist` built |

The pulled and the swapped card are simulated in the driver (`SRDEBUG cardfail=N`, `cardswap=1`): DuckStation's test
host cannot change a card during a run.

## 5. Found on the way

- `extract/eur/banner/*.png` have red and blue exchanged. The card icon converter corrects it; the Dreamcast port's VMU
  icon is built from the same files and is probably wrong there.
- `SRDEBUG story=` started the menus instead of the stage for acts 1 and 2 (P15 used it on bosses only): fixed.
- **Leaf Storm runs at 48–58 fps, not 60, in the debug build on DuckStation**, in play and in the attract demo. The
  build before P16 (`6ae4a4eb`) measures the same, so it is not from this phase. Ledger RV-77.

- **The final boss had never loaded on the full disc**, only on its own test disc: its smaller player pack was not
  mastered. Fixed for both characters, with boss 7's pack (RV-78). It drops some primitives (RV-80, P12b).
- **Blaze's z61 lost its objects** from this phase's 2 KiB of resident growth. Fixed by letting the heap spill use the
  free end of the overlay slot (RV-79).

Both came from booting every act instead of one heavy stage: P18's suite needs that sweep.

## 6. Test aids

`tools/ps1/rushcard.py` (card images: format, raw, fill, show, save, corrupt, icon); `ds_play.sh --card IMAGE --card2 IMAGE
--analog`; `SRDEBUG` keys `card=0` (no card screens), `cardfail=N`, `cardswap=1`, `rumble=1`.
