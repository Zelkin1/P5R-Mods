#include <atomic>
#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/mod_main.h"

namespace {

// WHY: the signature skips the first bytes of the function; another mod that hooked the
// function first replaces them with a jump, as in game with the mods of the user.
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


uint16_t read_u16(const uint8_t* base, int offset)
{
    return core::read_at<uint16_t>(base, offset);
}


uint32_t read_u32(const uint8_t* base, int offset)
{
    return core::read_at<uint32_t>(base, offset);
}


void write_u16(uint8_t* base, int offset, uint16_t value)
{
    memcpy(&base[offset], &value, sizeof value);
}


uintptr_t on_setup_battle(uint8_t* battle, uint8_t* request)
{
    if (request == nullptr)
        return original_setup_battle(battle, request);

    uint16_t start_type = read_u16(request, START_TYPE_OFFSET);
    uint32_t encounter = read_u32(request, ENCOUNTER_OFFSET);
    bool is_converted = start_type == PLAYER_ADVANTAGE_START && is_advantage_removed;
    if (is_converted)
        write_u16(request, START_TYPE_OFFSET, NORMAL_START);

    // WHY: the start type is restored after the setup; the field task that made the request
    // could otherwise read the changed value after the battle.
    uintptr_t result = original_setup_battle(battle, request);
    if (is_converted) {
        write_u16(request, START_TYPE_OFFSET, start_type);
        core::write_log("Encounter %u: your ambush starts as a normal battle.", encounter);
    }
    return result;
}


bool install_hooks()
{
    uint8_t* match = core::find_pattern(SETUP_BATTLE_SIGNATURE);
    uint8_t* setup_battle = match != nullptr ? match - SETUP_SIGNATURE_OFFSET : nullptr;
    bool is_type_read_found =
        setup_battle != nullptr &&
        core::bytes_match(&setup_battle[START_TYPE_LOAD_OFFSET],
                          {0x0F, 0xB7, 0x4F, START_TYPE_OFFSET});
    if (!is_type_read_found) {
        core::write_log("Could not find the game's battle setup (unsupported game version, or "
                        "another mod has changed it); ambushes stay vanilla.");
        return false;
    }

    if (!core::create_hook(setup_battle, on_setup_battle, &original_setup_battle))
        return false;
    core::set_hooks_enabled(true);
    core::write_log("Hooked the battle setup at 0x%llX.", core::hex(setup_battle));
    return true;
}


void apply(const core::Settings& settings)
{
    is_advantage_removed = settings.get_bool("RemoveAmbushAdvantage");
    core::write_log("Ambush advantage: %s.", is_advantage_removed ? "removed" : "vanilla");
}

}


void mod::start(const core::Settings& settings)
{
    apply(settings);
    install_hooks();
}


void mod::apply_settings(const core::Settings& settings)
{
    apply(settings);
}


void mod::set_suspended(bool is_suspended)
{
    core::set_hooks_enabled(!is_suspended);
}
