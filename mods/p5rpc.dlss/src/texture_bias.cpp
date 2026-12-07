#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "dlss.h"

// `texture_bias` gives the game's anisotropic samplers a negative mipmap bias while DLSS
// upscales; otherwise, textures sampled at the render size would look blurred at the output
// size. It hooks the engine's sampler setup and picks the samplers as Luma's P5R module does.
namespace texture_bias {

namespace {

using dlss::Size;

// The engine's sampler setup (0x140221120), found by its entry. A requested bias equal to one of
// three engine globals (-4096, -4097 or -4098) selects a bias global; any other requested value
// selects the default bias at `state` + 0x2CC. The sampler gets anisotropic filtering only when
// the flag at `state` + 0x2D0 is set, its three filters are not point filters, and it has no
// comparison.
const char* const SAMPLER_PATTERN =
    "F3 41 0F 10 40 1C 4C 8B C9 0F 2E 05 ?? ?? ?? ?? 44 8B DA F3 0F 10 91 CC 02 00 00 75 0A "
    "F3 0F 10 15 ?? ?? ?? ?? EB 24 0F 2E 05 ?? ?? ?? ?? 75 0A F3 0F 10 15 ?? ?? ?? ?? EB 11 "
    "0F 2E 05 ?? ?? ?? ?? 75 08 F3 0F 10 15 ?? ?? ?? ?? 45 8B 10 0F B6 91 D0 02 00 00";

// Offsets in `SAMPLER_PATTERN` of the instructions that read the engine globals. Each sentinel
// comparison (`ucomiss xmm0, [rip + x]`) is 7 bytes long, and each bias load
// (`movss xmm2, [rip + x]`) is 8. Samplers with the first sentinel keep their bias, and the
// code does not read its bias load (at 0x1D).
const int AUTO_SENTINEL_OFFSET = 0x09;
const int SECOND_SENTINEL_OFFSET = 0x27;
const int SECOND_BIAS_OFFSET = 0x30;
const int THIRD_SENTINEL_OFFSET = 0x3A;
const int THIRD_BIAS_OFFSET = 0x43;
const int COMPARE_LENGTH = 7;
const int LOAD_LENGTH = 8;

// The sampler description holds three filter modes as `int32_t` at 0x00, 0x04 and 0x08 (0 means
// point filtering), the requested bias at 0x1C and the comparison mode at 0x20.
const int REQUESTED_BIAS_OFFSET = 0x1C;
const int COMPARISON_OFFSET = 0x20;
const int DESCRIPTION_BYTES = 0x24;
const int DEFAULT_BIAS_OFFSET = 0x2CC;              // float in the engine's sampler state
const int ANISOTROPY_FLAG_OFFSET = 0x2D0;           // byte in the engine's sampler state
const int FILTER_COUNT = 3;
const float DLSS_EXTRA_BIAS = 1.0f;                 // in mipmap levels, as in Luma

using SetSamplerFunction = uint64_t (*)(uint8_t* state, uint32_t slot,
                                        const uint8_t* description);

// The engine globals that `SAMPLER_PATTERN` reads. `auto_sentinel` (-4096) selects a bias that
// depends on the resolution, and each other sentinel selects the bias global after it.
struct EngineValues {
    const float* auto_sentinel;
    const float* second_sentinel;
    const float* second_bias;
    const float* third_sentinel;
    const float* third_bias;
};

SetSamplerFunction original_set_sampler = nullptr;
EngineValues engine = {};

// `set_enabled` and `update` write these values, and the sampler hook reads them while the game
// renders. `is_active` is true only while the switch is on and the current frame is upscaled.
std::atomic<bool> is_switch_on = true;
std::atomic<bool> is_active = false;
std::atomic<float> active_bias = 0.0f;


// `is_anisotropic` tells whether the engine would set up the sampler in `description` with
// anisotropic filtering, by the same tests as its sampler setup.
bool is_anisotropic(const uint8_t* state, const uint8_t* description)
{
    if (state[ANISOTROPY_FLAG_OFFSET] == 0 ||
        core::read_at<int32_t>(description, COMPARISON_OFFSET) != 0) {
        return false;
    }
    for (int index = 0; index < FILTER_COUNT; index++) {
        int filter_offset = index * static_cast<int>(sizeof(int32_t));
        if (core::read_at<int32_t>(description, filter_offset) == 0) {
            return false;
        }
    }
    return true;
}


// `find_effective_bias` returns the bias that the engine would apply for `requested_bias`: a bias
// global for the second and third sentinels, and the default bias for any other value.
float find_effective_bias(const uint8_t* state, float requested_bias)
{
    if (requested_bias == *engine.second_sentinel) {
        return *engine.second_bias;
    }
    if (requested_bias == *engine.third_sentinel) {
        return *engine.third_bias;
    }
    return core::read_at<float>(state, DEFAULT_BIAS_OFFSET);
}


// `on_set_sampler` replaces the engine's sampler setup. As in Luma, only anisotropic samplers
// with no bias get the DLSS bias, and samplers with the resolution-dependent bias (-4096) keep it.
// The engine stores the bias in its sampler entry for `slot`, and only the default bias can
// carry an arbitrary value there.
uint64_t on_set_sampler(uint8_t* state, uint32_t slot, const uint8_t* description)
{
    if (!is_active.load(std::memory_order_relaxed)) {
        return original_set_sampler(state, slot, description);
    }
    float requested_bias = core::read_at<float>(description, REQUESTED_BIAS_OFFSET);
    bool needs_dlss_bias = requested_bias != *engine.auto_sentinel &&
                           find_effective_bias(state, requested_bias) == 0.0f &&
                           is_anisotropic(state, description);
    if (!needs_dlss_bias) {
        return original_set_sampler(state, slot, description);
    }

    // A copy of the description requests a bias of 0, and the engine then takes the default
    // bias. A sentinel with a zero bias global would otherwise skip the default bias.
    uint8_t plain[DESCRIPTION_BYTES];
    memcpy(plain, description, sizeof plain);
    float no_bias = 0.0f;
    memcpy(&plain[REQUESTED_BIAS_OFFSET], &no_bias, sizeof no_bias);

    // The default bias holds the DLSS bias only during the call; otherwise, the samplers that
    // the hook leaves alone would get it too.
    float* default_bias = reinterpret_cast<float*>(&state[DEFAULT_BIAS_OFFSET]);
    float saved_bias = *default_bias;
    *default_bias = active_bias.load(std::memory_order_relaxed);
    uint64_t result = original_set_sampler(state, slot, plain);
    *default_bias = saved_bias;
    return result;
}


// `find_global` returns the engine global that the RIP-relative instruction at `offset` in
// `function` reads. `length` is the full instruction length in bytes.
const float* find_global(uint8_t* function, int offset, int length)
{
    return reinterpret_cast<const float*>(core::rip_target(&function[offset], length));
}

}


// `install` finds and hooks the engine's sampler setup. Failure is logged and leaves the
// textures at their usual sharpness, while DLSS still works.
bool install()
{
    uint8_t* function = core::find_pattern(SAMPLER_PATTERN);
    if (function == nullptr) {
        core::write_log("Could not find the sampler setup; textures keep their sharpness.");
        return false;
    }
    engine = {
        .auto_sentinel = find_global(function, AUTO_SENTINEL_OFFSET, COMPARE_LENGTH),
        .second_sentinel = find_global(function, SECOND_SENTINEL_OFFSET, COMPARE_LENGTH),
        .second_bias = find_global(function, SECOND_BIAS_OFFSET, LOAD_LENGTH),
        .third_sentinel = find_global(function, THIRD_SENTINEL_OFFSET, COMPARE_LENGTH),
        .third_bias = find_global(function, THIRD_BIAS_OFFSET, LOAD_LENGTH),
    };

    if (!core::create_hook(function, on_set_sampler, &original_set_sampler) ||
        !core::enable_hook(function)) {
        core::write_log("Could not hook the sampler setup; textures keep their sharpness.");
        return false;
    }
    core::write_log("Texture bias: hooked the sampler setup at 0x%llX (sentinels %.0f, %.0f, "
                    "%.0f).", core::hex(function), *engine.auto_sentinel,
                    *engine.second_sentinel, *engine.third_sentinel);
    return true;
}


// `set_enabled` applies the switch for sharper textures. Turning it off takes effect at once,
// and turning it on takes effect at the next `update`.
void set_enabled(bool is_enabled)
{
    is_switch_on = is_enabled;
    if (!is_enabled) {
        is_active = false;
    }
}


// `update` sets the DLSS bias for the current frame, as Luma computes it: the base-2 log of the
// render scale, minus one more mipmap level. Textures sampled at the render size then keep the
// detail of the output size.
void update(bool is_upscaled, Size render_size, Size output_size)
{
    if (!is_upscaled || !is_switch_on.load(std::memory_order_relaxed)) {
        is_active = false;
        return;
    }

    // The larger height keeps the render scale at most 1. A render height above the output
    // height would otherwise raise the bias above -1.
    float render_height = static_cast<float>(render_size.height);
    float output_height = static_cast<float>(std::max(render_size.height, output_size.height));
    active_bias = std::log2(render_height / output_height) - DLSS_EXTRA_BIAS;
    is_active = true;
}

}
