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

// User switches and mod state. Each effect runs only while the mod is installed and not suspended.
struct ModState {
    // User switches, read from the mod settings
    bool is_dlss_on;
    bool is_bias_on;                            // "Sharper textures": texture LOD bias
    bool is_motion_fix_on;
    // Mod state, set by `mod::start` and `mod::set_suspended`
    bool is_suspended;
    bool is_installed;
};

ModState mod_state = {};


// `apply_switches` turns each effect on or off from its switch and the mod state, and logs the
// result.
void apply_switches(const ModState& state)
{
    bool is_active = state.is_installed && !state.is_suspended;
    bool is_dlss_active = is_active && state.is_dlss_on;
    bool is_bias_active = is_active && state.is_bias_on;
    bool is_motion_fix_active = is_active && state.is_motion_fix_on;

    render::set_enabled(is_dlss_active);
    texture_bias::set_enabled(is_bias_active);
    camera::set_motion_fix_enabled(is_motion_fix_active);
    core::write_log("DLSS %s, sharper textures %s, attached-object motion fix %s.",
                    is_dlss_active ? "on" : "off",
                    is_bias_active ? "on" : "off",
                    is_motion_fix_active ? "on" : "off");
}


// `install` finds the game's present function and installs the camera, render, and texture
// bias hooks. It returns `false` when DLSS cannot run.
bool install()
{
    uint8_t* present_call = core::find_pattern(PRESENT_CALL_PATTERN);
    if (present_call == nullptr) {
        core::write_log("Could not find the game's present function; DLSS stays off.");
        return false;
    }
    uint8_t* present_function = &present_call[PRESENT_FUNCTION_OFFSET];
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
    mod_state.is_installed = install();
    mod::apply_settings(settings);
}


// `mod::apply_settings` reads the user switches from `settings` and applies them, at the start
// and after each change that the user makes while the game runs.
void mod::apply_settings(const core::Settings& settings)
{
    mod_state.is_dlss_on = settings.get_bool("UseDlss");
    mod_state.is_bias_on = settings.get_bool("SharperTextures");
    mod_state.is_motion_fix_on = settings.get_bool("FixAttachedMotion");
    apply_switches(mod_state);
}


// `mod::set_suspended` turns every effect off while the mod is suspended, and restores the
// switches when it resumes.
void mod::set_suspended(bool is_suspended)
{
    mod_state.is_suspended = is_suspended;
    apply_switches(mod_state);
}
