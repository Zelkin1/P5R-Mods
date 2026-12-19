# game.h: the P5R and CRI code that the performance fixes patch

`game.h` declares the P5R and CRI code that the three performance fixes patch, and the data that they read. Each signature is a byte pattern for `core::findPattern`, with `??` for a byte that can change.

## Sound bank release

- `slot_release_signature`: code in the game's release of a sound slot: the check of the slot type, then `call criAtomExAcb_Release` with the bank at `[rsi + r14 + 0x220]`, where `rsi + r14` is the slot.
- `release_call_offset` (0x1F): the offset of `call criAtomExAcb_Release` in the match.
- `release_async_signature`: the start of `criAtomExAcb_ReleaseAsync(acb, callback, object)` in CRI ADX2 2.22. It marks the bank, and the CRI server thread releases it later.
- `release_signature`: the start of `criAtomExAcb_Release(acb)` and its wait loop: stop the voices, check, run the server, `Sleep(10)`.
- `slot_type_offset` (8): the type of a sound slot: 0 for a bank loaded from its .acb and .awb files, 1 for a bank in game memory, and 2 for another kind that the game releases elsewhere.
- `slot_type_files` (0): the slot type of a bank loaded from its files.

## CRI file system server

- `execute_main_signature`: `criFs_ExecuteMain` (`sub rsp, 28h`; a call of `ExecuteMain` of the shared server; `xor eax, eax`; `add rsp, 28h`; `ret`), followed by the start of the server step of CRI FS.
- `server_call_offset` (4): the call in `criFs_ExecuteMain`.
- `server_step_offset` (0x10): the server step after `criFs_ExecuteMain`.
- `threaded_call_offset` (0x11): the call in the server step of the function that returns the thread model of the CRI server.
- `register_signature`: CRI FS registers its server step on the CRI server as type 5: `mov edx, 5; lea rcx, [rip + step]; call`.
- `register_lea_offset` (5), `lea_length` (7): the offset and the length of the `lea` in the match.
- `thread_model_own_thread` (0): the thread model in which the CRI server runs on its own thread, as in P5R.
- `wait_signature`: the request wait of CRI FS from its 4th instruction, which runs `criFs_ExecuteMain(); Sleep(1)` until the request is done. The pattern skips the first bytes of the function, so that it still matches after another mod hooked the function.
- `sleep_call_offset` (0x12): the `call Sleep` in the match, a call of the CRI sleep wrapper with `ecx = 1`.

## Flowscript interpreter

- `dispatcher_signature`: the start of the interpreter step that calls a native script function (COMM). It splits the instruction operand into a module (top 4 bits) and a function index (low 12 bits).
- `module_table_lea_offset` (0x40): the `lea r15, [rip+X]` in the match, the address of the function tables, one per module.
- `current_script_mov_offset` (0x59): the `mov [rip+X], rbx` in the match, the store of the script context that runs.
- `rip_instruction_length` (7): the length of both instructions above.

## Script context

The interpreter reads the code pointer, the index of the running instruction and a header from the script context.

- `index_offset` (0x28): the index of the instruction that runs.
- `header_offset` (0x1E0): the header pointer.
- `code_offset` (0x200): the code pointer; each instruction takes 4 bytes.
- `swap_flag_offset` (0x18): the header byte whose bit 0 is set for a big-endian script, whose opcode and operand halves are byte-swapped.

## Flowscript opcodes and functions

- `op_comm` (8), `op_call` (11), `op_goto` (13), `op_eq` (22), `op_if` (28), `op_pushis` (29), `op_pushlix` (30): flowscript opcodes, numbered as in Atlus Script Tools.
- `fade_id` (0x11A0): the COMM operand of FLD_LMAP_FADE, field module, function 0x1A0.
- `fadeout_id` (0x0008), `fade_sync_id` (0x000A): the COMM operands of the other script functions that Fade_check_sys calls.
- `choice_count` (6), `choice_length` (6): Fade_check_sys picks the animation with six tests on one local variable. Each of the first five tests takes six instructions, and the last one ends in FADEOUT(2, 10).
- `local_push_index` (2): the PUSHLIX of the first test, after the COMM.
- `plain_fade_first_argument` (2), `plain_fade_second_argument` (10): the arguments of the final FADEOUT.
- `field_module` (1): the field module index, in the top 4 bits of a COMM operand.
- `max_function_count` (0x1000): a function index has 12 bits.
- `script_argument_count` (1): all three replaced script functions take one argument.

## Constant buffer uploads

- `original_call`: `call qword ptr [r10 + 0x180]`, the context vtable entry 48 (0x180 / 8), which is `UpdateSubresource`.
- `post_call_offset`: the start of the code after `original_call`.
- `single_post_call`, `loop_post_call`: the code right after the call in a single-slot uploader and in a loop. It loads the buffer to bind from a local variable of the caller (`[rsp+0x50]` or `[rsp+0x70]`) and compares it with the engine's cache of bound buffers.
- `size_word_offset` (0x18804), `size_word_step` (0x1BFE): locate the 16-bit filled size of a slot, relative to the source pointer of its upload. Shadow copies are 0x1C00 bytes apart and size words 2 bytes apart, so that the size word comes 0x1BFE bytes closer to the source with each slot.
- `UploaderSite`: one game function that uploads constant buffers for one shader stage.
  - `stage`: the name of the shader stage in the log.
  - `signature`: the byte pattern of the function.
  - `call_offset`: the offset of its `UpdateSubresource` call in the match.
- `uploaders`: the three single-slot uploaders. Each one fills the shadow copy of one slot, then uploads it with one `UpdateSubresource` call. The signatures start at the function entry.
- `loop_uploaders`: the loops of each shader, which upload every slot that a shader uses. The loops sit inside larger functions, and their signatures start inside the loop body.
- `uploader_count`: the number of entries in `uploaders`.
- `uploader_site_count`: the number of entries in `uploaders` and `loop_uploaders`.

## Script function tables

- `ScriptHandler`: a native script function. It takes no arguments, because it reads the script stack itself, and returns 0 to be called again in the next frame.
- `FunctionEntry`: an entry in the function table of a module: the handler, its argument count and its name. The static asserts check the game's layout.
- `FunctionTable`: the entries and the entry count of one module. The interpreter holds an array of these, indexed by module.

## Function types

- `ReleaseAsyncFunction`: `criAtomExAcb_ReleaseAsync`.
- `ReleaseFunction`: `criAtomExAcb_Release`.
- `VoidFunction`: a function without arguments or result, such as `ExecuteMain` of the shared server and the server step of CRI FS.
- `IntFunction`: a function without arguments that returns an `int`, such as the thread-model getter.

## Wrappers

- `readSlotType`: returns the type of a sound slot, such as `slot_type_files`.
- `readScriptCode`: returns the instructions of a script context, or null.
- `readScriptHeader`: returns the header of a script context, or null.
- `readInstructionIndex`: returns the index of the instruction that a script context runs.
- `isScriptSwapped`: tells whether the script of a header stores its instructions big-endian.
- `readFilledSize`: returns how many bytes of the shadow copy the engine filled for the upload of a source to a slot. One offset works for all three stages, because the offsets of each stage cancel out.
