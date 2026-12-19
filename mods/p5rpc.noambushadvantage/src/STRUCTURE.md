# Structure of p5rpc.noambushadvantage/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::apply_settings, mod::set_suspended --> mod.cpp   (from outside the folder)
mod.cpp -- set_hooks_enabled, create_hook, find_pattern, read_at, bytes_match, write_log, hex, Settings::get_bool --> core/
includes: mod.cpp -> core/hook.h, core/image.h, core/log.h, core/mod_main.h
```

## mod.cpp: removes the first-turn advantage of a player ambush

```
on_setup_battle: is_advantage_removed, original_setup_battle -- read_at (core), write_log (core)
  `-- write_start_type
mod::start: original_setup_battle -- find_pattern (core), bytes_match (core), write_log (core), create_hook (core), set_hooks_enabled (core), hex (core)
  (installs or calls mod::apply_settings, on_setup_battle)
mod::apply_settings: is_advantage_removed -- Settings::get_bool (core), write_log (core)
mod::set_suspended -- set_hooks_enabled (core)
```
