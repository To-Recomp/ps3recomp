#include "rsx_backend.hpp"

namespace ps3rt::rsx {

bool expand_primitive(u32 prim, const std::vector<u32>* src, u32 count, bool restart, HostPrimitive& out) {
  using namespace gl;
  out = HostPrimitive();
  switch (prim) {
    case 1: out.gl_mode = GL_POINTS; break;
    case 2: out.gl_mode = GL_LINES; break;
    case 3: out.gl_mode = GL_LINE_LOOP; break;
    case 4: out.gl_mode = GL_LINE_STRIP; break;
    case 5: out.gl_mode = GL_TRIANGLES; break;
    case 6: out.gl_mode = GL_TRIANGLE_STRIP; break;
    case 7: case 10: out.gl_mode = GL_TRIANGLE_FAN; break;
    case 8: case 9: out.gl_mode = GL_TRIANGLES; break;
    default: return false;
  }
  if (prim != 8 && prim != 9) {
    if (src) {
      out.use_indices = true;
      out.indices = *src;
    }
    return true;
  }
  // quads (v0 v1 v2 v3) -> (v0 v1 v2) (v0 v2 v3); quad strip pair k = vertices 2k..2k+3 -> (2k 2k+1 2k+3) (2k 2k+3 2k+2)
  out.use_indices = true;
  auto at = [&](u32 i) { return src ? (*src)[i] : i; };
  const u32 n = src ? static_cast<u32>(src->size()) : count;
  u32 i = 0;
  while (i < n) {
    u32 e = i;
    if (restart && src)
      while (e < n && (*src)[e] != DrawBatch::kRestart) ++e;
    else
      e = n;
    if (prim == 8) {
      for (u32 q = i; q + 4 <= e; q += 4) {
        out.indices.insert(out.indices.end(), {at(q), at(q + 1), at(q + 2), at(q), at(q + 2), at(q + 3)});
      }
    } else {
      for (u32 q = i; q + 4 <= e; q += 2) {
        out.indices.insert(out.indices.end(), {at(q), at(q + 1), at(q + 3), at(q), at(q + 3), at(q + 2)});
      }
    }
    i = e + 1;
  }
  return true;
}

}  // namespace ps3rt::rsx
