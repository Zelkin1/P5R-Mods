#pragma once

// Each `install` function finds and hooks its game code once at start-up, and logs a failure; the
// effect then stays vanilla. The `set_*` functions set whether the hooks remove each effect, and
// can be called at any time, also before `install`.

// Radial blurs (blur.cpp): the sprint blur, the camera-turn blur and the target-point leap blur.
namespace blur {

void install();
void set_removed(bool is_sprint_removed, bool is_turn_removed, bool is_leap_removed);

}

// Screen filters (filters.cpp): the slow bluish filter and the high security alert pulse.
namespace filters {

// `install_task_log` logs each new engine task with a name that contains a filter-related word
// such as "filter" or "dng", up to 200 tasks. It helps find filters and changes nothing in the
// game.
void install_task_log();

// `install_sky_filter` hooks the field color filter draw that shows the slow bluish filter.
void install_sky_filter();

// `install_alert_pulse` hooks the alert pulse intensity. The heartbeat sound and rumble stay.
void install_alert_pulse();

void set_sky_filter_removed(bool is_removed);
void set_alert_pulse_removed(bool is_removed);

}
