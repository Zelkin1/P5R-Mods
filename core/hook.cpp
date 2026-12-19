#include "hook.h"

#include <MinHook.h>

#include "log.h"

// Function hooks through MinHook, with each failure written to the mod log.

namespace core {

// `startHooks` starts MinHook before the mod creates any hook. A repeated `mod_start` call would
// find MinHook already started, and this case is not an error.
bool startHooks() {
    MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
        core::writeLog("Could not start the hook library (%s).", MH_StatusToString(status));
        return false;
    }
    return true;
}


// `createHookUntyped` prepares a hook that sends calls of `target` to `detour`, and stores in
// `original` a pointer that calls the unhooked function. The hook stays off until `enableHook`.
bool createHookUntyped(uint8_t *target, void *detour, void **original) {
    MH_STATUS status = MH_CreateHook(target, detour, original);
    if (status != MH_OK) {
        core::writeLog("Could not hook the function at 0x%llX (%s).", core::hex(target),
                       MH_StatusToString(status));
        return false;
    }
    return true;
}


// `enableHook` switches on the hook that `createHookUntyped` created for `target`.
bool enableHook(uint8_t *target) {
    MH_STATUS status = MH_EnableHook(target);
    if (status != MH_OK) {
        core::writeLog("Could not switch on the hook at 0x%llX (%s).", core::hex(target),
                       MH_StatusToString(status));
        return false;
    }
    return true;
}


// `setHooksEnabled` switches every created hook on or off at once, for mod suspend and resume.
// Code patches made without MinHook stay in place.
void setHooksEnabled(bool is_enabled) {
    if (is_enabled) {
        MH_EnableHook(MH_ALL_HOOKS);
    } else {
        MH_DisableHook(MH_ALL_HOOKS);
    }
}

}        // --------------------- END namespace core ---------------------
