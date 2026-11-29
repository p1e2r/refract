#include "render/gl.h"
#include "core/log.h"
#include <SDL3/SDL.h>
#include <cstring>
#include <string>

#define RF_GL_DEF(type, name) type rf_##name = nullptr;
RF_GL_FUNCS(RF_GL_DEF)
#undef RF_GL_DEF

namespace rf {

static bool g_s3tc = false;

bool loadGL() {
    bool ok = true;
#define RF_GL_LOAD(type, name) rf_##name = (type)SDL_GL_GetProcAddress(#name); if (!rf_##name) { RF_LOG("GL: missing %s", #name); ok = false; }
    RF_GL_FUNCS(RF_GL_LOAD)
#undef RF_GL_LOAD
    g_s3tc = SDL_GL_ExtensionSupported("GL_EXT_texture_compression_s3tc");
    RF_LOG("GL: %s | %s | S3TC %s", (const char*)glGetString(GL_VERSION), (const char*)glGetString(GL_RENDERER),
           g_s3tc ? "yes" : "no");
    return ok;
}
bool glHasS3TC() { return g_s3tc; }

static unsigned compile(GLenum type, const char* src, const char* name) {
    unsigned s = glCreateShader(type);
    std::string full = std::string("#version 410 core\n") + src;
    const char* p = full.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    int ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[4096]; glGetShaderInfoLog(s, sizeof log, nullptr, log); RF_LOG("shader %s: %s", name, log); }
    return s;
}

unsigned compileProgram(const char* vs, const char* fs, const char* name) {
    unsigned p = glCreateProgram();
    unsigned v = compile(GL_VERTEX_SHADER, vs, name), f = compile(GL_FRAGMENT_SHADER, fs, name);
    glAttachShader(p, v); glAttachShader(p, f);
    glLinkProgram(p);
    int ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[4096]; glGetProgramInfoLog(p, sizeof log, nullptr, log); RF_LOG("link %s: %s", name, log); }
    glDeleteShader(v); glDeleteShader(f);
    return p;
}

} // namespace rf
