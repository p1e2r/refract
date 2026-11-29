#pragma once
// Shaders embedded at build time (see cmake/EmbedShaders.cmake): SPIR-V for Vulkan + GLSL text for GL.
#include <cstddef>
namespace rf::rhi {
struct EmbeddedShader {
    const char* name;            // file name, e.g. "world.frag"
    const unsigned char* spv;    // SPIR-V (4-byte aligned)
    size_t spvSize;
    const char* glsl;            // expanded source without #version (GL backend prepends "#version 410 core")
};
const EmbeddedShader* findShader(const char* name);
}
