// Minimal OpenGL 4.3 core API: the types, the enums the RSX backend uses and the entry points, loaded through a caller supplied
// "get proc address" function (SDL_GL_GetProcAddress, eglGetProcAddress). No GL headers and no loader library are needed, which keeps
// the build identical on Linux, Windows and macOS.
#pragma once
#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#define PS3RT_GLAPI __stdcall
#else
#define PS3RT_GLAPI
#endif

namespace ps3rt::rsx::gl {

using GLenum = unsigned int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLint = int;
using GLuint = unsigned int;
using GLsizei = int;
using GLfloat = float;
using GLdouble = double;
using GLubyte = unsigned char;
using GLchar = char;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;
using GLuint64 = std::uint64_t;

// clang-format off
enum : GLenum {
  GL_FALSE = 0, GL_TRUE = 1, GL_NONE = 0, GL_ZERO = 0, GL_ONE = 1,
  GL_POINTS = 0x0000, GL_LINES = 0x0001, GL_LINE_LOOP = 0x0002, GL_LINE_STRIP = 0x0003, GL_TRIANGLES = 0x0004,
  GL_TRIANGLE_STRIP = 0x0005, GL_TRIANGLE_FAN = 0x0006,
  GL_NEVER = 0x0200, GL_LESS = 0x0201, GL_EQUAL = 0x0202, GL_LEQUAL = 0x0203, GL_GREATER = 0x0204, GL_NOTEQUAL = 0x0205,
  GL_GEQUAL = 0x0206, GL_ALWAYS = 0x0207,
  GL_SRC_COLOR = 0x0300, GL_ONE_MINUS_SRC_COLOR = 0x0301, GL_SRC_ALPHA = 0x0302, GL_ONE_MINUS_SRC_ALPHA = 0x0303,
  GL_DST_ALPHA = 0x0304, GL_ONE_MINUS_DST_ALPHA = 0x0305, GL_DST_COLOR = 0x0306, GL_ONE_MINUS_DST_COLOR = 0x0307,
  GL_SRC_ALPHA_SATURATE = 0x0308,
  GL_FRONT = 0x0404, GL_BACK = 0x0405, GL_FRONT_AND_BACK = 0x0408,
  GL_CW = 0x0900, GL_CCW = 0x0901,
  GL_CULL_FACE = 0x0B44, GL_DEPTH_TEST = 0x0B71, GL_STENCIL_TEST = 0x0B90, GL_BLEND = 0x0BE2, GL_DITHER = 0x0BD0,
  GL_COLOR_LOGIC_OP = 0x0BF2, GL_SCISSOR_TEST = 0x0C11, GL_LINE_SMOOTH = 0x0B20,
  GL_UNPACK_ROW_LENGTH = 0x0CF2, GL_UNPACK_ALIGNMENT = 0x0CF5, GL_PACK_ROW_LENGTH = 0x0D02, GL_PACK_ALIGNMENT = 0x0D05,
  GL_MAX_TEXTURE_SIZE = 0x0D33, GL_VIEWPORT = 0x0BA2,
  GL_BYTE = 0x1400, GL_UNSIGNED_BYTE = 0x1401, GL_SHORT = 0x1402, GL_UNSIGNED_SHORT = 0x1403, GL_INT = 0x1404,
  GL_UNSIGNED_INT = 0x1405, GL_FLOAT = 0x1406, GL_HALF_FLOAT = 0x140B,
  GL_CLEAR = 0x1500, GL_AND = 0x1501, GL_AND_REVERSE = 0x1502, GL_COPY = 0x1503, GL_AND_INVERTED = 0x1504, GL_NOOP = 0x1505,
  GL_XOR = 0x1506, GL_OR = 0x1507, GL_NOR = 0x1508, GL_EQUIV = 0x1509, GL_INVERT = 0x150A, GL_OR_REVERSE = 0x150B,
  GL_COPY_INVERTED = 0x150C, GL_OR_INVERTED = 0x150D, GL_NAND = 0x150E, GL_SET = 0x150F,
  GL_COLOR = 0x1800, GL_DEPTH = 0x1801, GL_STENCIL = 0x1802,
  GL_DEPTH_COMPONENT = 0x1902, GL_RED = 0x1903, GL_GREEN = 0x1904, GL_BLUE = 0x1905, GL_ALPHA = 0x1906, GL_RGB = 0x1907,
  GL_RGBA = 0x1908,
  GL_POINT = 0x1B00, GL_LINE = 0x1B01, GL_FILL = 0x1B02,
  GL_KEEP = 0x1E00, GL_REPLACE = 0x1E01, GL_INCR = 0x1E02, GL_DECR = 0x1E03,
  GL_VENDOR = 0x1F00, GL_RENDERER = 0x1F01, GL_VERSION = 0x1F02,
  GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_NEAREST_MIPMAP_NEAREST = 0x2700, GL_LINEAR_MIPMAP_NEAREST = 0x2701,
  GL_NEAREST_MIPMAP_LINEAR = 0x2702, GL_LINEAR_MIPMAP_LINEAR = 0x2703,
  GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER = 0x2801, GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803,
  GL_REPEAT = 0x2901, GL_POLYGON_OFFSET_POINT = 0x2A01, GL_POLYGON_OFFSET_LINE = 0x2A02,
  GL_CLAMP_TO_BORDER = 0x812D, GL_CLAMP_TO_EDGE = 0x812F,
  GL_TEXTURE_MIN_LOD = 0x813A, GL_TEXTURE_MAX_LOD = 0x813B, GL_TEXTURE_BASE_LEVEL = 0x813C, GL_TEXTURE_MAX_LEVEL = 0x813D,
  GL_POLYGON_OFFSET_FILL = 0x8037,
  GL_RGBA4 = 0x8056, GL_RGB5_A1 = 0x8057, GL_RGBA8 = 0x8058, GL_TEXTURE_3D = 0x806F, GL_TEXTURE_WRAP_R = 0x8072,
  GL_BGRA = 0x80E1,
  GL_DEPTH_COMPONENT16 = 0x81A5, GL_DEPTH_COMPONENT24 = 0x81A6, GL_DEPTH_COMPONENT32 = 0x81A7,
  GL_MIRRORED_REPEAT = 0x8370, GL_MIRROR_CLAMP_TO_EDGE = 0x8743,
  GL_UNSIGNED_INT_8_8_8_8_REV = 0x8367, GL_UNSIGNED_INT_24_8 = 0x84FA, GL_DEPTH_STENCIL = 0x84F9,
  GL_TEXTURE_CUBE_MAP = 0x8513, GL_TEXTURE_CUBE_MAP_POSITIVE_X = 0x8515,
  GL_TEXTURE0 = 0x84C0, GL_TEXTURE_MAX_ANISOTROPY = 0x84FE,
  GL_INCR_WRAP = 0x8507, GL_DECR_WRAP = 0x8508,
  GL_RGBA32F = 0x8814, GL_RGBA16F = 0x881A, GL_R32F = 0x822E, GL_R16F = 0x822D, GL_RG32F = 0x8230, GL_RG16F = 0x822F,
  GL_R8 = 0x8229, GL_RG8 = 0x822B, GL_DEPTH24_STENCIL8 = 0x88F0, GL_DEPTH_STENCIL_TEXTURE_MODE = 0x90EA,
  GL_FUNC_ADD = 0x8006, GL_MIN = 0x8007, GL_MAX = 0x8008, GL_FUNC_SUBTRACT = 0x800A, GL_FUNC_REVERSE_SUBTRACT = 0x800B,
  GL_CONSTANT_COLOR = 0x8001, GL_ONE_MINUS_CONSTANT_COLOR = 0x8002, GL_CONSTANT_ALPHA = 0x8003,
  GL_ONE_MINUS_CONSTANT_ALPHA = 0x8004,
  GL_TEXTURE_SWIZZLE_R = 0x8E42, GL_TEXTURE_SWIZZLE_G = 0x8E43, GL_TEXTURE_SWIZZLE_B = 0x8E44, GL_TEXTURE_SWIZZLE_A = 0x8E45,
  GL_TEXTURE_BORDER_COLOR = 0x1004, GL_TEXTURE_LOD_BIAS = 0x8501,
  GL_TEXTURE_COMPARE_MODE = 0x884C, GL_TEXTURE_COMPARE_FUNC = 0x884D, GL_COMPARE_REF_TO_TEXTURE = 0x884E,
  GL_ARRAY_BUFFER = 0x8892, GL_ELEMENT_ARRAY_BUFFER = 0x8893, GL_UNIFORM_BUFFER = 0x8A11,
  GL_STREAM_DRAW = 0x88E0, GL_DYNAMIC_DRAW = 0x88E8, GL_STATIC_DRAW = 0x88E4,
  GL_FRAGMENT_SHADER = 0x8B30, GL_VERTEX_SHADER = 0x8B31, GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82,
  GL_INFO_LOG_LENGTH = 0x8B84,
  GL_FRAMEBUFFER = 0x8D40, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9, GL_FRAMEBUFFER_COMPLETE = 0x8CD5,
  GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_DEPTH_ATTACHMENT = 0x8D00, GL_STENCIL_ATTACHMENT = 0x8D20,
  GL_DEPTH_STENCIL_ATTACHMENT = 0x821A,
  GL_COLOR_BUFFER_BIT = 0x4000, GL_DEPTH_BUFFER_BIT = 0x0100, GL_STENCIL_BUFFER_BIT = 0x0400,
  GL_DEPTH_CLAMP = 0x864F, GL_PRIMITIVE_RESTART = 0x8F9D, GL_PRIMITIVE_RESTART_FIXED_INDEX = 0x8D69,
  GL_FRAMEBUFFER_SRGB = 0x8DB9, GL_SRGB8_ALPHA8 = 0x8C43,
  GL_SAMPLES_PASSED = 0x8914, GL_ANY_SAMPLES_PASSED = 0x8C2F, GL_QUERY_RESULT = 0x8866,
  GL_CLIP_DISTANCE0 = 0x3000,
  GL_PROGRAM_POINT_SIZE = 0x8642, GL_POINT_SPRITE_COORD_ORIGIN = 0x8CA0, GL_LOWER_LEFT = 0x8CA1,
  GL_MAX_COLOR_ATTACHMENTS = 0x8CDF, GL_MAX_DRAW_BUFFERS = 0x8824,
  GL_DEBUG_OUTPUT = 0x92E0, GL_DEBUG_OUTPUT_SYNCHRONOUS = 0x8242, GL_DEBUG_SEVERITY_HIGH = 0x9146,
  GL_DEBUG_TYPE_ERROR = 0x824C,
  GL_MAJOR_VERSION = 0x821B, GL_MINOR_VERSION = 0x821C, GL_NUM_EXTENSIONS = 0x821D, GL_EXTENSIONS = 0x1F03,
  GL_READ_ONLY = 0x88B8, GL_TEXTURE_2D = 0x0DE1, GL_TEXTURE_1D = 0x0DE0, GL_NO_ERROR = 0,
  GL_RGB565 = 0x8D62, GL_UNSIGNED_SHORT_5_6_5 = 0x8363, GL_RG = 0x8227, GL_RED_INTEGER = 0x8D94,
  GL_MAX_TEXTURE_MAX_ANISOTROPY = 0x84FF, GL_UNSIGNED_INT_8_8_8_8 = 0x8035,
  GL_CLIP_ORIGIN = 0x935C, GL_UPPER_LEFT = 0x8CA2, GL_ZERO_TO_ONE = 0x935F, GL_NEGATIVE_ONE_TO_ONE = 0x935E,
  GL_FLOAT_32_UNSIGNED_INT_24_8_REV = 0x8DAD, GL_DEPTH_COMPONENT32F = 0x8CAC, GL_DEPTH32F_STENCIL8 = 0x8CAD,
};
// clang-format on

using GLDEBUGPROC = void(PS3RT_GLAPI*)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar*, const void*);

// X-macro of the entry points: GLFN(return type, name, parameter list).
#define PS3RT_GL_FUNCTIONS(GLFN)                                                                                               \
  GLFN(const GLubyte*, glGetString, (GLenum))                                                                                  \
  GLFN(void, glGetIntegerv, (GLenum, GLint*))                                                                                  \
  GLFN(GLenum, glGetError, ())                                                                                                 \
  GLFN(void, glEnable, (GLenum))                                                                                               \
  GLFN(void, glDisable, (GLenum))                                                                                              \
  GLFN(void, glViewport, (GLint, GLint, GLsizei, GLsizei))                                                                     \
  GLFN(void, glScissor, (GLint, GLint, GLsizei, GLsizei))                                                                      \
  GLFN(void, glClear, (GLbitfield))                                                                                            \
  GLFN(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))                                                               \
  GLFN(void, glClearDepth, (GLdouble))                                                                                         \
  GLFN(void, glClearStencil, (GLint))                                                                                          \
  GLFN(void, glColorMask, (GLboolean, GLboolean, GLboolean, GLboolean))                                                        \
  GLFN(void, glColorMaski, (GLuint, GLboolean, GLboolean, GLboolean, GLboolean))                                               \
  GLFN(void, glDepthMask, (GLboolean))                                                                                         \
  GLFN(void, glDepthFunc, (GLenum))                                                                                            \
  GLFN(void, glDepthRange, (GLdouble, GLdouble))                                                                               \
  GLFN(void, glStencilMaskSeparate, (GLenum, GLuint))                                                                          \
  GLFN(void, glStencilFuncSeparate, (GLenum, GLenum, GLint, GLuint))                                                           \
  GLFN(void, glStencilOpSeparate, (GLenum, GLenum, GLenum, GLenum))                                                            \
  GLFN(void, glBlendEquationSeparatei, (GLuint, GLenum, GLenum))                                                               \
  GLFN(void, glBlendFuncSeparatei, (GLuint, GLenum, GLenum, GLenum, GLenum))                                                   \
  GLFN(void, glBlendColor, (GLfloat, GLfloat, GLfloat, GLfloat))                                                               \
  GLFN(void, glEnablei, (GLenum, GLuint))                                                                                      \
  GLFN(void, glDisablei, (GLenum, GLuint))                                                                                     \
  GLFN(void, glLogicOp, (GLenum))                                                                                              \
  GLFN(void, glCullFace, (GLenum))                                                                                             \
  GLFN(void, glFrontFace, (GLenum))                                                                                            \
  GLFN(void, glPolygonOffset, (GLfloat, GLfloat))                                                                              \
  GLFN(void, glPolygonMode, (GLenum, GLenum))                                                                                  \
  GLFN(void, glLineWidth, (GLfloat))                                                                                           \
  GLFN(void, glPixelStorei, (GLenum, GLint))                                                                                   \
  GLFN(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*))                                            \
  GLFN(void, glFinish, ())                                                                                                     \
  GLFN(void, glFlush, ())                                                                                                      \
  GLFN(void, glGenTextures, (GLsizei, GLuint*))                                                                                \
  GLFN(void, glDeleteTextures, (GLsizei, const GLuint*))                                                                       \
  GLFN(void, glBindTexture, (GLenum, GLuint))                                                                                  \
  GLFN(void, glActiveTexture, (GLenum))                                                                                        \
  GLFN(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))                       \
  GLFN(void, glTexImage3D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))              \
  GLFN(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*))                    \
  GLFN(void, glTexImage1D, (GLenum, GLint, GLint, GLsizei, GLint, GLenum, GLenum, const void*))                                \
  GLFN(void, glTexParameteri, (GLenum, GLenum, GLint))                                                                         \
  GLFN(void, glTexParameterf, (GLenum, GLenum, GLfloat))                                                                       \
  GLFN(void, glTexParameterfv, (GLenum, GLenum, const GLfloat*))                                                               \
  GLFN(void, glGetTexImage, (GLenum, GLint, GLenum, GLenum, void*))                                                            \
  GLFN(void, glCopyImageSubData, (GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint,      \
                                  GLsizei, GLsizei, GLsizei))                                                                  \
  GLFN(void, glGenFramebuffers, (GLsizei, GLuint*))                                                                            \
  GLFN(void, glDeleteFramebuffers, (GLsizei, const GLuint*))                                                                   \
  GLFN(void, glBindFramebuffer, (GLenum, GLuint))                                                                              \
  GLFN(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))                                                  \
  GLFN(GLenum, glCheckFramebufferStatus, (GLenum))                                                                             \
  GLFN(void, glDrawBuffers, (GLsizei, const GLenum*))                                                                          \
  GLFN(void, glReadBuffer, (GLenum))                                                                                           \
  GLFN(void, glBlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))                  \
  GLFN(void, glClearBufferfv, (GLenum, GLint, const GLfloat*))                                                                 \
  GLFN(void, glClearBufferfi, (GLenum, GLint, GLfloat, GLint))                                                                 \
  GLFN(GLuint, glCreateShader, (GLenum))                                                                                       \
  GLFN(void, glShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*))                                            \
  GLFN(void, glCompileShader, (GLuint))                                                                                        \
  GLFN(void, glGetShaderiv, (GLuint, GLenum, GLint*))                                                                          \
  GLFN(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))                                                         \
  GLFN(GLuint, glCreateProgram, ())                                                                                            \
  GLFN(void, glAttachShader, (GLuint, GLuint))                                                                                 \
  GLFN(void, glLinkProgram, (GLuint))                                                                                          \
  GLFN(void, glGetProgramiv, (GLuint, GLenum, GLint*))                                                                         \
  GLFN(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))                                                        \
  GLFN(void, glUseProgram, (GLuint))                                                                                           \
  GLFN(void, glDeleteShader, (GLuint))                                                                                         \
  GLFN(void, glDeleteProgram, (GLuint))                                                                                        \
  GLFN(GLint, glGetUniformLocation, (GLuint, const GLchar*))                                                                   \
  GLFN(void, glUniform1i, (GLint, GLint))                                                                                      \
  GLFN(void, glGenBuffers, (GLsizei, GLuint*))                                                                                 \
  GLFN(void, glDeleteBuffers, (GLsizei, const GLuint*))                                                                        \
  GLFN(void, glBindBuffer, (GLenum, GLuint))                                                                                   \
  GLFN(void, glBufferData, (GLenum, GLsizeiptr, const void*, GLenum))                                                          \
  GLFN(void, glBufferSubData, (GLenum, GLintptr, GLsizeiptr, const void*))                                                     \
  GLFN(void, glBindBufferBase, (GLenum, GLuint, GLuint))                                                                       \
  GLFN(void, glGenVertexArrays, (GLsizei, GLuint*))                                                                            \
  GLFN(void, glDeleteVertexArrays, (GLsizei, const GLuint*))                                                                   \
  GLFN(void, glBindVertexArray, (GLuint))                                                                                      \
  GLFN(void, glEnableVertexAttribArray, (GLuint))                                                                              \
  GLFN(void, glDisableVertexAttribArray, (GLuint))                                                                             \
  GLFN(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))                                  \
  GLFN(void, glVertexAttrib4fv, (GLuint, const GLfloat*))                                                                      \
  GLFN(void, glDrawArrays, (GLenum, GLint, GLsizei))                                                                           \
  GLFN(void, glDrawElements, (GLenum, GLsizei, GLenum, const void*))                                                           \
  GLFN(void, glPrimitiveRestartIndex, (GLuint))                                                                                \
  GLFN(void, glGenQueries, (GLsizei, GLuint*))                                                                                 \
  GLFN(void, glDeleteQueries, (GLsizei, const GLuint*))                                                                        \
  GLFN(void, glBeginQuery, (GLenum, GLuint))                                                                                   \
  GLFN(void, glEndQuery, (GLenum))                                                                                             \
  GLFN(void, glGetQueryObjectuiv, (GLuint, GLenum, GLuint*))                                                                   \
  GLFN(void, glGenSamplers, (GLsizei, GLuint*))                                                                                \
  GLFN(void, glDeleteSamplers, (GLsizei, const GLuint*))                                                                       \
  GLFN(void, glBindSampler, (GLuint, GLuint))                                                                                  \
  GLFN(void, glSamplerParameteri, (GLuint, GLenum, GLint))                                                                     \
  GLFN(void, glSamplerParameterf, (GLuint, GLenum, GLfloat))                                                                   \
  GLFN(void, glSamplerParameterfv, (GLuint, GLenum, const GLfloat*))                                                           \
  GLFN(void, glDebugMessageCallback, (GLDEBUGPROC, const void*))

struct Api {
#define PS3RT_GL_DECLARE(ret, name, args) ret(PS3RT_GLAPI* name) args = nullptr;
  PS3RT_GL_FUNCTIONS(PS3RT_GL_DECLARE)
#undef PS3RT_GL_DECLARE
  // Loads every entry point; on failure returns false and `missing` names the first absent one.
  bool load(void* (*get_proc)(const char*, void*), void* user, const char** missing);
};

}  // namespace ps3rt::rsx::gl
