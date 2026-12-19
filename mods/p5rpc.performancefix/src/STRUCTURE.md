# Structure of p5rpc.performancefix/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::apply_settings, mod::set_suspended --> mod.cpp   (from outside the folder)
mod.cpp -- loading::apply, loading::install, loading::log_progress --> loading.cpp
mod.cpp -- map_travel::apply, map_travel::install, map_travel::log_progress --> map_travel.cpp
mod.cpp -- uploads::apply, uploads::install, uploads::log_progress --> uploads.cpp
loading.cpp -- &release_sound_bank_entry --> thunks.S
uploads.cpp -- &upload_trimmed_entry, &upload_small_single_entry, &upload_small_loop_entry --> thunks.S
thunks.S -- release_sound_bank --> loading.cpp
thunks.S -- upload_trimmed, upload_small --> uploads.cpp
loading.cpp -- find_pattern, call_target, rip_target, read_i32, write_log, hex, place_jump_near, retarget_call --> core/
map_travel.cpp -- find_pattern, read_at, rip_target, write_log, hex, exchange_pointer --> core/
mod.cpp -- mirror_log, write_log, Settings::get_bool --> core/
uploads.cpp -- find_pattern, write_log, hex, write_code, place_jump_near --> core/
includes: loading.cpp -> core/image.h, core/log.h, core/memory.h, performance_fix.h
includes: map_travel.cpp -> core/image.h, core/log.h, core/memory.h, performance_fix.h
includes: mod.cpp -> core/log.h, core/mod_main.h, performance_fix.h
includes: uploads.cpp -> core/image.h, core/log.h, core/memory.h, performance_fix.h
```

## loading.cpp: smooth loading: sound banks, file-system waits, and short polls

```
execute_file_main: execute_server, is_enabled, read_thread_model, file_wait_steps, run_file_step
poll_sleep: is_enabled, counter_frequency, last_poll_end, wait_start, poll_timer, short_polls
  |-- read_counter
  `-- wait_on_timer: NO_TIMER
install: is_any_installed
  |-- install_sound_banks: release_async, release -- find_pattern (core), write_log (core), call_target (core), hex (core), &release_sound_bank_entry (thunks.S)
  |   `-- redirect_call -- place_jump_near (core), retarget_call (core)
  |-- install_file_waits: execute_server, read_thread_model, run_file_step -- find_pattern (core), write_log (core), rip_target (core), hex (core), call_target (core)
  |   `-- redirect_call
  |   (installs or calls execute_file_main)
  `-- install_short_polls: counter_frequency -- find_pattern (core), write_log (core), hex (core)
      `-- redirect_call
      (installs or calls poll_sleep)
apply: is_enabled, is_any_installed -- write_log (core)
log_progress: async_releases, file_wait_steps, short_polls, logged_releases, logged_steps, logged_polls -- write_log (core)
release_sound_bank: is_enabled, async_releases, release_async, release -- read_i32 (core)
```

## map_travel.cpp: skips the map closing fade on fast travel

```
on_fade: is_enabled, current_script, pending_script, skipped_count, elsewhere_count, original_fade
  `-- matches_travel_fade -- read_at (core)
      `-- is_choice
on_scene_change: current_script, pending_script, original_fade, deferred_count, original_scene_change
on_panel_end: pending_script, original_panel_end
install: current_script, original_fade, original_scene_change, original_panel_end, is_installed -- find_pattern (core), write_log (core), rip_target (core), hex (core)
  |-- find_entry
  |   `-- is_named
  `-- swap_handler -- exchange_pointer (core)
  (installs or calls on_fade, on_scene_change, on_panel_end)
apply: is_enabled, is_installed -- write_log (core)
log_progress: skipped_count, elsewhere_count, is_installed, logged_call_count, deferred_count -- write_log (core)
```

## mod.cpp: reads the settings, installs the three fixes, and logs their progress

```
mod::start: current_switches, is_mod_suspended -- mirror_log (core), write_log (core), loading::install (loading.cpp), uploads::install (uploads.cpp), map_travel::install (map_travel.cpp), map_travel::log_progress (map_travel.cpp), uploads::log_progress (uploads.cpp), loading::log_progress (loading.cpp)
  |-- read_timer_resolution_ms
  |-- read_settings -- Settings::get_bool (core)
  `-- apply_all -- uploads::apply (uploads.cpp), loading::apply (loading.cpp), map_travel::apply (map_travel.cpp)
      `-- apply_timer
mod::apply_settings: current_switches, is_mod_suspended
  |-- read_settings
  `-- apply_all
mod::set_suspended: is_mod_suspended, current_switches
  `-- apply_all
```

## uploads.cpp: trims the constant-buffer uploads and routes small ones to small buffers

```
install: installed_patches -- write_log (core), find_pattern (core)
  |-- check_driver -- write_log (core)
  |   `-- run_driver_checks -- write_log (core)
  |       |-- is_own_context1 -- write_log (core)
  |       |-- create_test_buffer
  |       `-- check_partial_update -- write_log (core)
  |           `-- check_read_back -- write_log (core)
  |-- patch_uploader -- write_log (core), hex (core)
  |   |-- ensure_jumps -- place_jump_near (core), write_log (core), &upload_trimmed_entry (thunks.S), &upload_small_single_entry (thunks.S), &upload_small_loop_entry (thunks.S)
  |   `-- patch_call -- write_code (core)
  `-- patch_loop_uploader -- write_log (core), hex (core)
      |-- ensure_jumps
      `-- patch_call
apply: is_trim_enabled, installed_patches, is_small_enabled -- write_log (core)
log_progress: created_count, installed_patches, logged_created_count, failed_count, registered_count, small_upload_count, other_upload_count -- write_log (core)
upload_small: is_small_enabled, small_upload_count, other_upload_count
  |-- read_filled_size
  |-- get_small_buffer: FAILED_BUFFER
  |   |-- find_or_add_entry: buffer_map, registered_count
  |   |-- find_size_class
  |   `-- create_small_buffer: create_mutex, created_count, failed_count, FAILED_BUFFER
  `-- upload_trimmed
upload_trimmed: is_trim_enabled
  `-- read_filled_size
```

`upload_small`, `upload_trimmed`, and `release_sound_bank` are called from the routines of
`thunks.S`, which the patched game calls jump to.
