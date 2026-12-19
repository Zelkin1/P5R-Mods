# Navigator battle lines: reverse engineering notes

These are the facts about the Steam `P5R.exe` that Quiet Navigator uses. Addresses are virtual addresses at
the image base 0x140000000, unless a line says "file offset".

## Navigator classes

- Each navigator is a C++ class: `btl::support::MORGANA`, `FUTABA` and `AKECHI`, derived from
  `btl::InfoSupport`. Their vtables are at 0x14198c940, 0x14198c318 and 0x14198c000, with 99 slots each.
- The battle object keeps the current navigator at offset 0x350. Battle code calls
  `navigator->vtable[slot](navigator, battle, ...)` for each event.
- `QueueLine` (0x140b38a10) appends a line entry at the tail of the navigator's list (object offset 0x18).
  The per-frame line routine (0x140b35170) then plays the entries in order.

## Vtable slots

The slot numbers are the same in the three classes. Message indexes are the same for the three navigators.

| Slot | Event | Message indexes |
| --- | --- | --- |
| 3 | Joker knocked out | |
| 5, 6 | Party member down | |
| 10 | Party status: ailments, and the boost that a Baton Pass gives | Boost: 749-754 |
| 12 | Enemies defeated | |
| 13 | Enemies knocked down | 345-380 (see below) |
| 15 | Miss | |
| 16 | Weakness hit | |
| 17 | Critical hit on an enemy | |
| 18 | Enemy escaped | |
| 20 | All-Out Attack prompt ("Finish 'em!") | 439-441 |
| 21-25 | Escape attempt ("We're getting out of here!") | 432, 434-437 |
| 29-39 | Weakness hints after RB | 442-457 |
| 60 | Enemy analyzed; the comment plays at once | |
| 61 | Gun reaction | |
| 62 | Baton Pass made | 743-748, and Royal lines from 930 |

Slots 27 and 28 are empty functions (`ret 0`).

### Weakness hints (slots 29-39)

The battle UI handler (0x140a985a0) is the only caller of these slots. It is listed in a state table
(reference at 0x15805f934). It selects the slot from the chosen skill and from UI flags at offsets 0x16a0 to
0x16a5, and it moves the skill-list cursor. TODO: confirm which input starts this state. The line texts match
the hints that RB gives.

| Slot | Message indexes | Morgana's English line |
| --- | --- | --- |
| 29 | 442-444, picked at random | "Maybe you can hit their weak point?" |
| 30 | 445-447, picked at random | "We can't hit the enemy's weak spot right now..." |
| 31 | 448 | "The enemy's terrified! I think now's the time for that move!" |
| 32 | 449 | "Gunshots should hit its weakness!" |
| 33 | 450 | "If you do a Baton Pass, you might be able to hit their weakness!" |
| 34 | 451 | "This move should work!" |
| 35 | 452 | "Guns should work fine!" |
| 36 | 453 | "It's weak to Physical attacks!" |
| 37 | 454 | "Physical attacks should work!" |
| 38 | 455 | "We've got some options, but we'd better find a weakness." |
| 39 | 456-457, picked at random | "I don't know their weakness..." |

Each slot queues its line for the current navigator (speaker -1). A slot queues nothing when the first active
line in the list is already one of its own lines.

### Knockdown lines and Morgana's boast

In the English Morgana file, messages 345-380 are knockdown lines in groups of nine: 345-353 for four enemies,
354-362 for three, 363-371 for two, and 372-380 for one. Each group has one line for each party member, in the
order Joker, Skull, Mona, Panther, Fox, Queen, Noir and Crow, and then a general line. The groups were found from
the line texts. TODO: confirm in the code that slot 13 is the only slot that queues them.

| Message index | Line | Morgana's English text |
| --- | --- | --- |
| 372 | `btl_support_03_373` | "Whoooaaa! Looking cool, Joker!" |
| 373 | `btl_support_03_374` | "You did it, Skull!" |
| 374 | `btl_support_03_375` | "Ha! It's almost scary how good I am!" |
| 375 | `btl_support_03_376` | "Let's see that again, Panther!" |
| 380 | `btl_support_03_381` | "Nice! The enemy's down!" |

- Message 374 is the line for Morgana himself. Futaba and Akechi use the same index for their line about Mona:
  "One enemy on the floor! Bona fide Monafied!". For this reason, the switch for Morgana's boast also checks that
  the speaker is Morgana.
- In every language, the line starts with the same voice function code: `F7 61 09 01 02 01 00 00 78 02 01 01 01 01`.
  Its fourth argument (`78 02`) is 375, the number in the line name. This argument goes up by one from line to
  line, so it selects the voice cue. Morgana's battle voices are in the `spt01` bank. TODO: confirm cue 375 in
  that bank.

## Message files

- Lines are named `btl_support_NN_LLL`. `NN` is the character ID of the navigator (03 Morgana, 08 Futaba,
  09 Akechi), and `LLL` is the message index + 1.
- `P5R.exe` contains the navigator message files of every language, with 1092 lines for each navigator. The
  English Morgana file starts at file offset 0x1f718f8 (`btl_support_03_001`).
- Each line entry starts with its name in 24 bytes. Big-endian fields follow: the line count (2 bytes), the
  speaker (2 bytes), one 4-byte offset for each line, and the text size (4 bytes). The text follows.
- In the text, bytes below 0x80 are ASCII. A byte from 0xF0 starts a function code. The code is 2 bytes long
  and is followed by (low 4 bits of its first byte × 2 − 2) argument bytes. Other bytes start a 2-byte character.
- Each argument of a function code has 2 bytes, low byte first, and each byte holds its value + 1. For example,
  `78 02` is 0x77 + 0x01 × 256 = 375.
