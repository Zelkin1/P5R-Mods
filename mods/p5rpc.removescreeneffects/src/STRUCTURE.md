# Structure of p5rpc.removescreeneffects/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::apply_settings, mod::set_suspended --> mod.cpp   (from outside the folder)
mod.cpp -- blur::install, blur::set_removed --> blur.cpp
mod.cpp -- filters::install_low_security_effect, filters::set_low_security_effect_removed --> filters.cpp
blur.cpp -- enable_hook, create_hook, find_pattern, call_target, write_log, hex --> core/
filters.cpp -- enable_hook, create_hook, find_pattern, bytes_match, read_i32, image_address, call_target, rip_target, read_at, write_log, hex, exchange_pointer --> core/
mod.cpp -- set_hooks_enabled, write_log, Settings::get_bool --> core/
includes: blur.cpp -> core/hook.h, core/image.h, core/log.h, screen_filters.h
includes: filters.cpp -> core/hook.h, core/image.h, core/log.h, core/memory.h, screen_filters.h
includes: mod.cpp -> core/hook.h, core/log.h, core/mod_main.h, screen_filters.h
```

## blur.cpp: drops the sprint, camera-turn, and leap radial blurs

```
on_camera_speed_effect: running_source, original_camera_speed_effect
on_dash_filter_update: running_source, original_dash_filter_update
on_submit_radial_blur: running_source, is_sprint_blur_removed, dropped_sprint, is_leap_blur_removed, dropped_leap, original_submit_radial_blur -- write_log (core)
on_submit_turn_blur: running_source, is_turn_blur_removed, dropped_turn, original_submit_turn_blur -- write_log (core)
install: original_submit_radial_blur, original_submit_turn_blur, original_camera_speed_effect, original_dash_filter_update -- create_hook (core), enable_hook (core), write_log (core), hex (core)
  |-- find_usable_effects -- find_pattern (core), write_log (core), call_target (core), hex (core)
  |   |-- find_with_offset -- find_pattern (core)
  |   `-- is_inside
  `-- find_turn_blur -- write_log (core), hex (core), call_target (core)
      |-- find_with_offset
      `-- is_inside
  (installs or calls on_submit_radial_blur, on_submit_turn_blur, on_camera_speed_effect, on_dash_filter_update)
set_removed: is_sprint_blur_removed, is_turn_blur_removed, is_leap_blur_removed
```

## filters.cpp: skips the low security filter and its noise blur

```
on_security_effect_draw: last_filter_draw_ms, check_flag, is_low_security_effect_removed, original_security_effect_draw, skipped_security_effect_draws -- write_log (core)
  `-- read_security_level
on_noise_blur: last_filter_draw_ms, check_flag, is_low_security_effect_removed, original_noise_blur, skipped_noise_blurs -- write_log (core)
  `-- read_security_level
install_low_security_effect: check_flag, original_security_effect_draw, original_noise_blur -- find_pattern (core), write_log (core), bytes_match (core), read_i32 (core), image_address (core), call_target (core), create_hook (core), enable_hook (core), hex (core), rip_target (core), read_at (core), exchange_pointer (core)
  (installs or calls on_security_effect_draw, on_noise_blur)
set_low_security_effect_removed: is_low_security_effect_removed
```

## mod.cpp: reads the settings and switches the blur and filter removals

```
mod::start -- blur::install (blur.cpp), filters::install_low_security_effect (filters.cpp)
  (installs or calls mod::apply_settings)
mod::apply_settings: is_low_security_effect_removed, is_suspended -- Settings::get_bool (core), blur::set_removed (blur.cpp), filters::set_low_security_effect_removed (filters.cpp), write_log (core)
mod::set_suspended: is_suspended, is_low_security_effect_removed -- filters::set_low_security_effect_removed (filters.cpp), set_hooks_enabled (core)
```
