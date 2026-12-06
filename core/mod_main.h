#pragma once

#include <cstdint>
#include <string>

#include "settings.h"

// Interface between the C# shim (shim/Startup.cs) and the C++ part of each mod. The shim loads
// the mod DLL, calls the three exports below, and passes the user settings as UTF-8 JSON text.
// The `ModHost` layout and the export signatures must match the shim's `NativeHost` struct and
// function pointers; otherwise, the calls would pass wrong data.

// Services the shim passes to `mod_start`. Its layout matches `NativeHost` in shim/Startup.cs.
struct ModHost {
    uint32_t size;                             // `sizeof` the struct, as built by the shim
    void (*write_log)(const char* line);       // writes one UTF-8 line to the Reloaded-II log
    const char* mod_directory;                 // UTF-8 path, valid only during `mod_start`
};

extern "C" {
// `mod_start` starts the mod once all mods have loaded. It returns `false` when the mod could not
// start (host struct too short, unreadable settings, or no hook library); the other exports then
// do nothing.
__declspec(dllexport) bool mod_start(const ModHost* host, const char* settings_json);

// `mod_apply_settings` passes settings that the user changed in the mod loader.
__declspec(dllexport) void mod_apply_settings(const char* settings_json);

// `mod_set_suspended` suspends or resumes the mod when the user does so in the mod loader.
__declspec(dllexport) void mod_set_suspended(bool is_suspended);
}

// Each mod implements these functions. The exports above call them one at a time.
namespace mod {

// `start` searches the game code and installs the hooks, with the settings at start-up.
void start(const core::Settings& settings);

// `apply_settings` applies settings changed while the game runs.
void apply_settings(const core::Settings& settings);

// `set_suspended` switches the mod effects off while `is_suspended` is `true`.
void set_suspended(bool is_suspended);

}

namespace core {

// `mod_directory` returns the mod folder path, or an empty string before `mod_start`.
const std::string& mod_directory();

}
