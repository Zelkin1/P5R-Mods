#include <atomic>
#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/mod_main.h"

namespace {

// The signature starts `SETUP_SIGNATURE_OFFSET` bytes into the battle setup, because another mod
// that hooks the function first replaces its first bytes with a jump.
const char* SETUP_BATTLE_SIGNATURE =
    "48 89 70 08 48 8B D9 4C 89 60 10 48 8B FA 4C 89 68 18 45 32 E4 4C 89 70 E0 4C 89 78 D8 "
    "8B 42 04 89 81 78 02 00 00";
const int SETUP_SIGNATURE_OFFSET = 0x1D;
const int START_TYPE_LOAD_OFFSET = 0x400;
const int START_TYPE_OFFSET = 2;
const int ENCOUNTER_OFFSET = 4;
const uint16_t NORMAL_START = 0;
const uint16_t PLAYER_ADVANTAGE_START = 2;

using SetupBattleFn = uintptr_t(uint8_t* battle, uint8_t* request);

SetupBattleFn* original_setup_battle = nullptr;
std::atomic<bool> is_advantage_removed = false;


// `write_start_type` stores `start_type` in the battle `request`; the field is not aligned.
void write_start_type(uint8_t* request, uint16_t start_type)
{
    std::memcpy(&request[START_TYPE_OFFSET], &start_type, sizeof start_type);
}


// `on_setup_battle` replaces the game's battle setup. While `is_advantage_removed` is true, it
// sets up a player ambush (start type 2 in `request`) as a normal battle.
uintptr_t on_setup_battle(uint8_t* battle, uint8_t* request)
{
    uint16_t start_type = core::read_at<uint16_t>(request, START_TYPE_OFFSET);
    uint32_t encounter = core::read_at<uint32_t>(request, ENCOUNTER_OFFSET);
    bool is_converted = start_type == PLAYER_ADVANTAGE_START && is_advantage_removed;
    if (is_converted)
        write_start_type(request, NORMAL_START);

    // The start type is restored after the setup; the field task that made the request
    // could otherwise read the changed value after the battle.
    uintptr_t result = original_setup_battle(battle, request);
    if (is_converted) {
        write_start_type(request, start_type);
        core::write_log("Encounter %u: your ambush starts as a normal battle.", encounter);
    }
    return result;
}

}


// `mod::start` applies the first settings and hooks the battle setup. When the setup or its read
// of the start type is not found, ambushes stay vanilla.
void mod::start(const core::Settings& settings)
{
    mod::apply_settings(settings);

    uint8_t* match = core::find_pattern(SETUP_BATTLE_SIGNATURE);
    uint8_t* setup_battle = match != nullptr ? match - SETUP_SIGNATURE_OFFSET : nullptr;
    bool is_type_read_found =
        setup_battle != nullptr &&
        core::bytes_match(&setup_battle[START_TYPE_LOAD_OFFSET],
                          {0x0F, 0xB7, 0x4F, START_TYPE_OFFSET});
    if (!is_type_read_found) {
        core::write_log("Could not find the game's battle setup (unsupported game version, or "
                        "another mod has changed it); ambushes stay vanilla.");
        return;
    }

    if (!core::create_hook(setup_battle, on_setup_battle, &original_setup_battle))
        return;
    core::set_hooks_enabled(true);
    core::write_log("Hooked the battle setup at 0x%llX.", core::hex(setup_battle));
}


// `mod::apply_settings` reads the "RemoveAmbushAdvantage" switch at start and after each change
// in the Reloaded-II configuration window.
void mod::apply_settings(const core::Settings& settings)
{
    is_advantage_removed = settings.get_bool("RemoveAmbushAdvantage");
    core::write_log("Ambush advantage: %s.", is_advantage_removed ? "removed" : "vanilla");
}


void mod::set_suspended(bool is_suspended)
{
    core::set_hooks_enabled(!is_suspended);
}
