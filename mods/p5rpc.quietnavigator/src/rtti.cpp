#include "rtti.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <vector>

#include "core/image.h"

namespace {

// Offsets in the x64 MSVC RTTI records: TypeDescriptor and CompleteObjectLocator.
constexpr int type_descriptor_name_offset = 0x10;         // after vtable and reserved pointers
constexpr int locator_type_descriptor_offset = 12;        // after signature and two offsets
constexpr int locator_self_offset = 0x14;                 // after the class hierarchy RVA
constexpr size_t locator_pattern_size = 16;               // up to the TypeDescriptor RVA
constexpr uint8_t locator_signature = 1;                  // x64: image-relative RVAs

// A memory range of a PE section in the loaded game image.
struct Section {
    uint8_t *start;
    size_t length;
};


// `findDataSections` lists the readable, non-executable sections of the image loaded at `base`,
// where MSVC stores the RTTI records and vtables.
std::vector<Section> findDataSections(uint8_t *base) {
    // The DOS header at the start of the image holds the offset of the PE headers in
    // `e_lfanew`.
    auto *DosHeader = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
    auto *NtHeaders = reinterpret_cast<IMAGE_NT_HEADERS64 *>(&base[DosHeader->e_lfanew]);
    IMAGE_SECTION_HEADER *Headers = IMAGE_FIRST_SECTION(NtHeaders);

    std::vector<Section> Sections;
    for (int index = 0; index < NtHeaders->FileHeader.NumberOfSections; index++) {
        const IMAGE_SECTION_HEADER &Header = Headers[index];
        bool is_readable = (Header.Characteristics & IMAGE_SCN_MEM_READ) != 0;
        bool is_executable = (Header.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
        if (is_readable && !is_executable && Header.Misc.VirtualSize > 0) {
            Sections.push_back({
                .start = base + Header.VirtualAddress,
                .length = Header.Misc.VirtualSize,
            });
        }
    }
    return Sections;
}


// `findInSections` returns the address of the first match of `bytes` in `sections`, or
// nullptr when there is none.
uint8_t *findInSections(const std::vector<Section> &sections, const void *bytes, size_t size) {
    const auto *pattern = static_cast<const uint8_t *>(bytes);
    std::boyer_moore_horspool_searcher searcher(pattern, pattern + size);
    for (const Section &Scanned : sections) {
        uint8_t *section_end = Scanned.start + Scanned.length;
        uint8_t *found = std::search(Scanned.start, section_end, searcher);
        if (found != section_end) {
            return found;
        }
    }
    return nullptr;
}


// `toRva` returns the RVA of `address`: its offset from `base`, the start of the game image.
int32_t toRva(const uint8_t *address, const uint8_t *base) {
    int32_t rva = static_cast<int32_t>(address - base);
    return rva;
}

}        // --------------------- END namespace ---------------------


// `rtti::findVtable` follows the RTTI records in the data sections (the game code is protected):
// type name, TypeDescriptor, CompleteObjectLocator, then the vtable right after a locator pointer.
uint8_t *rtti::findVtable(const char *type_name) {
    uint8_t *base = core::gameImage().base;
    std::vector<Section> Sections = findDataSections(base);

    // Find the name with its terminating zero; a longer name with the same start would
    // otherwise match.
    uint8_t *name = findInSections(Sections, type_name, std::strlen(type_name) + 1);
    if (name == nullptr) {
        return nullptr;
    }

    // MSVC RTTI records on x64 refer to each other by RVA, the offset from the image base.
    int32_t name_rva = toRva(name, base);
    int32_t type_descriptor_rva = name_rva - type_descriptor_name_offset;

    // Both offsets are zero in the pattern; only the locator for the primary vtable of the
    // complete object matches. The self RVA check rejects a chance match of the 16 bytes.
    uint8_t locator_pattern[locator_pattern_size] = {locator_signature};
    std::memcpy(&locator_pattern[locator_type_descriptor_offset], &type_descriptor_rva,
                sizeof type_descriptor_rva);
    uint8_t *locator = findInSections(Sections, locator_pattern, sizeof locator_pattern);
    if (locator == nullptr) {
        return nullptr;
    }
    int32_t locator_rva = toRva(locator, base);
    if (core::readI32(&locator[locator_self_offset]) != locator_rva) {
        return nullptr;
    }

    // The slot before the vtable holds the locator's absolute address, valid because P5R.exe has
    // no relocations and always loads at its ImageBase (0x140000000).
    uint64_t locator_pointer = reinterpret_cast<uint64_t>(locator);
    uint8_t *reference = findInSections(Sections, &locator_pointer, sizeof locator_pointer);
    if (reference == nullptr) {
        return nullptr;
    }
    return &reference[sizeof locator_pointer];
}
