#pragma once

#include <cstdint>

#include "core/image.h"
#include "dlss.h"

namespace game {

constexpr const char *present_call_signature = "48 8B 4B 10 44 8B C7 48 8B 01 FF 50 40";
constexpr int present_function_offset = -0x68;

constexpr const char *upload_signature =
    "48 89 5C 24 10 4C 89 4C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 8B 41 18 "
    "44 8B A4 24 90 00 00 00 48 8D 58 30 48 63 EA";

constexpr int vertex_stage = 0;
constexpr int transform_slot = 1;
constexpr int view_projection_slot = 2;
constexpr uint32_t register_bytes = 16;
constexpr uint32_t max_registers = 0x1C00 / register_bytes;

constexpr int engine_context_offset = 0x10;
constexpr int device_state_offset = 0x18;

constexpr const char *sampler_signature =
    "F3 41 0F 10 40 1C 4C 8B C9 0F 2E 05 ?? ?? ?? ?? 44 8B DA F3 0F 10 91 CC 02 00 00 75 0A "
    "F3 0F 10 15 ?? ?? ?? ?? EB 24 0F 2E 05 ?? ?? ?? ?? 75 0A F3 0F 10 15 ?? ?? ?? ?? EB 11 "
    "0F 2E 05 ?? ?? ?? ?? 75 08 F3 0F 10 15 ?? ?? ?? ?? 45 8B 10 0F B6 91 D0 02 00 00";

constexpr int auto_sentinel_offset = 0x09;
constexpr int second_sentinel_offset = 0x27;
constexpr int second_bias_offset = 0x30;
constexpr int third_sentinel_offset = 0x3A;
constexpr int third_bias_offset = 0x43;
constexpr int compare_length = 7;
constexpr int load_length = 8;

constexpr int filter_count = 3;
constexpr int requested_bias_offset = 0x1C;
constexpr int comparison_offset = 0x20;
constexpr int description_bytes = 0x24;

constexpr int default_bias_offset = 0x2CC;
constexpr int anisotropy_flag_offset = 0x2D0;

struct Matrix {
    float m[4][4];
};

struct ViewProjection {
    Matrix view_projection;
    Matrix view;
    float eye_position[4];
    Matrix previous_view_projection;
};

struct Transform {
    Matrix local_to_world;
    Matrix previous_local_to_world;
};

struct KnownShader {
    uint32_t crc;
    dlss::ShaderRole role;
};

constexpr KnownShader known_shaders[] = {
    {0xD434C03A, dlss::ShaderRole::LIGHT},        {0x5C4DD977, dlss::ShaderRole::LIGHT},
    {0xD51D54EF, dlss::ShaderRole::BLOOM_SELECT}, {0xCD84F54A, dlss::ShaderRole::BLOOM_SELECT},
    {0x9E6F2CA4, dlss::ShaderRole::BLOOM_FILTER}, {0x994E9696, dlss::ShaderRole::BLOOM_FILTER},
    {0x9F5D846E, dlss::ShaderRole::BLOOM_FILTER}, {0x182FC62F, dlss::ShaderRole::BLOOM_FILTER},
    {0x329EB6C6, dlss::ShaderRole::BLOOM_FILTER}, {0x67F7FD3B, dlss::ShaderRole::BLOOM_FILTER},
    {0x526CA67C, dlss::ShaderRole::BLOOM_FILTER}, {0xB6E26AC7, dlss::ShaderRole::COPY},
    {0x1601D274, dlss::ShaderRole::BLUR},         {0x9EE7A272, dlss::ShaderRole::FXAA},
    {0xBB722F0A, dlss::ShaderRole::SMAA_EDGES},   {0x4016ED43, dlss::ShaderRole::SMAA_WEIGHTS},
    {0x960502CC, dlss::ShaderRole::SMAA_BLEND},
};

using UploadFunction = uint64_t (*)(uint8_t *renderer,
                                    int stage,
                                    int slot,
                                    const void *data,
                                    uint32_t register_count);

using SetSamplerFunction = uint64_t (*)(uint8_t *state, uint32_t slot, const uint8_t *description);
using PresentFrameFunction = uint8_t (*)(uint8_t *renderer, uint32_t flags);


inline void *readEngineContext(const uint8_t *renderer) {
    auto *device_state = core::readAt<uint8_t *>(renderer, device_state_offset);
    auto *context = core::readAt<void *>(device_state, engine_context_offset);
    return context;
}


inline bool isAnisotropyAllowed(const uint8_t *state) {
    bool is_allowed = state[anisotropy_flag_offset] != 0;
    return is_allowed;
}


inline int32_t readFilter(const uint8_t *description, int index) {
    int filter_offset = index * static_cast<int>(sizeof(int32_t));
    int32_t filter = core::readAt<int32_t>(description, filter_offset);
    return filter;
}


inline int32_t readComparison(const uint8_t *description) {
    int32_t comparison = core::readAt<int32_t>(description, comparison_offset);
    return comparison;
}


inline float readRequestedBias(const uint8_t *description) {
    float bias = core::readAt<float>(description, requested_bias_offset);
    return bias;
}


inline float readDefaultBias(const uint8_t *state) {
    float bias = core::readAt<float>(state, default_bias_offset);
    return bias;
}


inline float *findDefaultBias(uint8_t *state) {
    auto *bias = reinterpret_cast<float *>(&state[default_bias_offset]);
    return bias;
}

}
