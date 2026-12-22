// NIDs: 32-bit identifiers of exported/imported functions and variables.
// NID = first 4 bytes of SHA-1(name || suffix) read LITTLE endian, suffix = 67 59 65 99 04 25 04 90 56 64 27 49 94 89 74 1A.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps3rec
{
uint32_t nid_of(const std::string& name);

class NidDb
{
public:
    // Load `config/nids.txt` style file: one SDK function/variable name per line, '#' comments.
    bool load(const std::string& path);
    // Looks for the file next to the sources (compile-time path) or in $PS3REC_CONFIG_DIR.
    bool load_default();
    void add(const std::string& name);
    // Empty when unknown.
    const std::string& name(uint32_t nid) const;
    size_t size() const { return names_.size(); }

private:
    std::unordered_map<uint32_t, std::string> names_;
};
} // namespace ps3rec
