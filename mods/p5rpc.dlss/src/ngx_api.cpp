#include <windows.h>

#include <cstring>
#include <string>

#include "core/log.h"
#include "ngx_api.h"

namespace {

// NGX identifies a custom-engine application by a GUID project ID and an engine version string.
// The mod uses its own GUID. TODO: confirm whether NVIDIA needs to register it.
const char* const PROJECT_ID = "a3f0c6d2-5e1b-4c7a-9d84-2b6e1f0c9a57";
const char* const ENGINE_VERSION = "1.0";
const wchar_t* const CORE_FILE_NAME = L"\\_nvngx.dll";                // appended to the NGX core folder

// A registry value under `HKEY_LOCAL_MACHINE`.
struct RegistryValue {
    const wchar_t* key;
    const wchar_t* name;
};

// The registry values that can hold the NGX core folder, tried in order. They are the keys and
// the order of `NGXLoadCoreLibrary` in the SDK's `nvsdk_ngx_loader.h`.
const RegistryValue CORE_FOLDER_VALUES[] = {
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

// Vtable slots of `NVSDK_NGX_Parameter`. The driver builds this class with MSVC. MSVC groups the
// overloads of a virtual function and orders them in reverse. A GCC call through the class would
// use the declaration order in `nvsdk_ngx_params.h` and reach the wrong method. The mod therefore
// calls each slot by number. A set and get round-trip against the driver verified these numbers.
enum ParameterSlot {
    SET_VOID_POINTER = 0,
    SET_D3D11_RESOURCE = 2,
    SET_INT = 3,
    SET_UINT = 4,
    SET_DOUBLE = 5,
    SET_FLOAT = 6,
    SET_ULL = 7,
    GET_VOID_POINTER = 8,
    GET_D3D11_RESOURCE = 10,
    GET_INT = 11,
    GET_UINT = 12,
    GET_DOUBLE = 13,
    GET_FLOAT = 14,
    GET_ULL = 15,
};

// Signatures of the `_nvngx.dll` exports. They differ from the SDK's static-library API:
// `Init_ProjectID` takes the SDK version before the feature info, as the `_nvngx.dll`
// disassembly shows.
using InitFunction = NVSDK_NGX_Result (*)(const char* project_id, NVSDK_NGX_EngineType engine_type,
                                          const char* engine_version, const wchar_t* data_folder,
                                          ID3D11Device* device, NVSDK_NGX_Version version,
                                          const NVSDK_NGX_FeatureCommonInfo* info);
using GetParametersFunction = NVSDK_NGX_Result (*)(NVSDK_NGX_Parameter** parameters);
using CreateFeatureFunction = NVSDK_NGX_Result (*)(ID3D11DeviceContext* context,
                                                   NVSDK_NGX_Feature feature,
                                                   NVSDK_NGX_Parameter* parameters,
                                                   NVSDK_NGX_Handle** handle);
using EvaluateFeatureFunction = NVSDK_NGX_Result (*)(ID3D11DeviceContext* context,
                                                     const NVSDK_NGX_Handle* handle,
                                                     const NVSDK_NGX_Parameter* parameters,
                                                     void* progress_callback);
using ReleaseFeatureFunction = NVSDK_NGX_Result (*)(NVSDK_NGX_Handle* handle);

// The core library exports that the mod calls, filled by `load_core`.
struct CoreFunctions {
    InitFunction init;
    GetParametersFunction get_capability_parameters;
    CreateFeatureFunction create_feature;
    EvaluateFeatureFunction evaluate_feature;
    ReleaseFeatureFunction release_feature;
};

CoreFunctions core_library = {};
NVSDK_NGX_Parameter* capability_parameters = nullptr;       // set by `ngx::start`


// `find_parameter_method` reads the method at `slot` from the vtable of `parameters`. The vtable
// pointer is the first field of the object, as in any MSVC class with virtual functions.
template <typename Function>
Function find_parameter_method(const NVSDK_NGX_Parameter* parameters, ParameterSlot slot)
{
    void* const* vtable = *reinterpret_cast<void* const* const*>(parameters);
    return reinterpret_cast<Function>(vtable[slot]);
}


// `set_parameter` calls the setter at `slot` for the parameter `name`. On x64, an MSVC method
// takes `this` as a hidden first argument. A plain function pointer with the object as its first
// argument can therefore call it.
template <typename Value>
void set_parameter(NVSDK_NGX_Parameter* parameters, ParameterSlot slot, const char* name,
                   Value value)
{
    using Setter = void (*)(NVSDK_NGX_Parameter*, const char*, Value);
    find_parameter_method<Setter>(parameters, slot)(parameters, name, value);
}


// `get_parameter` calls the getter at `slot` for the parameter `name`, the same way as
// `set_parameter`, and returns the NGX result.
template <typename Value>
NVSDK_NGX_Result get_parameter(NVSDK_NGX_Parameter* parameters, ParameterSlot slot,
                               const char* name, Value* value)
{
    using Getter = NVSDK_NGX_Result (*)(NVSDK_NGX_Parameter*, const char*, Value*);
    return find_parameter_method<Getter>(parameters, slot)(parameters, name, value);
}


// `write_ngx_log` is the NGX logging callback. It writes each NGX message to the mod log, without
// the line ending that NGX adds and the mod log adds again.
void NVSDK_CONV write_ngx_log(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature)
{
    std::string line = message;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.pop_back();
    }
    core::write_log("NGX: %s", line.c_str());
}


// `read_core_folder` reads the NGX core folder from the first registry value in
// `CORE_FOLDER_VALUES` that exists, and returns false when none does.
bool read_core_folder(std::wstring* folder)
{
    for (const RegistryValue& value : CORE_FOLDER_VALUES) {
        wchar_t path[MAX_PATH] = {};
        DWORD path_byte_count = sizeof path;
        LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE, value.key, value.name, RRF_RT_REG_SZ,
                                      nullptr, path, &path_byte_count);
        if (status == ERROR_SUCCESS) {
            *folder = path;
            return true;
        }
    }
    return false;
}


// `resolve` stores the address of the export `name` in `function`, and describes a missing
// export in `error`.
template <typename Function>
bool resolve(HMODULE library, const char* name, Function* function, std::string* error)
{
    // A direct cast from `FARPROC` could trigger the GCC warning `-Wcast-function-type`; the cast
    // through `void*` avoids it.
    FARPROC address = GetProcAddress(library, name);
    *function = reinterpret_cast<Function>(reinterpret_cast<void*>(address));
    if (*function == nullptr) {
        *error = std::string("the NGX core library has no ") + name;
        return false;
    }
    return true;
}


// `load_core` loads the NVIDIA driver's NGX core library, `_nvngx.dll`, and fills `core_library`
// with its exports. The SDK's static library would do this, but it builds only with MSVC.
bool load_core(std::string* error)
{
    std::wstring folder;
    if (!read_core_folder(&folder)) {
        *error = "the NVIDIA driver has no NGX core folder in the registry";
        return false;
    }

    std::wstring path = folder + CORE_FILE_NAME;
    HMODULE library = LoadLibraryW(path.c_str());
    if (library == nullptr) {
        *error = "cannot load _nvngx.dll (error " + std::to_string(GetLastError()) + ")";
        return false;
    }

    CoreFunctions& functions = core_library;
    return resolve(library, "NVSDK_NGX_D3D11_Init_ProjectID", &functions.init, error) &&
           resolve(library, "NVSDK_NGX_D3D11_GetCapabilityParameters",
                   &functions.get_capability_parameters, error) &&
           resolve(library, "NVSDK_NGX_D3D11_CreateFeature", &functions.create_feature, error) &&
           resolve(library, "NVSDK_NGX_D3D11_EvaluateFeature", &functions.evaluate_feature,
                   error) &&
           resolve(library, "NVSDK_NGX_D3D11_ReleaseFeature", &functions.release_feature, error);
}


// `format_result` formats an NGX result code as 8 hexadecimal digits for the log.
std::string format_result(NVSDK_NGX_Result result)
{
    char text[16];
    snprintf(text, sizeof text, "0x%08X", static_cast<unsigned>(result));
    return text;
}

}


// The SDK helpers in `nvsdk_ngx_helpers_d3d.h` call these C functions. The SDK's static library
// would define them. Here they call the parameter vtable slots and the core library exports.
extern "C" {

// The `NVSDK_NGX_Parameter_Set*` and `NVSDK_NGX_Parameter_Get*` functions each set or get one
// parameter type through its vtable slot.
void NVSDK_NGX_Parameter_SetI(NVSDK_NGX_Parameter* parameters, const char* name, int value)
{
    set_parameter(parameters, SET_INT, name, value);
}


void NVSDK_NGX_Parameter_SetUI(NVSDK_NGX_Parameter* parameters, const char* name,
                               unsigned int value)
{
    set_parameter(parameters, SET_UINT, name, value);
}


void NVSDK_NGX_Parameter_SetF(NVSDK_NGX_Parameter* parameters, const char* name, float value)
{
    set_parameter(parameters, SET_FLOAT, name, value);
}


void NVSDK_NGX_Parameter_SetD(NVSDK_NGX_Parameter* parameters, const char* name, double value)
{
    set_parameter(parameters, SET_DOUBLE, name, value);
}


void NVSDK_NGX_Parameter_SetULL(NVSDK_NGX_Parameter* parameters, const char* name,
                                unsigned long long value)
{
    set_parameter(parameters, SET_ULL, name, value);
}


void NVSDK_NGX_Parameter_SetD3d11Resource(NVSDK_NGX_Parameter* parameters, const char* name,
                                          ID3D11Resource* value)
{
    set_parameter(parameters, SET_D3D11_RESOURCE, name, value);
}


void NVSDK_NGX_Parameter_SetVoidPointer(NVSDK_NGX_Parameter* parameters, const char* name,
                                        void* value)
{
    set_parameter(parameters, SET_VOID_POINTER, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetI(NVSDK_NGX_Parameter* parameters, const char* name,
                                          int* value)
{
    return get_parameter(parameters, GET_INT, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetUI(NVSDK_NGX_Parameter* parameters, const char* name,
                                           unsigned int* value)
{
    return get_parameter(parameters, GET_UINT, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetF(NVSDK_NGX_Parameter* parameters, const char* name,
                                          float* value)
{
    return get_parameter(parameters, GET_FLOAT, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetD(NVSDK_NGX_Parameter* parameters, const char* name,
                                          double* value)
{
    return get_parameter(parameters, GET_DOUBLE, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetULL(NVSDK_NGX_Parameter* parameters, const char* name,
                                            unsigned long long* value)
{
    return get_parameter(parameters, GET_ULL, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetD3d11Resource(NVSDK_NGX_Parameter* parameters,
                                                      const char* name, ID3D11Resource** value)
{
    return get_parameter(parameters, GET_D3D11_RESOURCE, name, value);
}


NVSDK_NGX_Result NVSDK_NGX_Parameter_GetVoidPointer(NVSDK_NGX_Parameter* parameters,
                                                    const char* name, void** value)
{
    return get_parameter(parameters, GET_VOID_POINTER, name, value);
}


// `NVSDK_NGX_D3D11_CreateFeature` creates an NGX feature, such as DLSS, through the core library.
NVSDK_NGX_Result NVSDK_NGX_D3D11_CreateFeature(ID3D11DeviceContext* context,
                                               NVSDK_NGX_Feature feature,
                                               NVSDK_NGX_Parameter* parameters,
                                               NVSDK_NGX_Handle** handle)
{
    return core_library.create_feature(context, feature, parameters, handle);
}


// `NVSDK_NGX_D3D11_EvaluateFeature_C` runs a created feature on the inputs in `parameters`.
NVSDK_NGX_Result NVSDK_NGX_D3D11_EvaluateFeature_C(ID3D11DeviceContext* context,
                                                   const NVSDK_NGX_Handle* handle,
                                                   const NVSDK_NGX_Parameter* parameters,
                                                   PFN_NVSDK_NGX_ProgressCallback_C)
{
    // The core export gets no progress callback, and the caller's callback is dropped.
    // TODO: confirm that DLSS never reports progress.
    return core_library.evaluate_feature(context, handle, parameters, nullptr);
}

}


namespace ngx {

// `start` loads the NGX core library, starts NGX on `device`, and reads the capability
// parameters. NGX looks for the DLSS library in `feature_folder` and uses it as its data folder.
// With the DLSS override of the NVIDIA app on, the driver loads its own DLSS library instead.
bool start(ID3D11Device* device, const std::wstring& feature_folder, std::string* error)
{
    if (!load_core(error)) {
        return false;
    }

    // NGX messages go only to the mod log, through `write_ngx_log`.
    const wchar_t* folders[] = {feature_folder.c_str()};
    NVSDK_NGX_FeatureCommonInfo info = {
        .PathListInfo = {
            .Path = folders,
            .Length = 1,
        },
        .InternalData = nullptr,
        .LoggingInfo = {
            .LoggingCallback = write_ngx_log,
            .MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON,
            .DisableOtherLoggingSinks = true,
        },
    };

    NVSDK_NGX_Result result = core_library.init(PROJECT_ID, NVSDK_NGX_ENGINE_TYPE_CUSTOM,
                                                ENGINE_VERSION, feature_folder.c_str(), device,
                                                NVSDK_NGX_Version_API, &info);
    if (NVSDK_NGX_FAILED(result)) {
        *error = "NGX did not start (" + format_result(result) + ")";
        return false;
    }

    result = core_library.get_capability_parameters(&capability_parameters);
    if (NVSDK_NGX_FAILED(result) || capability_parameters == nullptr) {
        *error = "NGX has no capability parameters (" + format_result(result) + ")";
        return false;
    }
    return true;
}


// `get_capability_parameters` returns the capability parameters, or null before `start` succeeds.
NVSDK_NGX_Parameter* get_capability_parameters()
{
    return capability_parameters;
}


// `is_dlss_available` checks the capability parameters for DLSS support. When DLSS is not
// available, it describes the cause and the NGX init result in `reason`.
bool is_dlss_available(std::string* reason)
{
    int is_available = 0;
    NVSDK_NGX_Parameter_GetI(capability_parameters, NVSDK_NGX_Parameter_SuperSampling_Available,
                             &is_available);
    if (is_available != 0) {
        return true;
    }

    int needs_driver = 0;
    int init_result = 0;
    NVSDK_NGX_Parameter_GetI(capability_parameters,
                             NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver);
    NVSDK_NGX_Parameter_GetI(capability_parameters,
                             NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &init_result);
    *reason = needs_driver != 0 ? "DLSS needs a newer NVIDIA driver"
                                : "DLSS is not available on this GPU";
    *reason += " (init result " + format_result(static_cast<NVSDK_NGX_Result>(init_result)) + ")";
    return false;
}


// `release_feature` releases a feature that `NVSDK_NGX_D3D11_CreateFeature` created.
void release_feature(NVSDK_NGX_Handle* handle)
{
    core_library.release_feature(handle);
}

}
