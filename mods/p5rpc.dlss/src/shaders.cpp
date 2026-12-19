#include <d3dcompiler.h>

#include <cstring>

#include "core/log.h"
#include "dlss.h"

namespace shaders {

// `compile` compiles the HLSL `source` (entry point `main`) for the shader model `target`, such
// as "ps_5_0", and returns the bytecode, or null after it logs the compiler errors.
dlss::ComPtr<ID3DBlob> compile(const char *source, const char *target) {
    dlss::ComPtr<ID3DBlob> code;
    dlss::ComPtr<ID3DBlob> errors;
    HRESULT result = D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, "main",
                                target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(result)) {
        const char *message = errors != nullptr
                                  ? static_cast<const char *>(errors->GetBufferPointer())
                                  : "no message";
        core::writeLog("Shader compilation failed (0x%08lX): %s",
                       static_cast<unsigned long>(result), message);
        return nullptr;
    }
    return code;
}

}        // --------------------- END namespace shaders ---------------------
