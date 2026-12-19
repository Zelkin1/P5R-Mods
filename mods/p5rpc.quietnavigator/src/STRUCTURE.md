# Structure of p5rpc.quietnavigator/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::apply_settings, mod::set_suspended --> quiet_navigator.cpp   (from outside the folder)
quiet_navigator.cpp -- rtti::find_vtable --> rtti.cpp
quiet_navigator.cpp -- enable_hook, set_hooks_enabled, create_hook, find_pattern, read_at, write_log, hex, exchange_pointer, Settings::find, Settings::get_bool --> core/
rtti.cpp -- game_image, read_i32 --> core/
includes: quiet_navigator.cpp -> core/hook.h, core/image.h, core/log.h, core/memory.h, core/mod_main.h, rtti.h
includes: rtti.cpp -> rtti.h, core/image.h
```

## quiet_navigator.cpp: silences the navigator lines that the user turns off

```
on_analysis: navigators, filter_bits, makoto_gives_analysis, tag_table -- write_log (core)
  |-- find_class -- read_at (core)
  |-- get_kind_bit
  |-- is_silenced
  |   |-- get_kind_bit
  |   `-- get_speaker_bit
  |-- get_speaker_name
  `-- clear_tags
on_party_status
  `-- on_queued_event: navigators, tag_table -- read_at (core)
      |-- find_class
      `-- read_message_id -- read_at (core)
on_knockdown
  `-- on_queued_event
on_critical_hit
  `-- on_queued_event
on_baton_pass
  `-- on_queued_event
on_play_navigator_line: tag_table, filter_bits, original_play_navigator_line -- read_at (core), write_log (core)
  |-- is_not_started -- read_at (core)
  |-- read_message_id
  |-- find_tagged_kind -- Settings::find (core)
  |-- find_silenced_kind
  |   `-- is_silenced
  |-- remove_tag
  |-- get_speaker_name
  `-- get_kind_name
mod::apply_settings: filter_bits -- Settings::get_bool (core), write_log (core)
  |-- get_kind_bit
  |-- get_speaker_bit
  `-- describe_filter
      |-- get_kind_bit
      |-- get_kind_name
      |-- get_speaker_bit
      |-- get_speaker_name
      `-- format_list
mod::start: navigators, original_play_navigator_line, makoto_gives_analysis -- rtti::find_vtable (rtti.cpp), write_log (core), find_pattern (core), create_hook (core), enable_hook (core), hex (core)
  |-- get_slot_address
  `-- set_slots_patched -- exchange_pointer (core), write_log (core), hex (core)
      `-- get_slot_address
  (installs or calls mod::apply_settings, on_play_navigator_line)
mod::set_suspended: navigators, tag_table -- set_hooks_enabled (core)
  |-- set_slots_patched
  `-- clear_tags
```

## rtti.cpp: finds the vtable of a game class from its RTTI name

```
find_vtable -- game_image (core), read_i32 (core)
  |-- find_data_sections
  |-- find_in_sections
  `-- to_rva
```
