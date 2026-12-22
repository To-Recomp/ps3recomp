// Minimal PNG encoder (8 bit RGBA, stored deflate blocks): screenshots and test dumps without a compression library.
#pragma once
#include <string>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt::rsx {

// Encodes `rgba` (width * height * 4 bytes, top row first) as a PNG file image.
std::vector<u8> encode_png(u32 width, u32 height, const u8* rgba);
bool write_png(const std::string& path, u32 width, u32 height, const u8* rgba, std::string& err);

}  // namespace ps3rt::rsx
