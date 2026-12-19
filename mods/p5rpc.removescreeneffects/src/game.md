# game.h: the P5R effect updates and the Palace security effect draw

`game.h` declares the P5R effect updates whose blurs the mod removes, and the draw of the Palace security effect. Each signature is a byte pattern for `core::findPattern`, with `??` for a byte that can change.

## Camera speed effect

- `camera_speed_effect_signature`: the start of the update of the field camera speed effect. It runs each frame while Joker sprints, fades the effect in and out, submits a radial blur scaled by the forward speed of the camera, and queues the white speed lines in Palaces.
- `camera_blur_call_signature`: code inside the camera speed effect that stores the blur color (white, alpha = intensity x 192), then calls the radial blur submit function.
- `camera_blur_call_offset` (49): the offset of that call in the match.
- `camera_speed_effect_length` (0x642): the size of the update function in bytes, checked against the calls.
- `camera_turn_call_signature`: code further down the camera speed effect, while the camera swings round. It stores the turn blur parameters (1.0, mode 1, white with an opacity from the turning speed), then calls the turn blur submit function.
- `camera_turn_call_offset` (31): the offset of that call in the match.

## Leap effect

- `dash_filter_update_signature`: the start of the update of the `fld_dash_filter` task. It runs each frame while Joker leaps to a target point, computes the effect intensity (also used for its speed lines), submits a radial blur, then queues the speed-line sprites.
- `dash_blur_call_signature`: code inside the dash filter update that stores the final blur parameters (color 0xC0FFFFFF, radius 900, strength, center), then calls the radial blur submit function.
- `dash_blur_call_offset` (34): the offset of that call in the match.
- `dash_filter_update_length` (0x1E2): the size of the update function in bytes, checked against the calls.

## Security effect draw

The draw and its level read are in `reverse-engineering.md`, section "Low security effect draw".

- `security_effect_draw_signature`: the start of the render callback of the task `fld_dng_filter` (P5R.exe+0x11C5590), which draws the Palace security effect.
- `flag_check_call_offset` (0x16E): the offset in the draw of the call of the flag check.
- `counts_load_offset` (0x1A8): the offset in the draw of the read of the count table.
- `counts_displacement_offset` (3): the position of the displacement in that read.
- `level_compare_offset` (0x1AF): the offset in the draw of the comparison of the level.
- `second_meter_flag` (0x50000016): the flag that selects `second_security_count`.
- `security_count` (0x83), `second_security_count` (0x87): the COUNT indexes of the security level.
- `low_security_limit` (60): the draw shows the low security effect below this level.
- `call_opcode` (0xE8): the opcode of the x86 `call rel32`.

## Noise blur

The class table is in `reverse-engineering.md`, section "Noise blur".

- `effect_name_signature`: the function that returns the name of a post-effect class from the GFD post-effect table.
- `table_lea_offset` (2), `table_lea_length` (7): the offset and length of the `lea rcx, [rip + table]` in the match.
- `effect_class_size` (0x50): the size of one class in the table.
- `class_submit_offset` (8): the offset of the submit function in a class.
- `noise_blur_class_index` (3): the index of the noise blur class in the table.
- `noise_blur_class_name`: the name of that class in UTF-8 (ノイズブラー, "noise blur").

## Blur effects

- `BlurEffect`: one effect whose blur can be removed, and the signatures that find it in the game code.
  - `name`: the effect name in the log.
  - `function_signature`: the start of the update function.
  - `call_signature`: the code around the blur submit call.
  - `call_offset`: the offset of the call in the match of `call_signature`.
  - `length`: the size of the update function in bytes.
- `blur_effects`: the camera speed effect and the leap effect.
- `blur_effect_count`: the number of entries in `blur_effects`.
- `sprint_effect_index` (0): the index of the camera speed effect in `blur_effects`.

## Function types

- `CameraSpeedEffectFunction`: the update of the camera speed effect; its second argument is not used.
- `DashFilterUpdateFunction`: the update of the `fld_dash_filter` task.
- `SubmitBlurFunction`: both submit functions queue one post-effect pass for the current frame: the radial blur (command 0, shared by every effect that blurs the screen) or the turn blur (command 8).
- `SecurityEffectDrawFunction`: the render callback of `fld_dng_filter`.
- `FlagCheckFunction`: the game's flag check, which returns true when `flag` is set.
- `NoiseBlurSubmitFunction`: the submit function of the noise blur class.
