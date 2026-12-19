# game.h: the places in the P5R code that play the turn-start recovery sound

`game.h` declares the three places in the battle code that play the recovery sound at the start of a turn, and the bytes that silence each one.

## Patch bytes

- `five_byte_nop`: `nop dword ptr [rax+rax*1+0]`, one 5-byte instruction, so that no thread can pause inside the patch. It replaces a 5-byte `call` of the sound function.
- `jmp_short_opcode`: the opcode of `jmp rel8`, in place of the `je` that jumps over the sound call.

## Sound sites

- `SoundSite`: a place in the game code that plays the recovery sound.
  - `name`: the name of the place in the log lines.
  - `signature`: a byte pattern for `core::findPattern` around the sound call.
  - `offset`: the position of the patched instruction in the match.
  - `patched`: the bytes that silence the place.
- `sound_sites`: the three places that play the recovery sound at the start of a turn. Each one loads the value 0x107 before the sound call: `mov ecx` in the first two, `mov r8d` in the third. TODO: confirm that 0x107 is the sound ID.
- `sound_site_count`: the number of entries in `sound_sites`.
