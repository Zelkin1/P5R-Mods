# game.h: the P5R navigator classes and battle routines

`game.h` declares the navigator classes and battle routines of P5R that the mod hooks, and the data that they share. The classes and their vtable slots are in `reverse-engineering.md`, sections "Navigator classes" and "Vtable slots". Each signature is a byte pattern for `core::findPattern`, with `??` for a byte that can change.

## Battle routines

- `play_navigator_line_signature`: the start of the per-frame line routine `PlayNavigatorLine`, which the per-frame loop of the battle calls. The routine and its "finished" result come from Press Turn Project's No Navigator Chatter.
- `line_finished` (2): the result of `PlayNavigatorLine` when the line is finished; the routine then frees the entry. The other results are 0 (call again), 1 (waiting) and 3 (busy).
- `makoto_gives_analysis_signature`: the start of `MakotoGivesAnalysis`, which returns true when Makoto voices the analysis comment instead of the navigator.

## Navigator object

The navigator object starts with its vtable pointer and stores its queued lines in a linked list. Each node starts with `{ next, prev }`, and the line entry follows.

- `vtable_offset` (0): the vtable pointer of the navigator object.
- `list_head_offset` (0x10), `list_tail_offset` (0x18): the first and final nodes of the line list.
- `node_next_offset` (0): the next node in a list node.
- `node_payload_offset` (0x10): the line entry in a list node.

## Queued line entry

The event handlers write the entry, and the per-frame line routine reads it.

- `message_id_offset` (0x08): `int`, the index of the line in the message file of the navigator.
- `speaker_offset` (0x14): `short`, the character that speaks the line.
- `phase_offset` (0x24): `int`, 0 during the delay before the line, 1 during the line.
- `step_offset` (0x28): `ushort`, the step in phase 1; 0 while nothing is shown yet.
- `current_navigator_id` (-1): the speaker value for the current navigator.

## Characters

- `morgana_id` (3), `makoto_id` (6), `futaba_id` (8), `akechi_id` (9): the character IDs that the battle uses as navigator and speaker IDs.

## Event slots and messages

- `party_status_slot` (10): the navigator vtable slot of the party-status event, which covers ailments and the boost that a Baton Pass gives.
- `knockdown_slot` (13): enemies knocked down, by any cause.
- `critical_hit_slot` (17): a critical hit on an enemy.
- `analysis_slot` (60): an enemy analyzed; the comment plays at once.
- `baton_pass_slot` (62): a Baton Pass made.
- `first_boost_message` (749), `last_boost_message` (754): the messages of the Baton Pass boost in the party-status event.
- `first_hint_message` (442), `last_hint_message` (457): the weakness hints that the navigator gives after RB. Vtable slots 29 to 39 queue these hints and no other lines (`reverse-engineering.md`, section "Weakness hints").
- `morgana_boast_message` (374): Morgana's "Ha! It's almost scary how good I am!" (`reverse-engineering.md`, section "Knockdown lines and Morgana's boast").

## Function types

- `EventHandlerFunction`: a navigator event handler. Every replaced handler takes and forwards six arguments: `self`, `battle`, two register arguments and two stack slots. The Baton Pass handler reads one stack argument, and the others read none. The roles of `argument_3` to `argument_6` are unknown.
- `PlayNavigatorLineFunction`: `PlayNavigatorLine`; `entry` is the queued line entry.
- `MakotoGivesAnalysisFunction`: `MakotoGivesAnalysis`; its first argument is not used.

## Wrappers

- `readVtable`: returns the vtable of a navigator object.
- `readListHead`: returns the first node of the line list of a navigator, or null.
- `readListTail`: returns the final node of the line list of a navigator, or null.
- `readNextNode`: returns the next node in a line list, or null.
- `findNodeEntry`: returns the line entry of a list node.
- `readMessageId`: returns the message index of a queued line entry.
- `readSpeaker`: returns the character that speaks a queued line entry.
- `isLineShown`: tells whether a part of a queued line entry was shown or voiced: phase 1 with a step other than 0, or a phase other than 0 and 1.
