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

// STALE: replaced by `install_low_security_effect`, which hooks the Palace security effect draw.
// `install_sky_filter` hooks the field color filter draw that shows the slow bluish filter.
void install_low_security_effect();

// `install_alert_pulse` hooks the alert pulse intensity. The heartbeat sound and rumble stay.
void install_alert_pulse();

void set_low_security_effect_removed(bool is_removed);
void set_alert_pulse_removed(bool is_removed);

}
