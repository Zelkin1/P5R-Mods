# game.h: the battle setup of P5R and the battle request fields

`game.h` declares the battle setup function that the mod hooks, and the fields of the battle request that it reads. The setup and the request layout are in `reverse-engineering.md`, section "Battle request and setup".

## Battle setup

- `setup_battle_signature`: a byte pattern inside the battle setup, for `core::findPattern`. It starts `setup_signature_offset` bytes into the function, because another mod that hooks the function first replaces its first bytes with a jump.
- `setup_signature_offset` (0x1D): the offset of the pattern match from the start of the battle setup.
- `start_type_load_offset` (0x400): the offset in the battle setup of `movzx ecx, word [rdi + 2]`, the read of the start type from the request.

## Battle request fields

- `start_type_offset` (2): the 16-bit start type of the battle. The field is not aligned.
- `encounter_offset` (4): the 32-bit encounter ID.
- `normal_start` (0): the start type of a battle without an advantage.
- `player_advantage_start` (2): the start type of a battle that the player starts with an ambush. The meaning of each value is in `reverse-engineering.md`, section "Meaning of the battle start type".

## Function types

- `SetupBattleFunction`: the battle setup; `battle` is the battle object that it fills, and `request` the battle request.

## Wrappers

- `readStartType`: returns the start type of a battle request.
- `readEncounter`: returns the encounter ID of a battle request.
- `writeStartType`: stores a start type in a battle request.
