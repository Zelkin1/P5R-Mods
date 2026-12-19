#include "core/image.h"
#include "core/log.h"
#include "core/mod_main.h"
#include "dlss.h"
#include "game.h"

namespace {

// The mod hooks the game's present function (0x1402B8BD0), found by its call to
// `IDXGISwapChain::Present` (vtable offset 0x40), as the Performance Probe mod does. A hook in
// dxgi.dll would conflict with the Steam overlay, which re-hooks `Present` for each swap chain.

// User switches and mod state. Each effect runs only while the mod is installed and not suspended.
struct ModState {
    // User switches, read from the mod settings
    bool is_dlss_on;
    bool is_bias_on;        // "Sharper textures": texture LOD bias
    bool is_motion_fix_on;
    // Mod state, set by `mod::start` and `mod::setSuspended`
    bool is_suspended;
    bool is_installed;
};

constinit ModState Mod = {};


// `applySwitches` turns each effect on or off from its switch and the mod state, and logs the
// result.
void applySwitches(const ModState &State) {
    bool is_active = State.is_installed && !State.is_suspended;
    bool is_dlss_active = is_active && State.is_dlss_on;
    bool is_bias_active = is_active && State.is_bias_on;
    bool is_motion_fix_active = is_active && State.is_motion_fix_on;

    render::setEnabled(is_dlss_active);
    texture_bias::setEnabled(is_bias_active);
    camera::setMotionFixEnabled(is_motion_fix_active);
    core::writeLog("DLSS %s, sharper textures %s, attached-object motion fix %s.",
                   is_dlss_active ? "on" : "off", is_bias_active ? "on" : "off",
                   is_motion_fix_active ? "on" : "off");
}


// `install` finds the game's present function and installs the camera, render, and texture
// bias hooks. It returns `false` when DLSS cannot run.
bool install() {
    uint8_t *present_call = core::findPattern(game::present_call_signature);
    if (present_call == nullptr) {
        core::writeLog("Could not find the game's present function; DLSS stays off.");
        return false;
    }
    uint8_t *present_function = &present_call[game::present_function_offset];
    if (!camera::install() || !render::install(present_function)) {
        return false;
    }

    // DLSS runs without the texture bias hook; textures are then only less sharp.
    texture_bias::install();
    return true;
}

}        // --------------------- END namespace ---------------------


// `mod::start` installs the hooks and applies the settings. The log is also written to
// dlss-log.txt.
void mod::start(const core::Settings &Config) {
    core::mirrorLog("dlss-log.txt", "P5R DLSS");
    Mod.is_installed = install();
    mod::applySettings(Config);
}


// `mod::applySettings` reads the user switches from `Config` and applies them, at the start
// and after each change that the user makes while the game runs.
void mod::applySettings(const core::Settings &Config) {
    Mod.is_dlss_on = core::getBool(Config, "UseDlss");
    Mod.is_bias_on = core::getBool(Config, "SharperTextures");
    Mod.is_motion_fix_on = core::getBool(Config, "FixAttachedMotion");
    applySwitches(Mod);
}


// `mod::setSuspended` turns every effect off while the mod is suspended, and restores the
// switches when it resumes.
void mod::setSuspended(bool is_suspended) {
    Mod.is_suspended = is_suspended;
    applySwitches(Mod);
}
