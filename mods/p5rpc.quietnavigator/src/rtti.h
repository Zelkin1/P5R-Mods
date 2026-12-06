#pragma once

#include <cstdint>

// `find_vtable` finds the vtable of an MSVC class in the game image from its RTTI records.
// `type_name` is the decorated RTTI name, such as `.?AVName@support@btl@@`. The result is the
// address of the first vtable slot in the primary vtable, or nullptr when a record is missing.
uint8_t* find_vtable(const char* type_name);
