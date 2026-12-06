#include "hook.h"

#include <MinHook.h>

#include "log.h"

// Function hooks through MinHook, with each failure written to the mod log.

namespace core {

// `start_hooks` starts MinHook before the mod creates any hook. A repeated `mod_start` call would
// find MinHook already started, and this case is not an error.
bool start_hooks()
{
    MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
        write_log("Could not start the hook library (%s).", MH_StatusToString(status));
        return false;
    }
    return true;
}


// `create_hook_untyped` prepares a hook that sends calls of `target` to `detour`, and stores in
// `original` a pointer that calls the unhooked function. The hook stays off until `enable_hook`.
bool create_hook_untyped(uint8_t* target, void* detour, void** original)
{
    MH_STATUS status = MH_CreateHook(target, detour, original);
    if (status != MH_OK) {
        write_log("Could not hook the function at 0x%llX (%s).", hex(target),
                  MH_StatusToString(status));
        return false;
    }
    return true;
}


// `enable_hook` switches on the hook that `create_hook_untyped` created for `target`.
bool enable_hook(uint8_t* target)
{
    MH_STATUS status = MH_EnableHook(target);
    if (status != MH_OK) {
        write_log("Could not switch on the hook at 0x%llX (%s).", hex(target),
                  MH_StatusToString(status));
        return false;
    }
    return true;
}


// `set_hooks_enabled` switches every created hook on or off at once, for mod suspend and resume.
// Code patches made without MinHook stay in place.
void set_hooks_enabled(bool is_enabled)
{
    if (is_enabled) {
        MH_EnableHook(MH_ALL_HOOKS);
    } else {
        MH_DisableHook(MH_ALL_HOOKS);
    }
}

}
