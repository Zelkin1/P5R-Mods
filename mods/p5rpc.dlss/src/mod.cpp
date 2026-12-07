#include <algorithm>

#include "core/image.h"
#include "core/log.h"
#include "core/mod_main.h"
#include "dlss.h"

namespace {

// The mod hooks the game's present function (0x1402B8BD0), found by its call to
// `IDXGISwapChain::Present` (vtable offset 0x40), as the Performance Probe mod does. A hook in
// dxgi.dll would conflict with the Steam overlay, which re-hooks `Present` for each swap chain.
const char* const PRESENT_CALL_PATTERN = "48 8B 4B 10 44 8B C7 48 8B 01 FF 50 40";
const int PRESENT_FUNCTION_OFFSET = -0x68;      // function start, relative to the pattern match
const int MAX_SHARPENING_PERCENT = 100;         // slider maximum, the full RCAS strength

// User switches, read from the mod settings. Each effect runs only while the mod is installed
// and not suspended.
bool is_dlss_on = true;
bool is_bias_on = true;                         // "Sharper textures": texture LOD bias
bool is_motion_fix_on = true;
int sharpening_percent = 0;                     // RCAS strength on the DLSS output; 0 is off
bool is_suspended = false;
bool is_installed = false;


// `read_settings` copies the three user switches and the sharpening strength from `settings`.
// Strengths outside 0-100% are clamped to that range.
void read_settings(const core::Settings& settings)
{
    is_dlss_on = settings.get_bool("UseDlss");
    is_bias_on = settings.get_bool("SharperTextures");
    is_motion_fix_on = settings.get_bool("FixAttachedMotion");
    sharpening_percent = std::clamp(settings.get_int("Sharpening"), 0, MAX_SHARPENING_PERCENT);
}


// `apply_switches` turns each effect on or off from its switch and the mod state, passes the
// sharpening strength to the upscaler, and logs the result. Without DLSS, no frame is sharpened.
void apply_switches()
{
    bool is_active = is_installed && !is_suspended;
    bool is_dlss_active = is_active && is_dlss_on;
    bool is_bias_active = is_active && is_bias_on;
    bool is_motion_fix_active = is_active && is_motion_fix_on;

    render::set_enabled(is_dlss_active);
    texture_bias::set_enabled(is_bias_active);
    camera::set_motion_fix_enabled(is_motion_fix_active);
    upscaler::set_sharpness(static_cast<float>(sharpening_percent) / MAX_SHARPENING_PERCENT);
    core::write_log("DLSS %s, sharper textures %s, attached-object motion fix %s, "
                    "sharpening %d%%.",
                    is_dlss_active ? "on" : "off",
                    is_bias_active ? "on" : "off",
                    is_motion_fix_active ? "on" : "off",
                    sharpening_percent);
}


// `find_present_function` returns the start of the game's present function, or null when the
// pattern is not found.
uint8_t* find_present_function()
{
    uint8_t* present_call = core::find_pattern(PRESENT_CALL_PATTERN);
    if (present_call == nullptr) {
        return nullptr;
    }
    return &present_call[PRESENT_FUNCTION_OFFSET];
}


// `install` finds the game's present function and installs the camera, render, and texture
// bias hooks. It returns `false` when DLSS cannot run.
bool install()
{
    uint8_t* present_function = find_present_function();
    if (present_function == nullptr) {
        core::write_log("Could not find the game's present function; DLSS stays off.");
        return false;
    }
    if (!camera::install() || !render::install(present_function)) {
        return false;
    }

    // DLSS runs without the texture bias hook; textures are then only less sharp.
    texture_bias::install();
    return true;
}

}


// `mod::start` installs the hooks and applies the settings. The log is also written to
// dlss-log.txt.
void mod::start(const core::Settings& settings)
{
    core::mirror_log("dlss-log.txt", "P5R DLSS");
    read_settings(settings);

    // The render switch is on by default. Without this call, the render hooks could process
    // frames as soon as `install` creates them, before `apply_switches` applies the settings.
    render::set_enabled(false);
    is_installed = install();
    apply_switches();
}


// `mod::apply_settings` applies switches that the user changed while the game runs.
void mod::apply_settings(const core::Settings& settings)
{
    read_settings(settings);
    apply_switches();
}


// `mod::set_suspended` turns every effect off while the mod is suspended, and restores the
// switches when it resumes.
void mod::set_suspended(bool is_suspended_now)
{
    is_suspended = is_suspended_now;
    apply_switches();
}
