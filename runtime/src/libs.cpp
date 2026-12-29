#include "libs.hpp"

namespace ps3rt {

void register_libs(Runtime& r) {
  register_lib_sysprx(r);
  register_lib_sysutil(r);
  register_lib_game(r);
  register_lib_gcm(r);
  register_lib_io(r);
  register_lib_np(r);
  register_lib_misc(r);
  register_lib_atrac(r);
  register_lib_sync(r);
}

}  // namespace ps3rt
