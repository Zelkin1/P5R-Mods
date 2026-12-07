#pragma once

#include <d3d11.h>

#include <string>

#include "nvsdk_ngx.h"

// Access to NVIDIA NGX through the core library of the installed driver (_nvngx.dll), without
// the SDK's static library. The SDK helpers in nvsdk_ngx_helpers_d3d.h work on top of it.
namespace ngx {

// `start` loads the driver's NGX core library and starts NGX on `device`. NGX loads the DLSS
// library (nvngx_dlss.dll) from `feature_folder` and writes its data there. The path must be
// absolute; NGX would not find the library from a relative path. On failure, `start` returns
// `false` and stores the reason in `error`.
bool start(ID3D11Device* device, const std::wstring& feature_folder, std::string* error);

// `get_capability_parameters` returns the NGX capability parameters for the SDK helpers that
// create and evaluate the DLSS feature, or null before `start` succeeds.
NVSDK_NGX_Parameter* get_capability_parameters();

// `is_dlss_available` checks that the GPU and driver support DLSS. Call it only after `start`
// succeeds. When DLSS is not available, it returns `false` and stores the reason in `reason`.
bool is_dlss_available(std::string* reason);

// `release_feature` releases a DLSS feature created with `NGX_D3D11_CREATE_DLSS_EXT`.
void release_feature(NVSDK_NGX_Handle* handle);

}
