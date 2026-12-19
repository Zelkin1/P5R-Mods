# Remove Screen Effects: reverse-engineering notes

Addresses are for the Steam P5R.exe, which always loads at 0x140000000.

## Low security effect draw

The render callback of task `fld_dng_filter` (P5R.exe+0x11C5590) draws the Palace security
effect. Its update pulses one layer on a 4-second cycle. The draw colors all layers by the
security level: cyan below 60%, then yellow, orange, and red at 90%.

The draw reads the level in three steps:

| Offset in the draw | Instruction | Use |
| --- | --- | --- |
| +0x16E | `call` of the flag check | picks the security COUNT |
| +0x1A8 | `mov eax, [rdx+rax*4+counts]` | reads the COUNT; `rdx` holds the image base, and the displacement follows the opcode, ModRM, and SIB bytes (+3) |
| +0x1AF | `cmp` with 60 | selects the low security look |

The draw first looks the COUNT up in a 2-entry table at P5R.exe+0x188E4D0, which holds only
COUNTs 14 and 15. COUNT 135 (0x87) replaces COUNT 131 (0x83) while flag 0x50000016 is set.

## Noise blur

In a Palace, a noise blur runs every frame with changing strength and alpha. Dropping every
noise blur stopped the slow Palace pulse in a probe measurement.

No direct call of the noise blur submitter exists. GFD post-effect objects submit through a
class table at P5R.exe+0x1DE23D0:

| Field | Value |
| --- | --- |
| Class size | 0x50 bytes |
| Class name | pointer at +0x00 |
| Submit function | pointer at +0x08 |
| Noise blur class | index 3, name "ノイズブラー" in UTF-8 |

The class name getter (P5R.exe+0x24BAD0) loads the table address with `lea rcx, [rip + table]`
at +2. TODO: confirm in game that the noise blur class is the only source of the pulse.

Outside a Palace, the security COUNT still holds the level of the most recent Palace. The
security effect draw runs every frame in a Palace, so that the mod treats the player as in a
Palace only within 500 ms of that draw.
