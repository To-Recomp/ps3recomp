// NID: 32-bit identifier of an exported/imported function or variable.
#pragma once
#include <array>
#include <cstddef>
#include <string_view>

#include "ps3rt/types.hpp"

namespace ps3rt {

// SHA-1 of a byte string (used for NIDs only).
std::array<u8, 20> sha1(const void* data, std::size_t size);

// NID = first 4 bytes of SHA-1(name + 16-byte suffix 67 59 65 99 04 25 04 90 56 64 27 49 94 89 74 1A), read little endian.
u32 nid_of(std::string_view name);

}  // namespace ps3rt
