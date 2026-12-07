#pragma once
// Windows (MinGW): OpenGL past 1.1 isn't exported by opengl32.dll -- its
// functions are fetched from the driver once a context exists
// (dark_gl_load, after SDL_GL_MakeCurrent). The calls in opengl.cpp keep
// their names: each is a pointer here.
#ifndef WINGDIAPI
#define WINGDIAPI __declspec(dllimport)
#endif
#ifndef APIENTRY
#define APIENTRY __stdcall
#endif
#undef GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <SDL2/SDL.h>
#include <cstdio>

#define DARK_GL_FUNCTIONS(X) \
   X(PFNGLACTIVETEXTUREPROC, glActiveTexture) \
   X(PFNGLATTACHSHADERPROC, glAttachShader) \
   X(PFNGLBEGINQUERYPROC, glBeginQuery) \
   X(PFNGLBINDBUFFERPROC, glBindBuffer) \
   X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
   X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) \
   X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) \
   X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate) \
   X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer) \
   X(PFNGLBUFFERDATAPROC, glBufferData) \
   X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
   X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
   X(PFNGLCOMPILESHADERPROC, glCompileShader) \
   X(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
   X(PFNGLCREATESHADERPROC, glCreateShader) \
   X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers) \
   X(PFNGLDELETEPROGRAMPROC, glDeleteProgram) \
   X(PFNGLDELETESHADERPROC, glDeleteShader) \
   X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays) \
   X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray) \
   X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
   X(PFNGLENDQUERYPROC, glEndQuery) \
   X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
   X(PFNGLFRAMEBUFFERTEXTURELAYERPROC, glFramebufferTextureLayer) \
   X(PFNGLGENBUFFERSPROC, glGenBuffers) \
   X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
   X(PFNGLGENQUERIESPROC, glGenQueries) \
   X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) \
   X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
   X(PFNGLGENERATEMIPMAPPROC, glGenerateMipmap) \
   X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog) \
   X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) \
   X(PFNGLGETQUERYOBJECTIVPROC, glGetQueryObjectiv) \
   X(PFNGLGETQUERYOBJECTUI64VPROC, glGetQueryObjectui64v) \
   X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
   X(PFNGLGETSHADERIVPROC, glGetShaderiv) \
   X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) \
   X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
   X(PFNGLMAPBUFFERRANGEPROC, glMapBufferRange) \
   X(PFNGLMULTIDRAWARRAYSPROC, glMultiDrawArrays) \
   X(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) \
   X(PFNGLSHADERSOURCEPROC, glShaderSource) \
   X(PFNGLTEXBUFFERPROC, glTexBuffer) \
   X(PFNGLTEXIMAGE3DPROC, glTexImage3D) \
   X(PFNGLUNIFORM1FPROC, glUniform1f) \
   X(PFNGLUNIFORM1IPROC, glUniform1i) \
   X(PFNGLUNIFORM2FPROC, glUniform2f) \
   X(PFNGLUNIFORM3FPROC, glUniform3f) \
   X(PFNGLUNIFORM3IPROC, glUniform3i) \
   X(PFNGLUNIFORM4FPROC, glUniform4f) \
   X(PFNGLUNIFORM4FVPROC, glUniform4fv) \
   X(PFNGLUNIFORMMATRIX4FVPROC, glUniformMatrix4fv) \
   X(PFNGLUNMAPBUFFERPROC, glUnmapBuffer) \
   X(PFNGLUSEPROGRAMPROC, glUseProgram) \
   X(PFNGLVERTEXATTRIB1FPROC, glVertexAttrib1f) \
   X(PFNGLVERTEXATTRIB4FPROC, glVertexAttrib4f) \
   X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \

#define DARK_GL_DECLARE(type, name) static type dark_##name = nullptr;
DARK_GL_FUNCTIONS(DARK_GL_DECLARE)
#undef DARK_GL_DECLARE

static inline bool dark_gl_load()
{
   bool ok = true;
#define DARK_GL_LOAD(type, name) \
   dark_##name = reinterpret_cast<type>(SDL_GL_GetProcAddress(#name)); \
   if (!dark_##name) { std::fprintf(stderr, "OpenGL: no %s\n", #name); ok = false; }
   DARK_GL_FUNCTIONS(DARK_GL_LOAD)
#undef DARK_GL_LOAD
   return ok;
}

#define glActiveTexture dark_glActiveTexture
#define glAttachShader dark_glAttachShader
#define glBeginQuery dark_glBeginQuery
#define glBindBuffer dark_glBindBuffer
#define glBindFramebuffer dark_glBindFramebuffer
#define glBindRenderbuffer dark_glBindRenderbuffer
#define glBindVertexArray dark_glBindVertexArray
#define glBlendFuncSeparate dark_glBlendFuncSeparate
#define glBlitFramebuffer dark_glBlitFramebuffer
#define glBufferData dark_glBufferData
#define glBufferSubData dark_glBufferSubData
#define glCheckFramebufferStatus dark_glCheckFramebufferStatus
#define glCompileShader dark_glCompileShader
#define glCreateProgram dark_glCreateProgram
#define glCreateShader dark_glCreateShader
#define glDeleteBuffers dark_glDeleteBuffers
#define glDeleteProgram dark_glDeleteProgram
#define glDeleteShader dark_glDeleteShader
#define glDeleteVertexArrays dark_glDeleteVertexArrays
#define glDisableVertexAttribArray dark_glDisableVertexAttribArray
#define glEnableVertexAttribArray dark_glEnableVertexAttribArray
#define glEndQuery dark_glEndQuery
#define glFramebufferRenderbuffer dark_glFramebufferRenderbuffer
#define glFramebufferTextureLayer dark_glFramebufferTextureLayer
#define glGenBuffers dark_glGenBuffers
#define glGenFramebuffers dark_glGenFramebuffers
#define glGenQueries dark_glGenQueries
#define glGenRenderbuffers dark_glGenRenderbuffers
#define glGenVertexArrays dark_glGenVertexArrays
#define glGenerateMipmap dark_glGenerateMipmap
#define glGetProgramInfoLog dark_glGetProgramInfoLog
#define glGetProgramiv dark_glGetProgramiv
#define glGetQueryObjectiv dark_glGetQueryObjectiv
#define glGetQueryObjectui64v dark_glGetQueryObjectui64v
#define glGetShaderInfoLog dark_glGetShaderInfoLog
#define glGetShaderiv dark_glGetShaderiv
#define glGetUniformLocation dark_glGetUniformLocation
#define glLinkProgram dark_glLinkProgram
#define glMapBufferRange dark_glMapBufferRange
#define glMultiDrawArrays dark_glMultiDrawArrays
#define glRenderbufferStorage dark_glRenderbufferStorage
#define glShaderSource dark_glShaderSource
#define glTexBuffer dark_glTexBuffer
#define glTexImage3D dark_glTexImage3D
#define glUniform1f dark_glUniform1f
#define glUniform1i dark_glUniform1i
#define glUniform2f dark_glUniform2f
#define glUniform3f dark_glUniform3f
#define glUniform3i dark_glUniform3i
#define glUniform4f dark_glUniform4f
#define glUniform4fv dark_glUniform4fv
#define glUniformMatrix4fv dark_glUniformMatrix4fv
#define glUnmapBuffer dark_glUnmapBuffer
#define glUseProgram dark_glUseProgram
#define glVertexAttrib1f dark_glVertexAttrib1f
#define glVertexAttrib4f dark_glVertexAttrib4f
#define glVertexAttribPointer dark_glVertexAttribPointer
