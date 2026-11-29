#pragma once
// Minimal OpenGL 4.1 core loader through SDL. Only the entry points Refract uses.
#include <SDL3/SDL_opengl.h>

#define RF_GL_FUNCS(X) \
    X(PFNGLGENBUFFERSPROC, glGenBuffers) X(PFNGLBINDBUFFERPROC, glBindBuffer) \
    X(PFNGLBUFFERDATAPROC, glBufferData) X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
    X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers) \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) \
    X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays) \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
    X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \
    X(PFNGLCREATESHADERPROC, glCreateShader) X(PFNGLSHADERSOURCEPROC, glShaderSource) \
    X(PFNGLCOMPILESHADERPROC, glCompileShader) X(PFNGLGETSHADERIVPROC, glGetShaderiv) \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) X(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
    X(PFNGLATTACHSHADERPROC, glAttachShader) X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog) \
    X(PFNGLDELETESHADERPROC, glDeleteShader) X(PFNGLUSEPROGRAMPROC, glUseProgram) \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) X(PFNGLUNIFORM1IPROC, glUniform1i) \
    X(PFNGLUNIFORM1FPROC, glUniform1f) X(PFNGLUNIFORM3FPROC, glUniform3f) \
    X(PFNGLUNIFORM4FPROC, glUniform4f) X(PFNGLUNIFORMMATRIX4FVPROC, glUniformMatrix4fv) \
    X(PFNGLBINDATTRIBLOCATIONPROC, glBindAttribLocation) \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture) X(PFNGLCOMPRESSEDTEXIMAGE2DPROC, glCompressedTexImage2D) \
    X(PFNGLGENERATEMIPMAPPROC, glGenerateMipmap) X(PFNGLSTENCILOPSEPARATEPROC, glStencilOpSeparate) \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) X(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers) X(PFNGLDELETERENDERBUFFERSPROC, glDeleteRenderbuffers) X(PFNGLUNIFORM2FPROC, glUniform2f) X(PFNGLTEXIMAGE3DPROC, glTexImage3D) X(PFNGLUNIFORM4FVPROC, glUniform4fv) X(PFNGLUNIFORM1FVPROC, glUniform1fv) \
    X(PFNGLGETUNIFORMBLOCKINDEXPROC, glGetUniformBlockIndex) X(PFNGLUNIFORMBLOCKBINDINGPROC, glUniformBlockBinding) \
    X(PFNGLBINDBUFFERRANGEPROC, glBindBufferRange) X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray)

#define RF_GL_DECL(type, name) extern type rf_##name;
RF_GL_FUNCS(RF_GL_DECL)
#undef RF_GL_DECL
#define glGenBuffers rf_glGenBuffers
#define glBindBuffer rf_glBindBuffer
#define glBufferData rf_glBufferData
#define glBufferSubData rf_glBufferSubData
#define glDeleteBuffers rf_glDeleteBuffers
#define glGenVertexArrays rf_glGenVertexArrays
#define glBindVertexArray rf_glBindVertexArray
#define glDeleteVertexArrays rf_glDeleteVertexArrays
#define glEnableVertexAttribArray rf_glEnableVertexAttribArray
#define glVertexAttribPointer rf_glVertexAttribPointer
#define glCreateShader rf_glCreateShader
#define glShaderSource rf_glShaderSource
#define glCompileShader rf_glCompileShader
#define glGetShaderiv rf_glGetShaderiv
#define glGetShaderInfoLog rf_glGetShaderInfoLog
#define glCreateProgram rf_glCreateProgram
#define glAttachShader rf_glAttachShader
#define glLinkProgram rf_glLinkProgram
#define glGetProgramiv rf_glGetProgramiv
#define glGetProgramInfoLog rf_glGetProgramInfoLog
#define glDeleteShader rf_glDeleteShader
#define glUseProgram rf_glUseProgram
#define glGetUniformLocation rf_glGetUniformLocation
#define glUniform1i rf_glUniform1i
#define glUniform1f rf_glUniform1f
#define glUniform3f rf_glUniform3f
#define glUniform4f rf_glUniform4f
#define glUniformMatrix4fv rf_glUniformMatrix4fv
#define glBindAttribLocation rf_glBindAttribLocation
#define glActiveTexture rf_glActiveTexture
#define glCompressedTexImage2D rf_glCompressedTexImage2D
#define glGenerateMipmap rf_glGenerateMipmap
#define glStencilOpSeparate rf_glStencilOpSeparate
#define glGenFramebuffers rf_glGenFramebuffers
#define glBindFramebuffer rf_glBindFramebuffer
#define glFramebufferTexture2D rf_glFramebufferTexture2D
#define glGenRenderbuffers rf_glGenRenderbuffers
#define glBindRenderbuffer rf_glBindRenderbuffer
#define glRenderbufferStorage rf_glRenderbufferStorage
#define glFramebufferRenderbuffer rf_glFramebufferRenderbuffer
#define glCheckFramebufferStatus rf_glCheckFramebufferStatus
#define glDeleteFramebuffers rf_glDeleteFramebuffers
#define glDeleteRenderbuffers rf_glDeleteRenderbuffers
#define glUniform2f rf_glUniform2f
#define glTexImage3D rf_glTexImage3D
#define glUniform4fv rf_glUniform4fv
#define glUniform1fv rf_glUniform1fv
#define glGetUniformBlockIndex rf_glGetUniformBlockIndex
#define glUniformBlockBinding rf_glUniformBlockBinding
#define glBindBufferRange rf_glBindBufferRange
#define glDisableVertexAttribArray rf_glDisableVertexAttribArray

#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT 0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_TEXTURE_CUBE_MAP_ARRAY
#define GL_TEXTURE_CUBE_MAP_ARRAY 0x9009
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif

namespace rf {
bool loadGL();               // after context creation
bool glHasS3TC();
unsigned compileProgram(const char* vs, const char* fs, const char* name);
}
