#include <d3dcompiler.h>

#include <cstring>

#include "core/log.h"
#include "dlss.h"

namespace shaders {

// `compile` compiles the HLSL `source` for the shader model `target` (e.g. "ps_5_0") and
// returns the bytecode, or null after logging the compiler errors. Each mod shader has its
// entry point in a function named `main`.
dlss::ComPtr<ID3DBlob> compile(const char* source, const char* target)
{
    dlss::ComPtr<ID3DBlob> code;
    dlss::ComPtr<ID3DBlob> errors;
    HRESULT result = D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "main", target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(result)) {
        const char* message = errors != nullptr
                                  ? static_cast<const char*>(errors->GetBufferPointer())
                                  : "no message";
        core::write_log("Shader compilation failed (0x%08lX): %s",
                        static_cast<unsigned long>(result), message);
        return nullptr;
    }
    return code;
}

}
