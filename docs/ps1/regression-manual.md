# Sonic Rush PS1 — Checks by hand

Status: active
Scope: sonic-rush

What the automatic tests cannot judge (`docs/ps1/REGRESSIONS.md`, level 5). Do it before a release and after a change to
the part it names. Disc: the debug disc (`tools/ps1/mkdisc.sh playmenudbg`) or the release disc, on DuckStation with the
SCPH-101 BIOS; the Dreamcast version of the same act is the reference picture. Write the result and the date in the entry.

| Entry | Where, and what to do | Right | Wrong | State |
|---|---|---|---|---|
| REG-057 | Leaf Storm act 1: grab the hanging ropes and swing | The rope bends and swings with the player as on the Dreamcast | The rope jumps, is stiff, or leaves the hands | fixed |
| REG-058 | Mirage Road act 1 (`story=2,0,0`): stand still, then run, and watch the far background | It shimmers softly in thin lines | Blocks, black lines or a still picture | fixed |
| REG-059 | Night Carnival act 1 (`story=3,0,0`): pass the street lamps | The light of each lamp sits on its post | The light is moved, square or missing | fixed |
| REG-060 | Night Carnival act 1: hang on the hooks | The hook turns round its upper end | It turns round its middle or a corner | fixed |
| REG-061 | Huge Crisis act 1 (`story=4,0,0`): use a crane | Arm, rope and hook stay together | Parts are apart, or in the wrong order | fixed |
| REG-062 | Water Palace act 1 (`story=1,0,0`): go under water, stand still, go up again | The tint starts exactly at the water line; the background waves | Black lines, a second line, a background that jumps | fixed |
| REG-063 | Altitude Limit act 1 (`story=5,0,0`): use the parachute and the lift platforms | Clean edges | A white line round them | fixed |
| REG-045 | Leaf Storm act 1: boost for two seconds with the bright sky behind | A trail that gets thinner and fainter to its end | It ends early or has a hard edge | fixed |
| REG-083 | `story=0,2,0`: watch Sonic in the talk before the boss, hands and feet above all | Hands stay in front of or behind the body | They flicker through the body | fixed |
| REG-086 | Water Palace act 1: look at the player under water | Tinted like the scene | Full bright colours | fixed 2026-12-24, not yet seen by the user |
| REG-080 | Any boss: hit it once | It blinks; weak parts blink | No change of colour | fixed |
| REG-104 | Water Palace's boss: listen while the picture rate is low | Each hit is heard with its picture | Sounds late or lost | fixed 2026-12-24 (a5fbc66f), by ear not yet |
| REG-094 | Start an act and open the lid while it loads; read the text; close the lid, press START | A blue screen says that the disc cannot be read; START goes on with the loading | A black or frozen screen, or an act without objects | fixed 2026-12-24 |
| REG-114 | Zone 7's boss and the final boss (`story=6,2,0`, `story=7,2,0`): fight until the talk starts | The fight stops, the talk runs, the fight goes on | No talk, or the fight does not come back | fixed 2026-12-24 |
| REG-147 | The final boss and Water Palace's boss: watch the sky, the water and the beams | They fade, change colour and flow | Still, plain or opaque parts | fixed 2026-12-24 |

On a console (never done so far; see `docs/ps1/p17-report.md`): boot from a CD-R, one act of each zone, one boss, one
Special Stage, a race with two pads, a save, a load, and the vibration.
