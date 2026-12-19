#pragma once

// Each `install` function finds and hooks its game code once at start-up, and logs a failure; the
// effect then stays vanilla. The `set_*` functions set whether the hooks remove each effect, and
// can be called at any time, also before `install`.

// Radial blurs (blur.cpp): the sprint blur, the camera-turn blur and the target-point leap blur.
namespace blur {

void install();
void set_removed(bool is_sprint_removed, bool is_turn_removed, bool is_leap_removed);

}

// Screen filters (filters.cpp): the low security effect of Palaces.
namespace filters {

// `install_low_security_effect` hooks the draw of the Palace security effect and its noise blur.
void install_low_security_effect();

void set_low_security_effect_removed(bool is_removed);

}
