#pragma once

#include <d3d11.h>

#include <string>

#include "nvsdk_ngx.h"

// Access to NVIDIA NGX through the core library of the installed driver (_nvngx.dll), without
// the SDK's static library. The SDK helpers in nvsdk_ngx_helpers_d3d.h work on top of it.
namespace ngx {

// `start` starts NGX on `device` and checks DLSS support; on failure, `error` holds the reason.
// NGX loads nvngx_dlss.dll from `feature_folder`, an absolute path, and writes its data there.
bool start(ID3D11Device* device, const std::wstring& feature_folder, std::string* error);

// `get_capability_parameters` returns the NGX capability parameters for the SDK helpers that
// create and evaluate the DLSS feature, or null until `start` has read them.
NVSDK_NGX_Parameter* get_capability_parameters();

// `release_feature` releases a DLSS feature created with `NGX_D3D11_CREATE_DLSS_EXT`.
void release_feature(NVSDK_NGX_Handle* handle);

}
