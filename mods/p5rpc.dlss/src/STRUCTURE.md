# Structure of p5rpc.dlss/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::apply_settings, mod::set_suspended --> mod.cpp   (from outside the folder)
mod.cpp -- camera::set_motion_fix_enabled, camera::install --> camera_jitter.cpp
mod.cpp -- render::set_enabled, render::install --> render_hooks.cpp
mod.cpp -- texture_bias::set_enabled, texture_bias::install --> texture_bias.cpp
post_process.cpp -- shaders::compile --> shaders.cpp
render_hooks.cpp -- camera::end_scene, camera::begin_gbuffer, camera::on_first_gbuffer_draw, camera::end_gbuffer --> camera_jitter.cpp
render_hooks.cpp -- post_process::end_frame, post_process::begin_frame, post_process::on_draw --> post_process.cpp
render_hooks.cpp -- texture_bias::update --> texture_bias.cpp
render_hooks.cpp -- upscaler::is_unavailable, upscaler::upscale --> upscaler.cpp
upscaler.cpp -- ngx::start, ngx::release_feature, ngx::get_capability_parameters --> ngx_api.cpp
upscaler.cpp -- NVSDK_NGX_D3D11_CreateFeature, NVSDK_NGX_D3D11_EvaluateFeature_C, NVSDK_NGX_Parameter_Set*, NVSDK_NGX_Parameter_Get* --> ngx_api.cpp   (through the SDK helpers NGX_D3D11_CREATE_DLSS_EXT and NGX_D3D11_EVALUATE_DLSS_EXT)
upscaler.cpp -- shaders::compile --> shaders.cpp
camera_jitter.cpp -- enable_hook, create_hook, find_pattern, read_at, write_log, hex --> core/
mod.cpp -- find_pattern, write_log, mirror_log, Settings::get_bool --> core/
ngx_api.cpp -- write_log --> core/
post_process.cpp -- write_log --> core/
render_hooks.cpp -- enable_hook, create_hook, write_log, hex --> core/
shaders.cpp -- write_log --> core/
texture_bias.cpp -- enable_hook, create_hook, find_pattern, read_at, rip_target, write_log, hex --> core/
upscaler.cpp -- write_log, mod_directory --> core/
includes: camera_jitter.cpp -> core/hook.h, core/image.h, core/log.h, dlss.h
includes: mod.cpp -> core/image.h, core/log.h, core/mod_main.h, dlss.h
includes: ngx_api.cpp -> core/log.h, ngx_api.h
includes: ngx_api.h -> nvsdk_ngx.h
includes: post_process.cpp -> core/log.h, dlss.h
includes: render_hooks.cpp -> core/hook.h, core/log.h, dlss.h
includes: shaders.cpp -> core/log.h, dlss.h
includes: texture_bias.cpp -> core/hook.h, core/image.h, core/log.h, dlss.h
includes: upscaler.cpp -> core/log.h, core/mod_main.h, dlss.h, ngx_api.h, nvsdk_ngx_helpers_d3d.h
```

## camera_jitter.cpp: jitters the scene camera and fixes the motion of attached objects

```
on_upload: original_upload, is_in_gbuffer_pass, is_jitter_active, is_motion_fix_on
  |-- is_scene_renderer: scene_engine_context, scene_context, other_engine_context
  |   `-- read_engine_context -- read_at (core)
  |-- upload_view_projection: latest_view_projection, is_jitter_active, is_upload_jittered, original_upload, jittered_upload, jitter, motion_size, has_jittered_upload
  |   `-- add_jitter
  |       |-- transpose
  |       |-- multiply
  |       `-- invert
  `-- upload_transform: original_upload, current_transforms, previous_transforms, fixed_upload
      |-- hash_matrix
      |-- store_transform
      |   `-- find_bucket
      `-- find_bucket
install: original_upload -- find_pattern (core), write_log (core), create_hook (core), enable_hook (core), hex (core)
  (installs or calls on_upload)
set_motion_fix_enabled: is_motion_fix_on
begin_gbuffer: is_in_gbuffer_pass, has_jittered_upload, is_jitter_active, jitter, frame_index, motion_size
  |-- mark_scene_context: scene_context, scene_engine_context, other_engine_context
  |-- swap_transform_tables: current_transforms, previous_transforms
  `-- compute_halton
on_first_gbuffer_draw: is_jitter_active, has_jittered_upload, is_upload_jittered, latest_view_projection
  `-- upload_view_projection
end_gbuffer: is_in_gbuffer_pass
end_scene: is_in_gbuffer_pass, is_jitter_active
```

## mod.cpp: reads the settings and switches DLSS, the texture bias, and the motion fix

```
mod::start: mod_state -- mirror_log (core)
  `-- install -- find_pattern (core), write_log (core), camera::install (camera_jitter.cpp), render::install (render_hooks.cpp), texture_bias::install (texture_bias.cpp)
  (installs or calls mod::apply_settings)
mod::apply_settings: mod_state -- Settings::get_bool (core)
  `-- apply_switches -- render::set_enabled (render_hooks.cpp), texture_bias::set_enabled (texture_bias.cpp), camera::set_motion_fix_enabled (camera_jitter.cpp), write_log (core)
mod::set_suspended: mod_state
  `-- apply_switches
```

## ngx_api.cpp: loads the NGX core library and exposes the NGX entry points that the SDK helpers call

```
write_ngx_log -- write_log (core)
NVSDK_NGX_Parameter_SetI
  `-- set_parameter
      `-- find_parameter_method
NVSDK_NGX_Parameter_SetUI
  `-- set_parameter
NVSDK_NGX_Parameter_SetF
  `-- set_parameter
NVSDK_NGX_Parameter_SetD
  `-- set_parameter
NVSDK_NGX_Parameter_SetULL
  `-- set_parameter
NVSDK_NGX_Parameter_SetD3d11Resource
  `-- set_parameter
NVSDK_NGX_Parameter_GetUI
  `-- get_parameter
      `-- find_parameter_method
NVSDK_NGX_Parameter_GetF
  `-- get_parameter
NVSDK_NGX_Parameter_GetD
  `-- get_parameter
NVSDK_NGX_Parameter_GetULL
  `-- get_parameter
NVSDK_NGX_D3D11_CreateFeature: core_library
NVSDK_NGX_D3D11_EvaluateFeature_C: core_library
start: core_library, capability_parameters
  |-- load_core
  |   `-- resolve
  |-- format_result
  `-- is_dlss_available
      |-- NVSDK_NGX_Parameter_GetI
      |   `-- get_parameter
      `-- format_result
  (installs or calls write_ngx_log)
get_capability_parameters: capability_parameters
release_feature: core_library
```

## post_process.cpp: redirects the post effects of a frame to output-size textures

```
begin_frame: merged, frame_render_size, replacements, copy_shader, has_copy_failed, scene_color, frame_output_size
  |-- create_merged -- write_log (core)
  |   `-- create_views
  `-- create_copy_shader -- shaders::compile (shaders.cpp), write_log (core)
on_draw: frame_render_size, frame_output_size, has_copy_failed, copy_shader
  |-- replace_sources
  |   `-- find_source: replacements, scene_color, merged
  |       `-- find_assigned_replacement: assignments
  |-- replace_target
  |   `-- find_target: replacements, scene_color, frame_output_size, merged
  |       |-- find_assigned_replacement
  |       |-- find_target_size: frame_output_size, frame_render_size
  |       `-- assign_replacement: replacements, assignments
  |           `-- create_replacement: replacements
  |               `-- create_views
  `-- copy_blur_source
end_frame: replacements, assignments, scene_color
```

## render_hooks.cpp: hooks Direct3D 11 to find the scene pass, split the frame, and run DLSS

```
on_create_pixel_shader: original_create_pixel_shader
  |-- compute_crc
  `-- record_shader: shader_mutex, shader_count, shader_table
on_set_targets: original_set_targets
  `-- on_targets_bound: scene_context, frame, present_count
      |-- begin_frame: frame, present_count, scene_context -- camera::end_scene (camera_jitter.cpp), post_process::end_frame (post_process.cpp)
      `-- start_scene_pass: frame
          `-- begin_gbuffer: frame, scene_context -- write_log (core), hex (core), camera::begin_gbuffer (camera_jitter.cpp), texture_bias::update (texture_bias.cpp)
              `-- can_upscale: frame, is_enabled_now -- upscaler::is_unavailable (upscaler.cpp)
on_set_targets_and_uavs: original_set_targets_and_uavs
  `-- on_targets_bound
on_set_viewports: original_set_viewports, scene_context, frame
on_set_shader: original_set_shader, scene_context, frame
  `-- find_role: shader_count, shader_table
on_draw_indexed: original_draw_indexed
  `-- prepare_draw: scene_context, frame, original_set_viewports -- camera::on_first_gbuffer_draw (camera_jitter.cpp), camera::end_gbuffer (camera_jitter.cpp), camera::end_scene (camera_jitter.cpp), post_process::on_draw (post_process.cpp)
      `-- split_frame: frame, original_finish -- post_process::begin_frame (post_process.cpp), write_log (core)
          `-- find_scene_color
on_draw: original_draw
  `-- prepare_draw
on_draw_indexed_instanced: original_draw_indexed_instanced
  `-- prepare_draw
on_draw_instanced: original_draw_instanced
  `-- prepare_draw
on_map: scene_context, frame, original_map
on_finish: original_finish, scene_context, frame
  `-- push_pending: pending_mutex, pending_count, pending -- write_log (core)
on_execute: pending_count, original_execute -- upscaler::upscale (upscaler.cpp)
  `-- take_pending: pending_mutex, pending_count, pending
on_present_frame: present_count, original_present_frame
install: original_create_pixel_shader, original_set_shader, original_draw_indexed, original_draw, original_draw_indexed_instanced, original_draw_instanced, original_map, original_set_targets, original_set_targets_and_uavs, original_set_viewports, original_finish, original_execute, original_present_frame -- write_log (core)
  |-- create_probe_device
  |-- read_vtable
  `-- hook_function -- create_hook (core), enable_hook (core)
  (installs or calls on_create_pixel_shader, on_set_shader, on_draw_indexed, on_draw, on_draw_indexed_instanced, on_draw_instanced, on_map, on_set_targets, on_set_targets_and_uavs, on_set_viewports, on_finish, on_execute, on_present_frame)
set_enabled: is_enabled_now
```

## shaders.cpp: compiles the HLSL shaders

```
compile -- write_log (core)
```

## texture_bias.cpp: sets the texture mip bias that matches the render scale

```
on_set_sampler: is_active, original_set_sampler, engine, active_bias -- read_at (core)
  |-- find_effective_bias -- read_at (core)
  `-- is_anisotropic -- read_at (core)
install: engine, original_set_sampler -- find_pattern (core), write_log (core), create_hook (core), enable_hook (core), hex (core)
  `-- find_global -- rip_target (core)
  (installs or calls on_set_sampler)
set_enabled: is_switch_on, is_active
update: is_switch_on, is_active, active_bias
```

## upscaler.cpp: runs DLSS on the scene and merges its output with the scene alpha

```
upscale: has_started, pipeline, is_dlss_unavailable, color_view, motion_view, merged_view, targets
  |-- create_pipeline -- write_log (core)
  |   `-- create_compute_shader -- shaders::compile (shaders.cpp)
  |-- start_ngx -- mod_directory (core), ngx::start (ngx_api.cpp), write_log (core)
  |   `-- convert_to_wide
  |-- prepare_targets: targets -- write_log (core)
  |   `-- describe_texture
  |-- find_srv
  |-- find_uav
  |-- write_constants: pipeline
  |-- has_matching_sizes
  |-- run_compute: pipeline
  |   `-- count_groups
  |-- prepare_feature: feature -- ngx::release_feature (ngx_api.cpp), ngx::get_capability_parameters (ngx_api.cpp), write_log (core)
  |   |-- choose_quality
  |   `-- log_failure: last_logged_result -- write_log (core)
  `-- evaluate: targets, feature -- ngx::get_capability_parameters (ngx_api.cpp)
      `-- log_failure
is_unavailable: is_dlss_unavailable
```
