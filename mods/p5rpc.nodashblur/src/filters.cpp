#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "screen_filters.h"

namespace filters {

namespace {

// Byte signature for the engine's task creation (P5R.exe+0x1943D0 in the Steam version).
const char* TASK_CREATE_SIGNATURE =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8B F1 41 8B E9 "
    "48 8B 0D ?? ?? ?? ?? 45 8B F0 48 8B FA E8";

// The task log lists only the tasks with a name that contains one of these parts; otherwise, it
// would list every task the game creates. It stops after `MAX_LOGGED_TASKS` lines, and task names
// are cut at `MAX_TASK_NAME_LENGTH` characters.
const char* LOGGED_NAME_PARTS[] = {"filter", "dng", "heart", "fls_back", "cross_fade"};
const int MAX_LOGGED_TASKS = 200;
const int MAX_TASK_NAME_LENGTH = 64;

// Byte signature for the draw that the field color filter task queues each frame
// (P5R.exe+0x118D210 in the Steam version).
const char* SKY_FILTER_DRAW_SIGNATURE =
    "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 41 54 41 56 41 57 48 81 EC 80 00 "
    "00 00 8B 0D ?? ?? ?? ?? 45 33 C0 0F 29 70 D8 48 8B FA 0F 29 78 C8 44 0F 29 40 B8 44 0F 29 "
    "48 A8";

// Byte signature for the code that sets the alert pulse intensity (P5R.exe+0x10BE070 in the
// Steam version). It loads the range ends 60 and 100 into `xmm1` and `xmm2`, converts the
// security level to a float in `xmm0`, and calls the level mapping at `LEVEL_CALL_OFFSET`. After
// that call, the code sets the intensity to 1 in the alert state; the hook leaves that case.
const char* ALERT_INTENSITY_SIGNATURE =
    "F3 0F 10 15 ?? ?? ?? ?? F3 0F 10 0D ?? ?? ?? ?? 66 0F 6E C0 0F 5B C0 E8 ?? ?? ?? ?? 48 8B 8F "
    "F8 00 00 00 0F 28 F0 E8 ?? ?? ?? ?? 84 C0 74 08 F3 0F 10 35";
const int LEVEL_CALL_OFFSET = 0x17;
const uint8_t CALL_OPCODE = 0xE8;        // x86 `call rel32`

// The hook passes `argument_4` to `argument_6` and `argument_11` through unchanged.
// TODO: confirm what these task creation arguments mean.
using TaskCreateFn = intptr_t(intptr_t parent, const char* name, intptr_t priority,
                              intptr_t argument_4, intptr_t argument_5, intptr_t argument_6,
                              intptr_t update, intptr_t render, intptr_t destroy, intptr_t work,
                              intptr_t argument_11);
using SkyFilterDrawFn = intptr_t(intptr_t unused, intptr_t filter);
using MapLevelFn = float(float level, float low, float high);

// The switches and counters below are atomic: the hooks read them on game threads, while the
// settings code writes the switches from other threads.
TaskCreateFn* original_task_create = nullptr;
std::atomic<int> logged_task_count = 0;

SkyFilterDrawFn* original_sky_filter_draw = nullptr;
std::atomic<bool> is_sky_filter_removed = true;
std::atomic<int> skipped_sky_filter_draws = 0;

MapLevelFn* original_map_level = nullptr;
std::atomic<bool> is_alert_pulse_removed = false;


// `read_task_name` copies a task name for the log. It stops at the terminating zero or any other
// character outside printable ASCII, and after at most `MAX_TASK_NAME_LENGTH` characters.
std::string read_task_name(const char* name)
{
    const char FIRST_PRINTABLE = ' ';
    const char LAST_PRINTABLE = '~';
    int length = 0;
    while (length < MAX_TASK_NAME_LENGTH && name[length] >= FIRST_PRINTABLE &&
           name[length] <= LAST_PRINTABLE) {
        length++;
    }
    return std::string(name, length);
}


// `describe_address` writes a game code address as an offset from the P5R.exe base, or "none"
// for a missing callback. Unlike the absolute address, the offset does not depend on where
// Windows loads the game; an address outside P5R.exe gives a meaningless offset.
std::string describe_address(intptr_t address)
{
    if (address == 0) {
        return "none";
    }

    char text[48];
    uintptr_t offset = address - reinterpret_cast<intptr_t>(core::game_image().base);
    snprintf(text, sizeof text, "P5R.exe+0x%llX", static_cast<unsigned long long>(offset));
    return text;
}


// `is_logged_task` checks whether a task name contains one of the `LOGGED_NAME_PARTS`.
bool is_logged_task(const std::string& name)
{
    for (const char* part : LOGGED_NAME_PARTS) {
        if (name.find(part) != std::string::npos) {
            return true;
        }
    }
    return false;
}


// `on_task_create` replaces the engine's task creation and logs each screen-filter task with its
// callbacks. The log helps to find a bluish filter that the mod does not identify yet.
intptr_t on_task_create(intptr_t parent, const char* name, intptr_t priority,
                        intptr_t argument_4, intptr_t argument_5, intptr_t argument_6,
                        intptr_t update, intptr_t render, intptr_t destroy, intptr_t work,
                        intptr_t argument_11)
{
    intptr_t task = original_task_create(parent, name, priority, argument_4, argument_5,
                                         argument_6, update, render, destroy, work, argument_11);
    if (task == 0 || name == nullptr) {
        return task;
    }

    // Two threads could both pass the cap check and log one extra line; this is harmless.
    std::string task_name = read_task_name(name);
    if (is_logged_task(task_name) && logged_task_count < MAX_LOGGED_TASKS) {
        logged_task_count++;
        std::string update_text = describe_address(update);
        std::string render_text = describe_address(render);
        std::string destroy_text = describe_address(destroy);
        core::write_log("Task created: %s (update %s, render %s, destroy %s).", task_name.c_str(),
                        update_text.c_str(), render_text.c_str(), destroy_text.c_str());
    }
    return task;
}


// `on_sky_filter_draw` skips the draw that the field color filter task queues each frame while a
// filter is set. The task keeps its filter state and fade timing; switching back shows the
// filter at once.
intptr_t on_sky_filter_draw(intptr_t unused, intptr_t filter)
{
    if (!is_sky_filter_removed) {
        return original_sky_filter_draw(unused, filter);
    }

    // The draw runs every frame; only the first skipped draw is logged.
    if (++skipped_sky_filter_draws == 1) {
        core::write_log("Removed the slow bluish filter (shown once per session).");
    }
    return 0;
}


// `on_map_level` replaces the level mapping that sets the alert pulse intensity: the game maps
// security levels 60 to 100 onto 0 to 1. With the switch on, it returns 0 and the pulse task
// stops. The heartbeat sound and the rumble come from another task and stay.
float on_map_level(float level, float low, float high)
{
    if (is_alert_pulse_removed) {
        return 0.0f;
    }
    return original_map_level(level, low, high);
}

}


// `install_task_log` hooks the engine's task creation with `on_task_create`. Many filter tasks,
// and the code that creates them, run from game code that stays encrypted; task creation is the
// one place where all of them show.
void install_task_log()
{
    uint8_t* task_create = core::find_pattern(TASK_CREATE_SIGNATURE);
    if (task_create == nullptr) {
        core::write_log("Could not find the engine's task creation (unsupported game version); "
                        "filter tasks are not logged.");
        return;
    }

    if (core::create_hook(task_create, on_task_create, &original_task_create) &&
        core::enable_hook(task_create)) {
        core::write_log("Hooked the engine's task creation at 0x%llX (filter tasks are logged).",
                        core::hex(task_create));
    }
}


// `install_sky_filter` hooks the field color filter draw with `on_sky_filter_draw`.
void install_sky_filter()
{
    uint8_t* draw = core::find_pattern(SKY_FILTER_DRAW_SIGNATURE);
    if (draw == nullptr) {
        core::write_log("Could not find the field's colour filter (unsupported game version); the "
                        "slow bluish filter stays.");
        return;
    }

    if (core::create_hook(draw, on_sky_filter_draw, &original_sky_filter_draw) &&
        core::enable_hook(draw)) {
        core::write_log("Hooked the field's colour filter at 0x%llX (slow bluish filter).",
                        core::hex(draw));
    }
}


// `install_alert_pulse` points the level mapping call in the alert pulse code at `on_map_level`.
// The call goes through a jump placed near it: a `call rel32` reaches only 2 GB, and the mod DLL
// could load farther away from the game code.
void install_alert_pulse()
{
    uint8_t* site = core::find_pattern(ALERT_INTENSITY_SIGNATURE);
    if (site == nullptr) {
        core::write_log("Could not find the alert pulse's intensity code (unsupported game "
                        "version); the alert pulse stays.");
        return;
    }

    // A match without a `call` at the offset would be other code, and patching it could crash
    // the game.
    uint8_t* level_call = &site[LEVEL_CALL_OFFSET];
    if (*level_call != CALL_OPCODE) {
        core::write_log("Alert pulse: the intensity code does not look as expected; it stays.");
        return;
    }

    uint8_t* jump = core::place_jump_near(level_call, reinterpret_cast<void*>(on_map_level));
    if (jump == nullptr) {
        core::write_log("Alert pulse: no memory near the game code; it stays.");
        return;
    }

    // The original target is read before `retarget_call` overwrites it.
    original_map_level = reinterpret_cast<MapLevelFn*>(core::call_target(level_call));
    core::retarget_call(level_call, jump);
    core::write_log("Hooked the alert pulse's intensity at 0x%llX.", core::hex(site));
}


// `set_sky_filter_removed` switches the bluish filter removal on or off from the next draw.
void set_sky_filter_removed(bool is_removed)
{
    is_sky_filter_removed = is_removed;
}


// `set_alert_pulse_removed` switches the high security pulse removal on or off. A change shows
// the next time the game sets the pulse intensity.
void set_alert_pulse_removed(bool is_removed)
{
    is_alert_pulse_removed = is_removed;
}

}
