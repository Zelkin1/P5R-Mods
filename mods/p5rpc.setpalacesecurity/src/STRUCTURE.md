# Structure of p5rpc.setpalacesecurity/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::apply_settings, mod::set_suspended --> security_level.cpp   (from outside the folder)
security_level.cpp -- set_hooks_enabled, create_hook, find_pattern, read_at, bytes_match, read_i32, rip_target, call_target, image_address, write_log, hex, LogFile::write_line, LogFile::open, Settings::get_int, Settings::get_bool --> core/
includes: security_level.cpp -> core/hook.h, core/image.h, core/log.h, core/log_file.h, core/mod_main.h
```

## security_level.cpp: holds the Palace security level and its meter at the chosen value

```
on_set_alert: is_level_fixed, originals, chosen_level, game, is_hold_logged -- write_log (core)
  |-- find_meter -- read_at (core)
  |-- is_in_palace
  |   `-- read_field_major -- read_at (core)
  |-- set_counts -- write_log (core)
  |-- sync_meter
  `-- trace: is_trace_on, game, event_log -- write_log (core), LogFile::write_line (core)
      |-- format_alpha
      `-- read_field_major
on_set_count: is_level_fixed, originals, game, chosen_level, is_hold_logged -- write_log (core)
  |-- find_meter
  |-- is_in_palace
  |-- set_counts
  |-- sync_meter
  `-- trace
on_refresh_alert_hud: is_level_fixed, originals, game, chosen_level, is_hold_logged
  |-- find_meter
  |-- is_in_palace
  |-- set_counts
  |-- sync_meter
  `-- trace
on_activate_meter: is_level_fixed, originals, game, chosen_level, is_hold_logged
  |-- find_meter
  |-- is_in_palace
  |-- sync_meter
  |-- set_counts
  `-- trace
on_show_meter: is_level_fixed, originals, game, chosen_level, is_hold_logged
  |-- find_meter
  |-- is_in_palace
  |-- set_counts
  |-- sync_meter
  `-- trace
mod::start: game, originals -- find_pattern (core), write_log (core)
  |-- is_setter_as_expected -- bytes_match (core)
  |-- read_game_access -- read_i32 (core), rip_target (core), call_target (core), image_address (core), write_log (core)
  `-- install_hooks -- hex (core), create_hook (core), set_hooks_enabled (core), write_log (core)
      `-- hook_optional -- write_log (core), create_hook (core), hex (core)
      (installs or calls on_set_alert, on_set_count, on_refresh_alert_hud, on_activate_meter, on_show_meter)
  (installs or calls mod::apply_settings)
mod::apply_settings: chosen_level, is_level_fixed, is_event_log_tried, event_log, is_trace_on -- Settings::get_int (core), Settings::get_bool (core), write_log (core), LogFile::open (core)
mod::set_suspended -- set_hooks_enabled (core)
```
