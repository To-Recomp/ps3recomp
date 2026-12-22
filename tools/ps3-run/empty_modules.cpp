// ps3-run built without a translated program: an empty module table. `ps3-run` then prints what to do and exits.
#include "ps3rt/abi.hpp"

extern "C" {
const PS3ModuleDesc* const ps3gen_modules[] = {nullptr};
const size_t ps3gen_module_count = 0;
}
