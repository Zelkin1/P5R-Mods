#pragma once

#include <cstdint>

// Function hooks on game code, made with the MinHook library. A hook replaces the start of a
// game function with a jump to a detour, and gives back an `original` pointer that runs the
// unchanged function. Each function writes a log line when it fails.

namespace core {

// `start_hooks` starts MinHook. The mod loader entry calls it before `mod::start`, and it returns
// true when MinHook is already running.
bool start_hooks();

// `create_hook_untyped` prepares a hook on `target` and stores the original function pointer in
// `*original`. The hook stays off until `enable_hook` switches it on. Mods call the typed
// `create_hook` below instead.
bool create_hook_untyped(uint8_t* target, void* detour, void** original);

// `enable_hook` switches on the hook created on `target`.
bool enable_hook(uint8_t* target);

// `set_hooks_enabled` switches every created hook on or off at once, for example while the mod
// is suspended. It does not log failures.
void set_hooks_enabled(bool is_enabled);


// `create_hook` is the typed form of `create_hook_untyped`. The template ties `detour` and
// `original` to one function type; otherwise, a detour with other parameters would compile.
template <typename Function>
bool create_hook(uint8_t* target, Function* detour, Function** original)
{
    return create_hook_untyped(target, reinterpret_cast<void*>(detour),
                               reinterpret_cast<void**>(original));
}

}
