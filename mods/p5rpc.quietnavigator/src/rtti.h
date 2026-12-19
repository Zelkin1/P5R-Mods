#pragma once

#include <cstdint>

namespace rtti {

// `rtti::find_vtable` returns the first slot of the primary vtable of the game class whose
// decorated RTTI name is `type_name` (`.?AVName@support@btl@@`), or nullptr when none is found.
uint8_t* find_vtable(const char* type_name);

}
