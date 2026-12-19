#include <atomic>
#include <cmath>
#include <cstring>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "dlss.h"
#include "game.h"

// `texture_bias` gives the game's anisotropic samplers a negative mipmap bias while DLSS
// upscales; otherwise, textures sampled at the render size would look blurred at the output
// size. It hooks the engine's sampler setup and picks the samplers as Luma's P5R module does.
namespace texture_bias {

namespace {

constexpr float dlss_extra_bias = 1.0f;        // in mipmap levels, as in Luma

// Bias globals found by `game::sampler_signature`; each sentinel selects the global after it.
struct EngineValues {
    const float *auto_sentinel;
    const float *second_sentinel;
    const float *second_bias;
    const float *third_sentinel;
    const float *third_bias;
};

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    game::SetSamplerFunction setSampler;
};

constinit Originals Orig = {};
constinit EngineValues Engine = {};

// Written by `setEnabled` and `update`, read by the sampler hook while the game renders.
constinit std::atomic<bool> IsSwitchOn = true;
constinit std::atomic<bool> IsActive = false;        // switch on and current frame upscaled
constinit std::atomic<float> ActiveBias = 0.0f;


// `isAnisotropic` tells whether the engine would set up the sampler in `description` with
// anisotropic filtering, by the same tests as its sampler setup.
bool isAnisotropic(const uint8_t *state, const uint8_t *description) {
    if (!game::isAnisotropyAllowed(state) || game::readComparison(description) != 0)
        return false;

    for (int i = 0; i < game::filter_count; i++) {
        if (game::readFilter(description, i) == 0)
            return false;
    }
    return true;
}


// `findEffectiveBias` returns the bias that the engine would apply for `requested_bias`: a bias
// global for the second and third sentinels, and the default bias for any other value.
float findEffectiveBias(const EngineValues &Values, const uint8_t *state, float requested_bias) {
    if (requested_bias == *Values.second_sentinel) {
        return *Values.second_bias;
    }
    if (requested_bias == *Values.third_sentinel) {
        return *Values.third_bias;
    }
    float default_bias = game::readDefaultBias(state);
    return default_bias;
}


// `onSetSampler` replaces the engine's sampler setup. As in Luma, only anisotropic samplers with
// no bias receive the DLSS bias, written to the default bias, the only field that holds any value.
uint64_t onSetSampler(uint8_t *state, uint32_t slot, const uint8_t *description) {
    if (!IsActive.load(std::memory_order_relaxed)) {
        return Orig.setSampler(state, slot, description);
    }
    float requested_bias = game::readRequestedBias(description);
    bool needs_dlss_bias = requested_bias != *Engine.auto_sentinel &&
                           findEffectiveBias(Engine, state, requested_bias) == 0.0f &&
                           isAnisotropic(state, description);
    if (!needs_dlss_bias) {
        return Orig.setSampler(state, slot, description);
    }

    // A copy of the description requests a bias of 0, and the engine then takes the default
    // bias. A sentinel with a zero bias global would otherwise skip the default bias.
    uint8_t plain[game::description_bytes];
    std::memcpy(plain, description, sizeof plain);
    float no_bias = 0.0f;
    std::memcpy(&plain[game::requested_bias_offset], &no_bias, sizeof no_bias);

    // The default bias holds the DLSS bias only during the call; otherwise, the samplers that
    // the hook leaves alone would get it too.
    float *default_bias = game::findDefaultBias(state);
    float saved_bias = *default_bias;
    *default_bias = ActiveBias.load(std::memory_order_relaxed);
    uint64_t result = Orig.setSampler(state, slot, plain);
    *default_bias = saved_bias;
    return result;
}


// `findGlobal` returns the engine global that the RIP-relative instruction at `offset` in
// `function` reads. `length` is the full instruction length in bytes.
const float *findGlobal(uint8_t *function, int offset, int length) {
    return reinterpret_cast<const float *>(core::ripTarget(&function[offset], length));
}

}        // --------------------- END namespace ---------------------


// `install` finds and hooks the engine's sampler setup. On failure, which is logged, the texture
// bias is skipped, and DLSS still runs.
void install() {
    uint8_t *function = core::findPattern(game::sampler_signature);
    if (function == nullptr) {
        core::writeLog("Could not find the sampler setup; textures keep their sharpness.");
        return;
    }
    Engine = {
        .auto_sentinel = findGlobal(function, game::auto_sentinel_offset, game::compare_length),
        .second_sentinel =
            findGlobal(function, game::second_sentinel_offset, game::compare_length),
        .second_bias = findGlobal(function, game::second_bias_offset, game::load_length),
        .third_sentinel = findGlobal(function, game::third_sentinel_offset, game::compare_length),
        .third_bias = findGlobal(function, game::third_bias_offset, game::load_length),
    };

    if (!core::createHook(function, onSetSampler, &Orig.setSampler) ||
        !core::enableHook(function)) {
        core::writeLog("Could not hook the sampler setup; textures keep their sharpness.");
        return;
    }
    core::writeLog("Texture bias: hooked the sampler setup at 0x%llX (sentinels %.0f, %.0f, "
                   "%.0f).",
                   core::hex(function), *Engine.auto_sentinel, *Engine.second_sentinel,
                   *Engine.third_sentinel);
}


// `setEnabled` applies the switch for sharper textures. Turning it off takes effect at once,
// and turning it on takes effect at the next `update`.
void setEnabled(bool is_enabled) {
    IsSwitchOn = is_enabled;
    if (!is_enabled) {
        IsActive = false;
    }
}


// `update` sets the DLSS bias of the current frame as Luma does: the base-2 log of the render
// scale minus one level, so that textures at the render size show the detail of the output size.
void update(bool is_upscaled, dlss::Size RenderSize, dlss::Size OutputSize) {
    if (!is_upscaled || !IsSwitchOn.load(std::memory_order_relaxed)) {
        IsActive = false;
        return;
    }

    float render_height = static_cast<float>(RenderSize.height);
    float output_height = static_cast<float>(OutputSize.height);
    ActiveBias = std::log2(render_height / output_height) - dlss_extra_bias;
    IsActive = true;
}

}        // --------------------- END namespace texture_bias ---------------------
