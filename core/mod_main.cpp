#include "mod_main.h"

#include <mutex>

#include "hook.h"
#include "log.h"

// The exports in this file pass calls from the C# shim (shim/Startup.cs) to the mod code in the
// `mod` namespace, after reading the settings JSON.

namespace {

// `EntryMutex` serializes the exports, so that settings never apply during `mod::start`.
std::mutex EntryMutex;
constinit std::string Directory;        // copy of `ModHost::mod_directory`
constinit bool IsStarted = false;

}        // --------------------- END namespace ---------------------


// `mod_start` sets up logging and the hook library, then starts the mod. A mod that finds none
// of its game functions still counts as started.
bool mod_start(const core::ModHost *Host, const char *settings_json) {
    // A shim built against an older, shorter `ModHost` would make the reads below go past its
    // end. Nothing is logged here because the log writer is not set yet.
    std::lock_guard lock(EntryMutex);
    if (Host->size < sizeof(core::ModHost)) {
        return false;
    }

    // The shim frees the directory string after this call returns.
    core::setLogWriter(Host->consoleWriter);
    Directory = Host->mod_directory;

    core::Settings Config;
    if (!core::parseSettings(Config, settings_json) || !core::startHooks()) {
        return false;
    }

    mod::start(Config);
    IsStarted = true;
    return true;
}


// `mod_apply_settings` passes changed settings to the mod. It ignores calls before a successful
// `mod_start`, when the mod has no hooks to configure.
void mod_apply_settings(const char *settings_json) {
    std::lock_guard lock(EntryMutex);
    core::Settings Config;
    if (!IsStarted || !core::parseSettings(Config, settings_json)) {
        return;
    }

    core::writeLog("Config updated, applying.");
    mod::applySettings(Config);
}


// `mod_set_suspended` passes a suspend or resume request to the mod once it has started.
void mod_set_suspended(bool is_suspended) {
    std::lock_guard lock(EntryMutex);
    if (IsStarted) {
        mod::setSuspended(is_suspended);
    }
}


namespace core {

// `modDirectory` returns the directory copied by `mod_start`.
const std::string &modDirectory() {
    return Directory;
}

}        // --------------------- END namespace core ---------------------
