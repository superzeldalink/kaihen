// SPDX-License-Identifier: GPL-2.0-only
#include "codefs_sysres.hpp"

#include <cassert>
#include <cstring>

using namespace LayeredFs;

namespace {

uint32_t parse(const char* text) {
    return parseSystemResourceSetting(reinterpret_cast<const uint8_t*>(text),
                                      std::strlen(text));
}

} // namespace

int main() {
    // An even figure of megabytes from 2 to 510, with or without a line end.
    assert(parse("24") == 24u << 20);
    assert(parse("24\n") == 24u << 20);
    assert(parse("64\r\n") == 64u << 20);
    assert(parse("2") == 2u << 20);
    assert(parse("510") == 510u << 20);
    assert(parse("024") == 24u << 20);
    // Anything else leaves the game's own size.
    assert(parse("") == 0);
    assert(parse("0") == 0);
    assert(parse("23") == 0);
    assert(parse("512") == 0);
    assert(parse("1000") == 0);
    assert(parse("24 MB") == 0);
    assert(parse("-24") == 0);
    assert(parse("\n24") == 0);
    assert(parse("2400000") == 0);
    assert(parse("24       ") == 0);  // longer than the setting's capacity
    assert(parseSystemResourceSetting(nullptr, 2) == 0);

    // A read of the whole header: only the word at 0x14 changes.
    uint8_t header[0x80];
    for (size_t index = 0; index < sizeof(header); index++)
        header[index] = static_cast<uint8_t>(index);
    uint8_t expected[sizeof(header)];
    std::memcpy(expected, header, sizeof(header));
    const uint32_t size = 24u << 20;
    std::memcpy(expected + 0x14, &size, 4);
    uint8_t whole[sizeof(header)];
    std::memcpy(whole, header, sizeof(header));
    overlaySystemResourceSize(whole, 0, sizeof(whole), size);
    assert(std::memcmp(whole, expected, sizeof(whole)) == 0);

    // Reads that cover part of the word, or none of it, at any offset.
    for (uint64_t offset = 0; offset < 0x20; offset++) {
        for (uint64_t count = 0; offset + count <= sizeof(header); count++) {
            uint8_t part[sizeof(header)];
            std::memcpy(part, header + offset, count);
            overlaySystemResourceSize(part, offset, count, size);
            assert(std::memcmp(part, expected + offset, count) == 0);
        }
    }
    overlaySystemResourceSize(nullptr, 0, 4, size);
}
