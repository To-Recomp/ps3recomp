#include "gl_api.hpp"

namespace ps3rt::rsx::gl {

bool Api::load(void* (*get_proc)(const char*, void*), void* user, const char** missing) {
#define PS3RT_GL_LOAD(ret, name, args)                                       \
  name = reinterpret_cast<decltype(name)>(get_proc(#name, user));            \
  if (!name) {                                                               \
    if (missing) *missing = #name;                                           \
    return false;                                                            \
  }
  PS3RT_GL_FUNCTIONS(PS3RT_GL_LOAD)
#undef PS3RT_GL_LOAD
  return true;
}

}  // namespace ps3rt::rsx::gl
