# game.h: the P5R confidant checks that the mod filters

`game.h` declares the two P5R checks that the mod filters, and the Futaba takeover roll that it patches. Each signature is a byte pattern for `core::findPattern`, with `??` for a byte that can change.

## Ability check

- `cmm_check_enable_func_signature`: the start of `CmmCheckEnableFunc`, which tells whether a confidant ability is active. Every battle and field check calls it, as do the `CMM_CHECK_ENABLE_FUNC(_DETAIL)` flowscript functions.
- `not_unlocked` (0): the result of `CmmCheckEnableFunc` for an ability that is not active. A result above 0 means active.

## Showtime check

- `get_showtime_index_signature`: the start of `GetShowtimeIndex`, which every battle check of a Showtime calls.
- `no_showtime` (-1): the result of `GetShowtimeIndex` for a pair without an unlocked Showtime. Otherwise, the result is the index of the pair in the game's Showtime table of 8 entries.

## Futaba takeover

- `futaba_takeover_roll_signature`: the roll in the All-Out Attack sequence that compares `rand() % 100` with a chance of 50 or 70%. On success, it runs `mov bl, 1` to switch to Futaba's bomb takeover; otherwise, it runs `xor bl, bl`.
- `futaba_takeover_mov_offset` (25): the offset in the match of the `B3` opcode of `mov bl, 1`.
- `mov_immediate_index` (1): the immediate value of `mov bl, 1` follows its opcode byte.

## Function types

- `CmmCheckEnableFunction`: `CmmCheckEnableFunc`; `function_id` is the ability ID.
- `GetShowtimeIndexFunction`: `GetShowtimeIndex`; `unit_a` and `unit_b` are the two party members of the pair.
