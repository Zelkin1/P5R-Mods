# Structure of p5rpc.confidanttoggles/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::apply_settings, mod::set_suspended --> confidant_toggles.cpp   (from outside the folder)
confidant_toggles.cpp -- enable_hook, set_hooks_enabled, create_hook, find_pattern, write_log, hex, write_code, Settings::get_bool --> core/
includes: confidant_toggles.cpp -> core/hook.h, core/image.h, core/log.h, core/memory.h, core/mod_main.h, switches.h
```

## confidant_toggles.cpp: turns confidant abilities, Showtimes, and the Futaba takeover off

```
on_cmm_check_enable_func: disabled_abilities, original_cmm_check_enable_func
on_get_showtime_index: original_get_showtime_index, disabled_showtimes
mod::start: futaba_takeover_immediate, original_cmm_check_enable_func, original_get_showtime_index -- find_pattern (core), write_log (core), hex (core)
  `-- hook_check -- find_pattern (core), write_log (core), create_hook (core), enable_hook (core), hex (core)
  (installs or calls mod::apply_settings, on_cmm_check_enable_func, on_get_showtime_index)
mod::apply_settings: disabled_abilities, disabled_showtimes, is_takeover_on, futaba_takeover_immediate, is_suspended -- Settings::get_bool (core), write_log (core)
  `-- set_futaba_takeover -- write_code (core)
mod::set_suspended: is_suspended, futaba_takeover_immediate, is_takeover_on -- set_hooks_enabled (core)
  `-- set_futaba_takeover
```
