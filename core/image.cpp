#include "image.h"

#include <windows.h>

#include <algorithm>
#include <functional>
#include <vector>

namespace core {

namespace {

// The searched image stays empty until `game_image` or `set_game_image` fills it.
Image image = {
    .base = nullptr,
    .size = 0,
};


// A parsed signature: one entry per pattern byte in both vectors. A wildcard byte has
// `is_fixed` false, and its entry in `bytes` is 0 and never compared.
struct Pattern {
    std::vector<uint8_t> bytes;
    std::vector<bool> is_fixed;
};


// `parse_pattern` turns a signature such as "48 8B ?? 05" into bytes and a fixed-byte mask.
// Each byte is two hex digits or "??", and spaces between them are skipped.
Pattern parse_pattern(const char* text)
{
    Pattern pattern;
    for (const char* cursor = text; *cursor != '\0';) {
        if (*cursor == ' ') {
            cursor++;
            continue;
        }

        bool is_wildcard = cursor[0] == '?';
        uint8_t value = is_wildcard ? 0 : static_cast<uint8_t>(strtoul(cursor, nullptr, 16));
        pattern.bytes.push_back(value);
        pattern.is_fixed.push_back(!is_wildcard);
        cursor += 2;        // two characters per byte, both for hex digits and for "??"
    }
    return pattern;
}


// A range of pattern bytes, given by the index of its first byte and its byte count.
struct Run {
    size_t start;
    size_t length;
};


// `find_longest_fixed_run` returns the longest range of pattern bytes without a wildcard.
// When two ranges have the same length, it keeps the first one.
Run find_longest_fixed_run(const Pattern& pattern)
{
    Run longest = {
        .start = 0,
        .length = 0,
    };
    size_t pattern_length = pattern.bytes.size();

    // Each pass measures the fixed bytes from `start` and then skips the wildcard that ends them.
    for (size_t start = 0; start < pattern_length;) {
        size_t end = start;
        while (end < pattern_length && pattern.is_fixed[end]) {
            end++;
        }
        if (end - start > longest.length) {
            longest.start = start;
            longest.length = end - start;
        }
        start = end + 1;
    }
    return longest;
}


// `matches_at` checks that each fixed pattern byte equals the byte at the same offset from
// `candidate`. The caller makes sure that the whole pattern length lies inside the image.
bool matches_at(const Pattern& pattern, const uint8_t* candidate)
{
    for (size_t index = 0; index < pattern.bytes.size(); index++) {
        if (pattern.is_fixed[index] && candidate[index] != pattern.bytes[index]) {
            return false;
        }
    }
    return true;
}

}


// `game_image` returns the searched image. On first use, it reads the image of the main module
// (P5R.exe) unless `set_game_image` has already set one.
const Image& game_image()
{
    if (image.base == nullptr) {
        set_game_image(reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)));
    }
    return image;
}


// `set_game_image` reads the mapped image size from the PE headers of the module at `base`.
// The DOS header field `e_lfanew` holds the offset from `base` to the NT headers.
void set_game_image(uint8_t* base)
{
    auto* dos_header = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt_headers = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos_header->e_lfanew);
    image.base = base;
    image.size = nt_headers->OptionalHeader.SizeOfImage;
}


// `find_pattern` returns the first match of the signature `text` in the game image, or null.
// P5R.exe maps to about 400 MB. A Boyer-Moore-Horspool search finds the longest fixed-byte run
// quickly, and the rest of the pattern is compared only where that run matches.
uint8_t* find_pattern(const char* text)
{
    // The search covers the whole image, not only .text: some game code sits in the Denuvo
    // sections.
    const Image& searched = game_image();
    Pattern pattern = parse_pattern(text);
    Run run = find_longest_fixed_run(pattern);
    size_t bytes_after_run = pattern.bytes.size() - run.start - run.length;

    // The run search starts `run.start` bytes into the image and stops `bytes_after_run` bytes
    // before its end; otherwise, a run match near either end would put part of the pattern
    // outside the image.
    const uint8_t* run_bytes = &pattern.bytes[run.start];
    std::boyer_moore_horspool_searcher searcher(run_bytes, run_bytes + run.length);
    const uint8_t* cursor = searched.base + run.start;
    const uint8_t* search_end = searched.base + searched.size - bytes_after_run;

    // When the bytes around a run match differ from the pattern, the search resumes one byte
    // after that match.
    while (cursor < search_end) {
        cursor = std::search(cursor, search_end, searcher);
        if (cursor == search_end) {
            return nullptr;
        }

        const uint8_t* candidate = cursor - run.start;
        if (matches_at(pattern, candidate)) {
            return const_cast<uint8_t*>(candidate);
        }
        cursor++;
    }
    return nullptr;
}

}
