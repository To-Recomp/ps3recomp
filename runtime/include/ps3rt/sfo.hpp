// PARAM.SFO reader/writer (plain public file format).
#pragma once
#include <map>
#include <string>
#include <vector>

#include "ps3rt/types.hpp"

namespace ps3rt {

class Sfo {
 public:
  struct Entry {
    bool is_string = true;
    std::string str;
    u32 num = 0;
    u32 max_len = 0;  // size of the data field in bytes (string entries)
  };
  // Parses the file image; false when it is not a valid SFO.
  bool parse(const std::vector<u8>& data);
  std::vector<u8> serialize() const;
  bool has(const std::string& key) const { return entries_.count(key) != 0; }
  std::string get_string(const std::string& key, const std::string& def = "") const;
  u32 get_int(const std::string& key, u32 def = 0) const;
  void set_string(const std::string& key, const std::string& v, u32 max_len = 0);
  void set_int(const std::string& key, u32 v);
  const std::map<std::string, Entry>& entries() const { return entries_; }

 private:
  std::map<std::string, Entry> entries_;
};

}  // namespace ps3rt
