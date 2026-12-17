#pragma once

// OpenGL 4.x core entry points shared by the GX renderer, the post-processing chain and the menu.
// Resolved once by gxgl::init() through SDL_GL_GetProcAddress.

#include <GL/glcorearb.h>

#ifndef GL_TIME_ELAPSED
#define GL_TIME_ELAPSED 0x88BF
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif

namespace swa::glapi {

#define SWA_GL_FUNCS(X)                                                                              \
    X(PFNGLCLEARPROC, Clear) X(PFNGLCLEARCOLORPROC, ClearColor) X(PFNGLCLEARDEPTHPROC, ClearDepth)    \
    X(PFNGLENABLEPROC, Enable) X(PFNGLDISABLEPROC, Disable) X(PFNGLVIEWPORTPROC, Viewport)            \
    X(PFNGLSCISSORPROC, Scissor) X(PFNGLBLENDFUNCPROC, BlendFunc)                                     \
    X(PFNGLBLENDFUNCSEPARATEPROC, BlendFuncSeparate)                                                  \
    X(PFNGLBLENDEQUATIONPROC, BlendEquation) X(PFNGLDEPTHFUNCPROC, DepthFunc)                         \
    X(PFNGLCULLFACEPROC, CullFace) X(PFNGLFRONTFACEPROC, FrontFace)                                   \
    X(PFNGLDEPTHMASKPROC, DepthMask) X(PFNGLCOLORMASKPROC, ColorMask)                                 \
    X(PFNGLGENTEXTURESPROC, GenTextures) X(PFNGLDELETETEXTURESPROC, DeleteTextures)                   \
    X(PFNGLBINDTEXTUREPROC, BindTexture) X(PFNGLTEXIMAGE2DPROC, TexImage2D)                           \
    X(PFNGLTEXSUBIMAGE2DPROC, TexSubImage2D) X(PFNGLPIXELSTOREIPROC, PixelStorei)                     \
    X(PFNGLTEXPARAMETERIPROC, TexParameteri) X(PFNGLTEXPARAMETERFPROC, TexParameterf)                 \
    X(PFNGLCOMPRESSEDTEXIMAGE2DPROC, CompressedTexImage2D)                                            \
    X(PFNGLGENERATEMIPMAPPROC, GenerateMipmap) X(PFNGLACTIVETEXTUREPROC, ActiveTexture)               \
    X(PFNGLDRAWARRAYSPROC, DrawArrays) X(PFNGLDRAWELEMENTSPROC, DrawElements)                         \
    X(PFNGLDRAWELEMENTSBASEVERTEXPROC, DrawElementsBaseVertex)                                        \
    X(PFNGLGENBUFFERSPROC, GenBuffers)                                                                \
    X(PFNGLBINDBUFFERPROC, BindBuffer) X(PFNGLBUFFERDATAPROC, BufferData)                             \
    X(PFNGLBUFFERSUBDATAPROC, BufferSubData)                                                          \
    X(PFNGLGENVERTEXARRAYSPROC, GenVertexArrays) X(PFNGLBINDVERTEXARRAYPROC, BindVertexArray)         \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, EnableVertexAttribArray)                                      \
    X(PFNGLVERTEXATTRIBPOINTERPROC, VertexAttribPointer) X(PFNGLCREATESHADERPROC, CreateShader)       \
    X(PFNGLSHADERSOURCEPROC, ShaderSource) X(PFNGLCOMPILESHADERPROC, CompileShader)                   \
    X(PFNGLGETSHADERIVPROC, GetShaderiv) X(PFNGLGETSHADERINFOLOGPROC, GetShaderInfoLog)               \
    X(PFNGLCREATEPROGRAMPROC, CreateProgram) X(PFNGLATTACHSHADERPROC, AttachShader)                   \
    X(PFNGLLINKPROGRAMPROC, LinkProgram) X(PFNGLGETPROGRAMIVPROC, GetProgramiv)                       \
    X(PFNGLGETPROGRAMINFOLOGPROC, GetProgramInfoLog) X(PFNGLUSEPROGRAMPROC, UseProgram)               \
    X(PFNGLGETUNIFORMLOCATIONPROC, GetUniformLocation) X(PFNGLUNIFORM1IPROC, Uniform1i)               \
    X(PFNGLUNIFORM1IVPROC, Uniform1iv) X(PFNGLUNIFORM1UIPROC, Uniform1ui)                             \
    X(PFNGLUNIFORM1FPROC, Uniform1f) X(PFNGLUNIFORM2FPROC, Uniform2f) X(PFNGLUNIFORM4FPROC, Uniform4f) \
    X(PFNGLUNIFORM4UIVPROC, Uniform4uiv) X(PFNGLUNIFORM4FVPROC, Uniform4fv)                           \
    X(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers) X(PFNGLDELETEFRAMEBUFFERSPROC, DeleteFramebuffers)   \
    X(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer)                                                      \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, FramebufferTexture2D)                                            \
    X(PFNGLBLITFRAMEBUFFERPROC, BlitFramebuffer) X(PFNGLGETERRORPROC, GetError)                       \
    X(PFNGLGETFLOATVPROC, GetFloatv) X(PFNGLGETINTEGERVPROC, GetIntegerv)                             \
    X(PFNGLGETSTRINGPROC, GetString) X(PFNGLGETSTRINGIPROC, GetStringi)                               \
    X(PFNGLUNIFORM1UIVPROC, Uniform1uiv) X(PFNGLUNIFORM2FVPROC, Uniform2fv)                           \
    X(PFNGLUNIFORM4IPROC, Uniform4i)                                                                  \
    X(PFNGLGENRENDERBUFFERSPROC, GenRenderbuffers) X(PFNGLDELETERENDERBUFFERSPROC, DeleteRenderbuffers) \
    X(PFNGLBINDRENDERBUFFERPROC, BindRenderbuffer)                                                    \
    X(PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC, RenderbufferStorageMultisample)                        \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, FramebufferRenderbuffer)                                      \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus) X(PFNGLREADPIXELSPROC, ReadPixels)   \
    X(PFNGLGENQUERIESPROC, GenQueries) X(PFNGLDELETEQUERIESPROC, DeleteQueries)                       \
    X(PFNGLBEGINQUERYPROC, BeginQuery) X(PFNGLENDQUERYPROC, EndQuery)                                 \
    X(PFNGLGETQUERYOBJECTUI64VPROC, GetQueryObjectui64v)

struct Gl {
#define SWA_GL_DECLARE(type, name) type name = nullptr;
    SWA_GL_FUNCS(SWA_GL_DECLARE)
#undef SWA_GL_DECLARE
    // Optional GL 3.2/4.4 persistent-buffer & sync entry points (loaded softly)
    PFNGLBUFFERSTORAGEPROC BufferStorage = nullptr;
    PFNGLMAPBUFFERRANGEPROC MapBufferRange = nullptr;
    PFNGLFENCESYNCPROC FenceSync = nullptr;
    PFNGLCLIENTWAITSYNCPROC ClientWaitSync = nullptr;
    PFNGLDELETESYNCPROC DeleteSync = nullptr;
};
extern Gl gl;

/// Compiles and links a vertex + fragment program; logs errors under `what`. Returns 0 on failure.
GLuint build_program(const char* what, const char* vs, const char* fs);

}  // namespace swa::glapi
