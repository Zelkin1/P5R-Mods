#pragma once

#include <cstdint>

// Function hooks on game code, made with the MinHook library. A hook replaces the start of a
// game function with a jump to a detour, and gives back an `original` pointer that runs the
// unchanged function. Each function writes a log line when it fails.

namespace core {

// `startHooks` starts MinHook. The mod loader entry calls it before `mod::start`, and it returns
// true when MinHook is already running.
bool startHooks();

// `createHookUntyped` prepares a hook on `target`, stores the original function pointer in
// `*original`, and leaves the hook off until `enableHook`. Mods call the typed `createHook`.
bool createHookUntyped(uint8_t *target, void *detour, void **original);

// `enableHook` switches on the hook created on `target`.
bool enableHook(uint8_t *target);

// `setHooksEnabled` switches every created hook on or off at once, for example while the mod
// is suspended. It does not log failures.
void setHooksEnabled(bool is_enabled);


// `createHook` is the typed form of `createHookUntyped`. The template ties `detour` and
// `original` to one function type; otherwise, a detour with other parameters would compile.
template <typename Function>
bool createHook(uint8_t *target, Function *detour, Function **original) {
    return createHookUntyped(target, reinterpret_cast<void *>(detour),
                             reinterpret_cast<void **>(original));
}

}
