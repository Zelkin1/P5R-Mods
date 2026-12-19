#include <windows.h>

#include <cstdio>
#include <string>

#include "core/log.h"
#include "ngx_api.h"

namespace {

// Own NGX project GUID and engine version. TODO: confirm whether NVIDIA must register it.
constexpr const char *project_id = "a3f0c6d2-5e1b-4c7a-9d84-2b6e1f0c9a57";
constexpr const char *engine_version = "1.0";
constexpr const wchar_t *core_file_name =
    L"\\_nvngx.dll";        // appended to the NGX core folder

// A registry value under `HKEY_LOCAL_MACHINE`.
struct RegistryValue {
    const wchar_t *key;
    const wchar_t *name;
};

// Registry values that can hold the NGX core folder, in the order of `NGXLoadCoreLibrary`.
constexpr RegistryValue core_folder_values[] = {
    {
        .key = L"System\\CurrentControlSet\\Services\\nvlddmkm\\Parameters\\NGXCore",
        .name = L"NGXPath",
    },
    {
        .key = L"System\\CurrentControlSet\\Services\\nvlddmkm\\NGXCore",
        .name = L"NGXPath",
    },
    {
        .key = L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore",
        .name = L"FullPath",
    },
};

// `NVSDK_NGX_Parameter` vtable slots in MSVC order (reverse-engineering.md, "NGX core library").
enum ParameterSlot {
    SET_D3D11_RESOURCE = 2,
    SET_INT = 3,
    SET_UINT = 4,
    SET_DOUBLE = 5,
    SET_FLOAT = 6,
    SET_ULL = 7,
    GET_INT = 11,
    GET_UINT = 12,
    GET_DOUBLE = 13,
    GET_FLOAT = 14,
    GET_ULL = 15,
};

// Types of the `_nvngx.dll` exports, which differ from the SDK's static-library API
// (reverse-engineering.md, "NGX core library").
using InitFunction = NVSDK_NGX_Result (*)(const char *project_id,
                                          NVSDK_NGX_EngineType engine_type,
                                          const char *engine_version,
                                          const wchar_t *data_folder,
                                          ID3D11Device *device,
                                          NVSDK_NGX_Version version,
                                          const NVSDK_NGX_FeatureCommonInfo *Info);
using GetParametersFunction = NVSDK_NGX_Result (*)(NVSDK_NGX_Parameter **parameters);
using CreateFeatureFunction = NVSDK_NGX_Result (*)(ID3D11DeviceContext *context,
                                                   NVSDK_NGX_Feature feature,
                                                   NVSDK_NGX_Parameter *parameters,
                                                   NVSDK_NGX_Handle **handle);
using EvaluateFeatureFunction = NVSDK_NGX_Result (*)(ID3D11DeviceContext *context,
                                                     const NVSDK_NGX_Handle *Handle,
                                                     const NVSDK_NGX_Parameter *parameters,
                                                     void *progress_callback);
using ReleaseFeatureFunction = NVSDK_NGX_Result (*)(NVSDK_NGX_Handle *Handle);

// The core library exports that the mod calls, filled by `loadCore`.
struct CoreFunctions {
    InitFunction init;
    GetParametersFunction getCapabilityParameters;
    CreateFeatureFunction createFeature;
    EvaluateFeatureFunction evaluateFeature;
    ReleaseFeatureFunction releaseFeature;
};

constinit CoreFunctions Exports = {};
constinit NVSDK_NGX_Parameter *CapabilityParameters = nullptr;        // set by `ngx::start`


// `findParameterMethod` reads the method at `slot` from the vtable of `parameters`. The vtable
// pointer is the first field of the object, as in any MSVC class with virtual functions.
template <typename Function>
Function findParameterMethod(const NVSDK_NGX_Parameter *parameters, ParameterSlot slot) {
    void *const *vtable = *reinterpret_cast<void *const *const *>(parameters);
    return reinterpret_cast<Function>(vtable[slot]);
}


// `setParameter` calls the setter at `slot` for the parameter `name`. An x64 MSVC method takes
// `this` as a hidden first argument, so that a plain function pointer can call it.
template <typename Value>
void setParameter(NVSDK_NGX_Parameter *parameters,
                  ParameterSlot slot,
                  const char *name,
                  Value value) {

    using Setter = void (*)(NVSDK_NGX_Parameter *, const char *, Value);
    findParameterMethod<Setter>(parameters, slot)(parameters, name, value);
}


// `getParameter` calls the getter at `slot` for the parameter `name`, the same way as
// `setParameter`, and returns the NGX result.
template <typename Value>
NVSDK_NGX_Result getParameter(NVSDK_NGX_Parameter *parameters,
                              ParameterSlot slot,
                              const char *name,
                              Value *value) {

    using Getter = NVSDK_NGX_Result (*)(NVSDK_NGX_Parameter *, const char *, Value *);
    return findParameterMethod<Getter>(parameters, slot)(parameters, name, value);
}


// `writeNgxLog` is the NGX logging callback. It writes each NGX message to the mod log, without
// the line ending that NGX adds and the mod log adds again.
void NVSDK_CONV writeNgxLog(const char *message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
    std::string line = message;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.pop_back();
    }
    core::writeLog("NGX: %s", line.c_str());
}


// `resolve` stores the address of the export `name` in `function`, and describes a missing
// export in `error`.
template <typename Function>
bool resolve(HMODULE Library, const char *name, Function *function, std::string *error) {
    // A direct cast from `FARPROC` could trigger the GCC warning `-Wcast-function-type`; the cast
    // through `void*` avoids it.
    FARPROC address = GetProcAddress(Library, name);
    *function = reinterpret_cast<Function>(reinterpret_cast<void *>(address));
    if (*function == nullptr) {
        *error = std::string("the NGX core library has no ") + name;
        return false;
    }
    return true;
}


// `loadCore` loads the NVIDIA driver's NGX core library, `_nvngx.dll`, and fills `Functions`
// with its exports. The SDK's static library would do this, but it builds only with MSVC.
bool loadCore(CoreFunctions &Functions, std::string *error) {
    // The NGX core folder comes from the first registry value in `core_folder_values` that
    // exists.
    std::wstring folder;
    bool is_found = false;
    for (const RegistryValue &Value : core_folder_values) {
        wchar_t path[MAX_PATH] = {};
        DWORD path_byte_count = sizeof path;
        LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, Value.key, Value.name, RRF_RT_REG_SZ,
                                      nullptr, path, &path_byte_count);
        if (status == ERROR_SUCCESS) {
            folder = path;
            is_found = true;
            break;
        }
    }
    if (!is_found) {
        *error = "the NVIDIA driver has no NGX core folder in the registry";
        return false;
    }

    std::wstring path = folder + core_file_name;
    HMODULE Library = LoadLibraryW(path.c_str());
    if (Library == nullptr) {
        *error = "cannot load _nvngx.dll (error " + std::to_string(GetLastError()) + ")";
        return false;
    }

    bool is_resolved =
        resolve(Library, "NVSDK_NGX_D3D11_Init_ProjectID", &Functions.init, error) &&
        resolve(Library, "NVSDK_NGX_D3D11_GetCapabilityParameters",
                &Functions.getCapabilityParameters, error) &&
        resolve(Library, "NVSDK_NGX_D3D11_CreateFeature", &Functions.createFeature, error) &&
        resolve(Library, "NVSDK_NGX_D3D11_EvaluateFeature", &Functions.evaluateFeature, error) &&
        resolve(Library, "NVSDK_NGX_D3D11_ReleaseFeature", &Functions.releaseFeature, error);
    return is_resolved;
}


// `formatResult` formats an NGX result code as 8 hexadecimal digits for the log.
std::string formatResult(NVSDK_NGX_Result result) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08X", static_cast<unsigned>(result));
    return text;
}


// `isDlssAvailable` checks the capability `parameters` for DLSS support. When DLSS is not
// available, it describes the cause and the NGX init result in `reason`.
bool isDlssAvailable(NVSDK_NGX_Parameter *parameters, std::string *reason) {
    int is_available = 0;
    NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_Available,
                             &is_available);
    if (is_available != 0) {
        return true;
    }

    int needs_driver = 0;
    int init_result = 0;
    NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver,
                             &needs_driver);
    NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult,
                             &init_result);
    *reason = needs_driver != 0 ? "DLSS needs a newer NVIDIA driver"
                                : "DLSS is not available on this GPU";
    *reason += " (init result " + formatResult(static_cast<NVSDK_NGX_Result>(init_result)) + ")";
    return false;
}

}        // --------------------- END namespace ---------------------


// The SDK helpers in `nvsdk_ngx_helpers_d3d.h` call these C functions. The SDK's static library
// would define them. Here they call the parameter vtable slots and the core library exports.
extern "C" {

// The `NVSDK_NGX_Parameter_Set*` and `NVSDK_NGX_Parameter_Get*` functions each set or get one
// parameter type through its vtable slot.
void NVSDK_NGX_Parameter_SetI(NVSDK_NGX_Parameter *parameters, const char *name, int value) {
    setParameter(parameters, SET_INT, name, value);
}


void NVSDK_NGX_Parameter_SetUI(NVSDK_NGX_Parameter *parameters,
                               const char *name,
                               unsigned int value) {

    setParameter(parameters, SET_UINT, name, value);
}


void NVSDK_NGX_Parameter_SetF(NVSDK_NGX_Parameter *parameters, const char *name, float value) {
    setParameter(parameters, SET_FLOAT, name, value);
}


void NVSDK_NGX_Parameter_SetD(NVSDK_NGX_Parameter *parameters, const char *name, double value) {
    setParameter(parameters, SET_DOUBLE, name, value);
}


void NVSDK_NGX_Parameter_SetULL(NVSDK_NGX_Parameter *parameters,
                                const char *name,
                                unsigned long long value) {

    setParameter(parameters, SET_ULL, name, value);
}


void NVSDK_NGX_Parameter_SetD3d11Resource(NVSDK_NGX_Parameter *parameters,
                                          const char *name,
                                          ID3D11Resource *value) {

    setParameter(parameters, SET_D3D11_RESOURCE, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetI(NVSDK_NGX_Parameter *parameters,
                                          const char *name,
                                          int *value) {

    return getParameter(parameters, GET_INT, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetUI(NVSDK_NGX_Parameter *parameters,
                                           const char *name,
                                           unsigned int *value) {

    return getParameter(parameters, GET_UINT, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetF(NVSDK_NGX_Parameter *parameters,
                                          const char *name,
                                          float *value) {

    return getParameter(parameters, GET_FLOAT, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetD(NVSDK_NGX_Parameter *parameters,
                                          const char *name,
                                          double *value) {

    return getParameter(parameters, GET_DOUBLE, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetULL(NVSDK_NGX_Parameter *parameters,
                                            const char *name,
                                            unsigned long long *value) {

    return getParameter(parameters, GET_ULL, name, value);
}


// `NVSDK_NGX_D3D11_CreateFeature` creates an NGX feature, such as DLSS, through the core library.
NVSDK_NGX_Result NVSDK_NGX_D3D11_CreateFeature(ID3D11DeviceContext *context,
                                               NVSDK_NGX_Feature feature,
                                               NVSDK_NGX_Parameter *parameters,
                                               NVSDK_NGX_Handle **handle) {

    return Exports.createFeature(context, feature, parameters, handle);
}


// `NVSDK_NGX_D3D11_EvaluateFeature_C` runs a created feature on the inputs in `parameters`.
NVSDK_NGX_Result NVSDK_NGX_D3D11_EvaluateFeature_C(ID3D11DeviceContext *context,
                                                   const NVSDK_NGX_Handle *Handle,
                                                   const NVSDK_NGX_Parameter *parameters,
                                                   PFN_NVSDK_NGX_ProgressCallback_C) {

    // The core export gets no progress callback, and the caller's callback is dropped.
    // TODO: confirm that DLSS never reports progress.
    return Exports.evaluateFeature(context, Handle, parameters, nullptr);
}
}


namespace ngx {

// `start` loads the NGX core library, starts NGX on `device` with `feature_folder` as its DLSS
// and data folder, and checks DLSS support. An NVIDIA app override loads the driver's own DLSS.
bool start(ID3D11Device *device, const std::wstring &feature_folder, std::string *error) {
    if (!loadCore(Exports, error)) {
        return false;
    }

    // NGX messages go only to the mod log, through `writeNgxLog`.
    const wchar_t *folders[] = {feature_folder.c_str()};
    NVSDK_NGX_FeatureCommonInfo Info = {
        .PathListInfo =
            {
                .Path = folders,
                .Length = 1,
            },
        .InternalData = nullptr,
        .LoggingInfo =
            {
                .LoggingCallback = writeNgxLog,
                .MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON,
                .DisableOtherLoggingSinks = true,
            },
    };

    NVSDK_NGX_Result result =
        Exports.init(project_id, NVSDK_NGX_ENGINE_TYPE_CUSTOM, engine_version,
                     feature_folder.c_str(), device, NVSDK_NGX_Version_API, &Info);
    if (NVSDK_NGX_FAILED(result)) {
        *error = "NGX did not start (" + formatResult(result) + ")";
        return false;
    }

    result = Exports.getCapabilityParameters(&CapabilityParameters);
    if (NVSDK_NGX_FAILED(result) || CapabilityParameters == nullptr) {
        *error = "NGX has no capability parameters (" + formatResult(result) + ")";
        return false;
    }

    bool is_available = isDlssAvailable(CapabilityParameters, error);
    return is_available;
}


// `getCapabilityParameters` returns the capability parameters, or null until `start` has read
// them.
NVSDK_NGX_Parameter *getCapabilityParameters() {
    return CapabilityParameters;
}


// `releaseFeature` releases a feature that `NVSDK_NGX_D3D11_CreateFeature` created.
void releaseFeature(NVSDK_NGX_Handle *Handle) {
    Exports.releaseFeature(Handle);
}

}        // --------------------- END namespace ngx ---------------------
