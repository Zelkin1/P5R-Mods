#include <atomic>
#include <cstdint>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/mod_main.h"
#include "game.h"

namespace {

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    game::SetupBattleFunction *setupBattle;
};

constinit Originals Orig = {};
constinit std::atomic<bool> IsAdvantageRemoved = false;


// `onSetupBattle` replaces the game's battle setup. While `IsAdvantageRemoved` is true, it
// sets up a player ambush (start type 2 in `request`) as a normal battle.
uintptr_t onSetupBattle(uint8_t *battle, uint8_t *request) {
    uint16_t start_type = game::readStartType(request);
    bool is_converted = start_type == game::player_advantage_start && IsAdvantageRemoved;
    if (is_converted)
        game::writeStartType(request, game::normal_start);

    // The start type is restored after the setup; the field task that made the request
    // could otherwise read the changed value after the battle.
    uintptr_t result = Orig.setupBattle(battle, request);
    if (is_converted) {
        game::writeStartType(request, start_type);
        core::writeLog("Encounter %u: your ambush starts as a normal battle.",
                       game::readEncounter(request));
    }
    return result;
}

}        // --------------------- END namespace ---------------------


// `mod::start` applies the first settings and hooks the battle setup. When the setup or its read
// of the start type is not found, ambushes stay vanilla.
void mod::start(const core::Settings &Config) {
    mod::applySettings(Config);

    uint8_t *match = core::findPattern(game::setup_battle_signature);
    uint8_t *setup_battle = match != nullptr ? match - game::setup_signature_offset : nullptr;
    bool is_type_read_found =
        setup_battle != nullptr && core::bytesMatch(&setup_battle[game::start_type_load_offset],
                                                    {0x0F, 0xB7, 0x4F, game::start_type_offset});
    if (!is_type_read_found) {
        core::writeLog("Could not find the game's battle setup (unsupported game version, or "
                       "another mod has changed it); ambushes stay vanilla.");
        return;
    }

    if (!core::createHook(setup_battle, onSetupBattle, &Orig.setupBattle))
        return;
    core::setHooksEnabled(true);
    core::writeLog("Hooked the battle setup at 0x%llX.", core::hex(setup_battle));
}


// `mod::applySettings` reads the "RemoveAmbushAdvantage" switch at start and after each change
// in the Reloaded-II configuration window.
void mod::applySettings(const core::Settings &Config) {
    IsAdvantageRemoved = core::getBool(Config, "RemoveAmbushAdvantage");
    core::writeLog("Ambush advantage: %s.", IsAdvantageRemoved ? "removed" : "vanilla");
}


void mod::setSuspended(bool is_suspended) {
    core::setHooksEnabled(!is_suspended);
}
