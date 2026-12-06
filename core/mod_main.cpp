#include "mod_main.h"

#include <mutex>

#include "hook.h"
#include "log.h"

// The exports in this file pass calls from the C# shim (shim/Startup.cs) to the mod code in the
// `mod` namespace, after reading the settings JSON.

namespace {

// `entry_mutex` keeps the exports from running at the same time. A host that called them from
// several threads could otherwise apply settings while `mod::start` installs the hooks.
std::mutex entry_mutex;
std::string directory;                         // copy of `ModHost::mod_directory`
bool is_started = false;


// `parse_settings` reads `settings_json` into `settings`, and logs when the text is not valid.
bool parse_settings(const char* settings_json, core::Settings* settings)
{
    if (!settings->parse(settings_json)) {
        core::write_log("Could not read the settings passed by the mod loader.");
        return false;
    }
    return true;
}

}


// `mod_start` sets up logging and the hook library, then starts the mod. A mod that finds none
// of its game functions still counts as started.
bool mod_start(const ModHost* host, const char* settings_json)
{
    // A shim built against an older, shorter `ModHost` would make the reads below go past its
    // end. Nothing is logged here because the log writer is not set yet.
    std::lock_guard lock(entry_mutex);
    if (host->size < sizeof(ModHost)) {
        return false;
    }

    // The shim frees the directory string after this call returns.
    core::set_log_writer(host->write_log);
    directory = host->mod_directory;

    core::Settings settings;
    if (!parse_settings(settings_json, &settings) || !core::start_hooks()) {
        return false;
    }

    mod::start(settings);
    is_started = true;
    return true;
}


// `mod_apply_settings` passes changed settings to the mod. It ignores calls before a successful
// `mod_start`, when the mod has no hooks to configure.
void mod_apply_settings(const char* settings_json)
{
    std::lock_guard lock(entry_mutex);
    core::Settings settings;
    if (!is_started || !parse_settings(settings_json, &settings)) {
        return;
    }

    core::write_log("Config updated, applying.");
    mod::apply_settings(settings);
}


// `mod_set_suspended` passes a suspend or resume request to the mod once it has started.
void mod_set_suspended(bool is_suspended)
{
    std::lock_guard lock(entry_mutex);
    if (is_started) {
        mod::set_suspended(is_suspended);
    }
}


namespace core {

// `mod_directory` returns the directory copied by `mod_start`.
const std::string& mod_directory()
{
    return directory;
}

}
