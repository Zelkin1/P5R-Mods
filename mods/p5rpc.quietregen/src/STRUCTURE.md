# Structure of p5rpc.quietregen/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::apply_settings, mod::set_suspended --> quiet_regen.cpp   (from outside the folder)
quiet_regen.cpp -- find_pattern, write_log, hex, Settings::get_bool --> core/
includes: quiet_regen.cpp -> core/image.h, core/log.h, core/mod_main.h
```

## quiet_regen.cpp: patches out the turn-start recovery sounds

```
mod::start: is_silence_on, patches -- Settings::get_bool (core), find_pattern (core), write_log (core), hex (core)
  |-- create_patch
  |   `-- compute_block_offset
  `-- write_atomically
      |-- find_block_start
      `-- compute_block_offset
mod::apply_settings: is_silence_on, is_suspended, patches -- Settings::get_bool (core)
  `-- set_all_patches -- write_log (core), hex (core)
      `-- set_patch
          `-- write_atomically
mod::set_suspended: is_suspended, is_silence_on, patches
  `-- set_all_patches
```
