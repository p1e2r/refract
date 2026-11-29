// Shared prelude for every Refract shader. Shaders are written once and built two ways:
//  - Vulkan: "#version 450" + "#define RF_VULKAN 1", compiled to SPIR-V at build time (glslang)
//  - OpenGL 4.1 fallback: "#version 410 core", compiled by the driver at runtime
// Resource model (both backends): uniform block "Pass" = binding 0, block "Draw" = binding 1,
// texture slot N = binding 2+N (GL: sampler uniform set to texture unit N by name).
#ifdef RF_VULKAN
#define UBO(b) layout(std140, set = 0, binding = b)
#define TEX(s) layout(set = 0, binding = 2 + s)
#define VERTEX_ID gl_VertexIndex
// Vulkan clip space: y points down, depth 0..1. Convert from the GL conventions used by Mat4.
#define FIX_CLIP() gl_Position.y = -gl_Position.y; gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5
// Render targets are stored top row first in Vulkan, bottom row first in GL.
#define RT_UV(v) vec2((v).x, 1.0 - (v).y)
#else
#define UBO(b) layout(std140)
#define TEX(s)
#define VERTEX_ID gl_VertexID
#define FIX_CLIP()
#define RT_UV(v) (v)
#endif
