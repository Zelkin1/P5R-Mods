# game.h: the P5R functions that set and show the Palace security level

`game.h` declares the P5R functions that set and show the Palace security level, and the data that they use. Each signature is a byte pattern for `core::findPattern`, with `??` for a byte that can change.

## Security setter

- `set_alert_signature`: the start of the security setter (`SetAlertFunction`). It clamps the value to 0-100, then raises it to the calling-card minimum.
- `flag_check_call_offset` (0x2D): the offset in the setter of `call BIT_CHK` for flag 0x20000050, the game's flag check.
- `counts_load_offset` (0x66): the offset in the setter of `mov edx, [r8+rsi*4+counts]`, the read of the count table, with `r8` holding the image base.
- `counts_displacement_offset` (4): the position of the 32-bit displacement in that instruction, after the REX, opcode, ModRM and SIB bytes.
- `meter_owner_load_offset` (0x6E): the offset in the setter of `mov rax, [rip+owner]`, the read of the meter owner object.
- `meter_load_offset` (0x75): the offset in the setter of `mov rcx, [rax+0x48]`, the read of the security meter from its owner.
- `mov_rip_length` (7): the length of `mov rax, [rip+disp32]`.

## Other functions

- `set_count_signature`: the start of the generic COUNT setter (`SetCountFunction`), up to its store into the counts.
- `refresh_alert_hud_signature`: the start of the security meter refresh (`RefreshAlertHudFunction`).
- `activate_meter_signature`: the start of the function that turns the security meter on or off (`ActivateMeterFunction`).
- `show_meter_signature`: the start of the function that fades the security meter in or out (`ShowMeterFunction`). The FLD_ALERT_VISIBLE script command uses it.
- `check_dungeon_signature`: the handler of the FLD_CHECK_DUNGEON script command: `call GetField`, `mov rcx, [rax+0x48]`, `movzx eax, word [rcx+major]`, then true for the field majors 100-199 (the Palaces).
- `field_getter_call_offset` (4): the offset in the handler of `call GetField`.
- `major_load_offset` (0x17): the offset in the handler of `movzx eax, word [rcx+major]`.
- `major_displacement_offset` (3): the position of the displacement in that instruction, after the `0F B7 81` opcode and ModRM bytes.

## Game values

- `alert_count` (0x83): COUNT 131, the security level in the Palaces.
- `other_alert_count` (0x87): COUNT 135, the security level while flag 0x50000016 is set.
- `calling_card_flag` (0x20000050): the BIT_CHK flag that the game sets when the calling card is sent.
- `calling_card_minimum` (80): the lowest security level of the game while `calling_card_flag` is set.
- `dungeon_first` (100), `dungeon_last` (199): the first and last field major IDs of the Palaces, as FLD_CHECK_DUNGEON tests them.
- `meter_on_screen` (1): the bit of `AlertMeter::flags` that is set while the meter is on screen.
- `meter_on` (1): the bit of `AlertMeter::state` that is set while the meter is on.
- `max_level` (100): the game clamps the security level to 0-100.

## Field offsets

- `field_work_offset` (0x48): the work data pointer of the current field object.
- `meter_offset` (0x48): the security meter pointer of the meter owner. `isSetterAsExpected` checks the same displacement in the setter.

## Function types

- `SetAlertFunction`: the security setter; `index` is an index in the game's count array, and `value` the new level. TODO: confirm the meaning of its result.
- `SetCountFunction`: the generic COUNT setter.
- `RefreshAlertHudFunction`: the security meter refresh. TODO: confirm the meaning of its result.
- `ActivateMeterFunction`: turns the security meter on or off.
- `ShowMeterFunction`: fades the security meter in or out.
- `FlagCheckFunction`: BIT_CHK, which returns a value other than 0 when `flag` is set.
- `GetFieldFunction`: returns the current field object, or null.

## Security meter

`AlertMeter` is the game's security meter (its alert HUD object), limited to the fields that the mod uses. The static asserts check the offsets.

- `flags` (0x04): bit 0 is set while the meter is on screen. A refresh that finds a change while the bit is clear brings the meter up.
- `state` (0x08): bit 0 is set while the meter is on, and the game then draws its Palace texture.
- `alpha` (0x44): the opacity of the meter.
- `shown` (0x48): the drawn value. The game copies `count` here when it shows the meter or turns it on.
- `second_shown` (0x4C): the drawn value of the second value pair.
- `count` (0x50): the count value that the meter read most recently.
- `from` (0x54): the value that a refresh animates from. A refresh that finds it different from `count` shows the change.
- `second_count` (0x58), `second_from` (0x5C): the second value pair, which the refresh compares the same way.

## Wrappers

- `findMeter`: returns the security meter of the meter owner object, or null while the game has none.
- `readFieldWork`: returns the work data of the current field object, which can be null.
