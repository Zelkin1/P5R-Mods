#include "rtti.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <vector>

#include "core/image.h"

namespace {

// Offsets in the x64 MSVC RTTI records. A TypeDescriptor starts with its vtable pointer and a
// reserved pointer, then holds the name. A CompleteObjectLocator starts with a signature (1 on
// x64), the vtable offset in the object, and the constructor displacement offset, followed by
// the TypeDescriptor RVA, the class hierarchy RVA, and the locator's own RVA.
const int TYPE_DESCRIPTOR_NAME_OFFSET = 0x10;
const int LOCATOR_TYPE_DESCRIPTOR_OFFSET = 12;
const int LOCATOR_SELF_OFFSET = 0x14;
const size_t LOCATOR_PATTERN_SIZE = 16;    // signature, two offsets, and TypeDescriptor RVA
const uint8_t LOCATOR_SIGNATURE = 1;       // x64 locators hold image-relative RVAs

// A memory range of a PE section in the loaded game image.
struct Section {
    uint8_t* start;
    size_t length;
};


// `find_nt_headers` returns the PE headers of the image loaded at `base`. The DOS header at the
// start of the image holds their offset in `e_lfanew`.
IMAGE_NT_HEADERS64* find_nt_headers(uint8_t* base)
{
    auto* dos_header = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    return reinterpret_cast<IMAGE_NT_HEADERS64*>(&base[dos_header->e_lfanew]);
}


// `to_rva` converts an address in the game image to its RVA, the offset from the image base.
// MSVC RTTI records on x64 refer to each other by RVA.
int32_t to_rva(const uint8_t* address)
{
    return static_cast<int32_t>(address - core::game_image().base);
}


// `find_data_sections` lists the readable, non-executable sections of the game image, where
// MSVC stores the RTTI records and vtables.
std::vector<Section> find_data_sections()
{
    uint8_t* base = core::game_image().base;
    IMAGE_NT_HEADERS64* nt_headers = find_nt_headers(base);
    IMAGE_SECTION_HEADER* headers = IMAGE_FIRST_SECTION(nt_headers);

    std::vector<Section> sections;
    for (int index = 0; index < nt_headers->FileHeader.NumberOfSections; index++) {
        const IMAGE_SECTION_HEADER& header = headers[index];
        bool is_readable = (header.Characteristics & IMAGE_SCN_MEM_READ) != 0;
        bool is_executable = (header.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
        if (is_readable && !is_executable && header.Misc.VirtualSize > 0) {
            sections.push_back({
                .start = base + header.VirtualAddress,
                .length = header.Misc.VirtualSize,
            });
        }
    }
    return sections;
}


// `find_in_sections` returns the address of the first match of `bytes` in `sections`, or
// nullptr when there is none.
uint8_t* find_in_sections(const std::vector<Section>& sections, const void* bytes, size_t size)
{
    const auto* pattern = static_cast<const uint8_t*>(bytes);
    std::boyer_moore_horspool_searcher searcher(pattern, pattern + size);
    for (const Section& section : sections) {
        uint8_t* section_end = section.start + section.length;
        uint8_t* found = std::search(section.start, section_end, searcher);
        if (found != section_end) {
            return found;
        }
    }
    return nullptr;
}

}


// `find_vtable` follows the RTTI records in the data sections; the protected game code cannot
// be searched. The name leads to its TypeDescriptor, then to the CompleteObjectLocator that
// holds the TypeDescriptor RVA, and then to the vtable stored right after a locator pointer.
uint8_t* find_vtable(const char* type_name)
{
    std::vector<Section> sections = find_data_sections();
    uint8_t* base = core::game_image().base;

    // Find the name with its terminating zero; a longer name with the same start would
    // otherwise match.
    uint8_t* name = find_in_sections(sections, type_name, strlen(type_name) + 1);
    if (name == nullptr) {
        return nullptr;
    }
    int32_t type_descriptor_rva = to_rva(name) - TYPE_DESCRIPTOR_NAME_OFFSET;

    // Both offsets are zero in the pattern; only the locator for the primary vtable of the
    // complete object matches. The self RVA check rejects a chance match of the 16 bytes.
    uint8_t locator_pattern[LOCATOR_PATTERN_SIZE] = {LOCATOR_SIGNATURE};
    memcpy(&locator_pattern[LOCATOR_TYPE_DESCRIPTOR_OFFSET], &type_descriptor_rva,
           sizeof type_descriptor_rva);
    uint8_t* locator = find_in_sections(sections, locator_pattern, sizeof locator_pattern);
    if (locator == nullptr) {
        return nullptr;
    }
    if (core::read_i32(&locator[LOCATOR_SELF_OFFSET]) != to_rva(locator)) {
        return nullptr;
    }

    // The slot before the vtable holds the locator's absolute address, based on the header's
    // ImageBase. P5R.exe has no base relocations and always loads at 0x140000000; if the
    // loader relocated a module, it would also update ImageBase in the loaded header.
    IMAGE_NT_HEADERS64* nt_headers = find_nt_headers(base);
    uint64_t locator_pointer = nt_headers->OptionalHeader.ImageBase + to_rva(locator);
    uint8_t* reference = find_in_sections(sections, &locator_pointer, sizeof locator_pointer);
    if (reference == nullptr) {
        return nullptr;
    }
    return &reference[sizeof locator_pointer];
}
