#define GL_GLEXT_PROTOTYPES
#pragma pack(push, 8)
#include <SDL2/SDL.h>
#ifdef DARK_RT
#include <SDL2/SDL_metal.h>
#endif
#ifdef DARK_OPENGL_ES
#include <GLES3/gl3.h>
#elif defined(__APPLE__)
// macOS ships a 4.1 core profile. Every function used here is a core entry
// point exported directly by OpenGL.framework.
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/gl3.h>
#elif defined(__MINGW32__)
#include "gl_win32.h"
#else
#include <GL/gl.h>
#include <GL/glext.h>
#endif

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <chrono>
#include <unordered_map>
#include <cmath>
#include <thread>
#include <string>
#include <unistd.h>

extern "C" void PlayerDescribeCamera(char *buf, int size);   // (plyrloop.cpp)
#include <platform_services.h>
#pragma pack(pop)

#include <kb.h>
#include <mouse.h>
#include <render_backend.h>

#include "app_icon_data.h"
#include "runtime.h"
#include "testdriver.h"
#ifdef DARK_RT
#include "rt_backend_internal.h"
#endif
#include "rt_font.h"

#ifdef DARK_RT
extern "C" int RenderRTGameObjectPose(uint32_t obj, float pose[6]);   // (rendobj.cpp)
#else
static int RenderRTGameObjectPose(uint32_t, float *) { return 0; }
#endif
extern "C" void DarkInputKey(uchar scan, int down);
extern "C" void DarkInputMouse(short x, short y, uchar type, uchar buttons, char wheel);
extern "C" void DarkInputMouseRelative(int x, int y, uchar buttons);

namespace { void load_finish(); void load_progress(const char *stage); void set_load_thread(); }
static void present_legacy_frame(const void *pixels, int width, int height,
   int rowBytes, int depth, const uint8_t *palette);

namespace {
struct Texture {
   GLuint name{};
   int width{}, height{};
   int wrap{-1}, smooth{-1};
   // its bump map (the path tracer's normal map, for the real-time lights):
   // being made (mat), and once made (normal)
   void *mat{};
   GLuint normal{};
   // its mip levels made (the world drawn from buffers: a far wall's texture
   // smaller, not shimmering), and its sampler set to use them
   bool mipped{}, mipFilter{};
};
namespace batch { void flush(); extern int g_why[8], g_adds; }   // (the game's draws put together: below)
SDL_Window *g_window;
SDL_GLContext g_context;
// The RTGL1 path tracer presents instead of OpenGL (rt_backend_internal.h).
bool g_rt;
SDL_Cursor *g_invisibleCursor;
int g_width, g_height, g_clientWidth, g_clientHeight;
bool g_scene, g_scale = true, g_fit = true, g_preserve, g_quit;
bool g_resizePending;
bool g_fog, g_alphaTest;
bool g_depthCompare, g_depthWrite;
int g_blendMode = kRenderBackendBlendOpaque;
uint32_t g_fogColor;
void *g_textures[2];
GLuint g_overlayTexture;
int g_overlayWidth, g_overlayHeight;
int g_overlayStorage;
std::vector<uint32_t> g_overlay;
FILE *g_trace;
uchar g_buttons;
unsigned g_sceneGeneration, g_presentedGeneration, g_hardwareFrameCount;
Uint64 g_lastPresentTicks;
bool g_captureComplete;
bool g_relativeMouse, g_relativeActive, g_focused;
bool g_keysDown[SDL_NUM_SCANCODES];   // keys the game was told are down
bool g_wslPointerWorkaround;
bool g_pointerWarpWarningPrinted;
int g_swapInterval = -1;
bool g_swapIntervalApplied;
unsigned g_unsupportedSwapIntervals;
unsigned g_applicationFrameDepth;
bool g_presentPending;
const void *g_deferredPixels;
// the canvas last given to the screen (the loading bar is drawn over it)
const void *g_lastPixels;
const uint8_t *g_lastPalette;
int g_lastWidth, g_lastHeight, g_lastRowBytes, g_lastDepth;
const uint8_t *g_deferredPalette;
int g_deferredWidth, g_deferredHeight, g_deferredRowBytes, g_deferredDepth;
bool g_samplerWrap[2];
bool g_samplerSmooth[2] = {true, true};
GLuint g_sceneProgram, g_sceneBuffer, g_sceneVertexArray;
GLint g_viewportUniform, g_useTexture1Uniform, g_fogEnabledUniform;
GLint g_minLightUniform = -1;
// The least light a lit-map surface gets (gl_settings.txt: min_light, 0 to 0.5):
// the corners no lamp reaches show a hint of their texture, not black. 0 is
// the original look.
float g_minLight = 0.06f;
extern "C" int g_PlayerShadowAlert;   // (src/render/objlight.c: the guards seeing the player's shadow)
bool g_glFps = false;   // the OpenGL panel's frame counter
// the real-time lights' settings (dyn:: has them in use)
int g_dynMaxSetting = 16;
bool g_dynShadowsSetting = true;
int g_dynShadowSizeSetting = 512;
bool g_dynBumpSetting = true;
// V-sync (gl_settings.txt vsync): 0 off (60 a second at most, the frame's
// end not waited for), 1 on, 2 adaptive -- on while the frames keep up, off
// while they don't: with it on, a frame a little over 16.7 ms waited for the
// next refresh, and 60 a second fell straight to 30
int g_vsyncSetting = 2;
int g_adaptiveInterval = 1;
int scene_interval() { return g_vsyncSetting == 2 ? g_adaptiveInterval : g_vsyncSetting; }
// Internal resolution (gl_settings.txt render_scale): the 3D view drawn at
// this fraction of the screen's pixels, then scaled up to it (the HUD and
// menus at full). On a Retina screen the full is near 4K.
float g_renderScale = 1.0f;
// ... and scaled up by MetalFX's spatial upscaler (gl_settings.txt
// upscaler 1; macOS), else a plain bilinear stretch
#ifdef DARK_GL_METALFX
extern "C" int GlMetalFXAvailable(void);
extern "C" int GlMetalFXUpscale(unsigned readFbo, int inW, int inH, unsigned drawFbo, int outW, int outH);
bool g_metalfx = true;
#else
bool g_metalfx = false;
#endif
const float kRenderScales[] = {1.0f, 0.85f, 0.75f, 0.67f, 0.5f};
// the 3D view's own framebuffer, while the scale is under 1
GLuint g_sceneFbo = 0, g_sceneColorRb = 0, g_sceneDepthRb = 0;
int g_sceneW = 0, g_sceneH = 0;
bool g_sceneFboOn = false;
float g_sceneSX = 1.0f, g_sceneSY = 1.0f;
} // namespace
extern "C" int g_AnimLightSmooth;   // (animlgt.c)
namespace {
void load_gl_settings()
{
   const char *home = getenv("HOME");
   std::string path = home && *home ?
#if defined(__APPLE__)
      std::string(home) + "/Library/Application Support/Dark Engine Restored/gl_settings.txt"
#else
      std::string(home) + "/.config/dark-engine-restored/gl_settings.txt"
#endif
      : std::string("gl_settings.txt");
   if (FILE *f = fopen(path.c_str(), "r")) {
      char key[64];
      float value;
      while (fscanf(f, "%63s %f", key, &value) == 2)
         if (!strcmp(key, "min_light"))
            g_minLight = std::clamp(value, 0.0f, 0.5f);
         else if (!strcmp(key, "shadow_alert"))
            g_PlayerShadowAlert = value != 0.0f ? 1 : 0;
         else if (!strcmp(key, "fps"))
            g_glFps = value != 0.0f;
         else if (!strcmp(key, "dynamic_lights"))
            g_dynMaxSetting = std::clamp(int(value), 0, 32);
         else if (!strcmp(key, "light_shadows"))
            g_dynShadowsSetting = value != 0.0f;
         else if (!strcmp(key, "shadow_size"))
            g_dynShadowSizeSetting = std::clamp(int(value), 128, 2048);
         else if (!strcmp(key, "bump_maps"))
            g_dynBumpSetting = value != 0.0f;
         else if (!strcmp(key, "smooth_flicker"))
            g_AnimLightSmooth = value != 0.0f ? 1 : 0;
         else if (!strcmp(key, "vsync"))
            g_vsyncSetting = std::clamp(int(value), 0, 2);
         else if (!strcmp(key, "render_scale"))
            g_renderScale = std::clamp(value, 0.25f, 1.0f);
         else if (!strcmp(key, "upscaler"))
            g_metalfx = value != 0.0f;
      fclose(f);
   } else if (FILE *w = fopen(path.c_str(), "w")) {
      // (written once with the default, to be edited)
      fprintf(w, "min_light %.2f\n", g_minLight);
      fclose(w);
   }
   // (testing: the render scale and upscaler for this run only)
   if (const char *env = getenv("DARK_GL_RENDER_SCALE"))
      g_renderScale = std::clamp(float(atof(env)), 0.25f, 1.0f);
   if (const char *env = getenv("DARK_GL_DYNAMIC_LIGHTS"))
      g_dynMaxSetting = std::clamp(atoi(env), 0, 32), g_dynShadowsSetting = g_dynMaxSetting > 0;
   if (const char *env = getenv("DARK_GL_UPSCALER"))
      g_metalfx = atoi(env) != 0;
   if (const char *env = getenv("THIEF_GL_MIN_LIGHT"))
      g_minLight = std::clamp(float(atof(env)), 0.0f, 0.5f);
   fprintf(stderr, "OpenGL: unlit surfaces lifted to %.0f%% of full light (gl_settings.txt min_light)\n",
           g_minLight * 100.0f);
}
GLint g_fogColorUniform, g_alphaTestUniform, g_transparentBlackUniform;

void window_drawable_size(int &w, int &h);
void viewport(int &x, int &y, int &w, int &h);

// Window coordinates are in points; on HiDPI displays (macOS Retina, scaled
// Wayland) the GL drawable has more pixels than the window has points.
void drawable_scale(float &sx, float &sy)
{
   sx = sy = 1.0f;
   if (!g_window || g_clientWidth <= 0 || g_clientHeight <= 0) return;
   int dw = 0, dh = 0;
   window_drawable_size(dw, dh);
   if (dw > 0 && dh > 0) {
      sx = static_cast<float>(dw) / g_clientWidth;
      sy = static_cast<float>(dh) / g_clientHeight;
   }
   if (g_sceneFboOn) {   // (the 3D view's own, smaller framebuffer)
      sx *= g_sceneSX;
      sy *= g_sceneSY;
   }
}

// The 3D view into its own framebuffer at the internal resolution (a frame
// begun), and out of it: scaled up onto the screen's (before the HUD and the
// menus over it, the present, a loading bar or a movie).
void scene_fbo_begin()
{
   g_sceneFboOn = false;
   // (at 100% too: drawn straight into the window's own buffer the 3D view
   // held it, on macOS, the whole frame -- waiting on the system's
   // compositor for it now and then, the frame time unsteady; now the window
   // is drawn into only at the end, the scene copied in and the HUD over it)
   static bool s_failed = getenv("DARK_GL_DIRECT") != nullptr;
   if (!g_context || s_failed)
      return;
   int dw = 0, dh = 0;
   window_drawable_size(dw, dh);
   if (dw <= 0 || dh <= 0)
      return;
   const float s = g_renderScale >= 0.999f ? 1.0f : g_renderScale;
   const int w = std::max(16, int(dw * s + 0.5f)), h = std::max(16, int(dh * s + 0.5f));
   if (!g_sceneFbo) {
      glGenFramebuffers(1, &g_sceneFbo);
      glGenRenderbuffers(1, &g_sceneColorRb);
      glGenRenderbuffers(1, &g_sceneDepthRb);
   }
   glBindFramebuffer(GL_FRAMEBUFFER, g_sceneFbo);
   if (w != g_sceneW || h != g_sceneH) {
      glBindRenderbuffer(GL_RENDERBUFFER, g_sceneColorRb);
      glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h);
      glBindRenderbuffer(GL_RENDERBUFFER, g_sceneDepthRb);
      glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
      glBindRenderbuffer(GL_RENDERBUFFER, 0);
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g_sceneColorRb);
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_sceneDepthRb);
      g_sceneW = w;
      g_sceneH = h;
   }
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      g_renderScale = 1.0f;   // (not to be had here: full, straight in)
      s_failed = true;
      return;
   }
   g_sceneSX = float(w) / float(dw);
   g_sceneSY = float(h) / float(dh);
   g_sceneFboOn = true;
}

void scene_fbo_end()
{
   batch::flush();
   if (!g_sceneFboOn)
      return;
   g_sceneFboOn = false;
   int dw = 0, dh = 0;
   window_drawable_size(dw, dh);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
   glDrawBuffer(GL_BACK);
#ifdef DARK_GL_METALFX
   if (g_metalfx && (g_sceneW != dw || g_sceneH != dh) && GlMetalFXUpscale(g_sceneFbo, g_sceneW, g_sceneH, 0, dw, dh)) {
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glReadBuffer(GL_BACK);
      return;
   }
#endif
   glBindFramebuffer(GL_READ_FRAMEBUFFER, g_sceneFbo);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
   glBlitFramebuffer(0, 0, g_sceneW, g_sceneH, 0, 0, dw, dh, GL_COLOR_BUFFER_BIT,
                     g_sceneW == dw && g_sceneH == dh ? GL_NEAREST : GL_LINEAR);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   glReadBuffer(GL_BACK);
}

// The Remastered menus' picture (DarkRenderSetUIFrame), shown instead of the
// classic canvas while set.
static void (*g_focusHook)(bool focused) = nullptr;
static const void *g_uiFrame = nullptr;
static int g_uiFrameW = 0, g_uiFrameH = 0;
static bool (*g_uiEventHook)(const void *) = nullptr;

void window_drawable_size(int &w, int &h)
{
   w = g_clientWidth; h = g_clientHeight;
   if (!g_window) return;
#ifdef DARK_RT
#ifdef __APPLE__
   if (g_rt) { darkrt::ApplyOutputSize(); SDL_Metal_GetDrawableSize(g_window, &w, &h); return; }
#else
   if (g_rt) { darkrt::ApplyOutputSize(); SDL_GetWindowSizeInPixels(g_window, &w, &h); return; }
#endif
#endif
   SDL_GL_GetDrawableSize(g_window, &w, &h);
}

#ifdef DARK_RT
// viewport() in drawable pixels, for the ray tracer
darkrt::Rect rt_viewport_rect()
{
   int x, y, w, h; viewport(x, y, w, h);
   int dw, dh; window_drawable_size(dw, dh);
   const float sx = g_clientWidth > 0 ? float(dw) / g_clientWidth : 1.0f;
   const float sy = g_clientHeight > 0 ? float(dh) / g_clientHeight : 1.0f;
   return darkrt::Rect{x * sx, y * sy, w * sx, h * sy};
}
#endif

void set_gl_viewport(int x, int y, int w, int h)
{
   float sx, sy; drawable_scale(sx, sy);
   glViewport(static_cast<GLint>(x * sx + 0.5f), static_cast<GLint>(y * sy + 0.5f),
      static_cast<GLsizei>(w * sx + 0.5f), static_cast<GLsizei>(h * sy + 0.5f));
}

void set_window_icon()
{
   std::array<Uint8, dark_app_icon::kWidth * dark_app_icon::kHeight * 4> pixels;
   for (size_t i = 0; i < dark_app_icon::kWidth * dark_app_icon::kHeight; ++i) {
      const Uint8 *color = dark_app_icon::kPalette[dark_app_icon::kPixels[i]];
      pixels[i * 4] = color[0];
      pixels[i * 4 + 1] = color[1];
      pixels[i * 4 + 2] = color[2];
      pixels[i * 4 + 3] = color[3];
   }

   SDL_Surface *icon = SDL_CreateRGBSurfaceWithFormatFrom(pixels.data(),
      dark_app_icon::kWidth, dark_app_icon::kHeight, 32,
      dark_app_icon::kWidth * 4, SDL_PIXELFORMAT_RGBA32);
   if (icon) {
      SDL_SetWindowIcon(g_window, icon);
      SDL_FreeSurface(icon);
   }
}

#ifdef DARK_OPENGL_ES
const char kShaderPreamble[] =
   "#version 300 es\n"
   "precision highp float;\n";
#else
const char kShaderPreamble[] = "#version 330 core\n";
#endif
// OpenGL 4 (macOS's 4.1): the scene's shaders with the real-time lights
// (their shadows in a cube map array)
const char kShaderPreambleLights[] = "#version 410 core\n#define DYN_LIGHTS 1\n";
bool g_dynSupported = false;
const char *shader_preamble() { return g_dynSupported ? kShaderPreambleLights : kShaderPreamble; }

const char kSceneVertexShader[] =
   "layout(location=0) in vec4 position;\n"
   "layout(location=1) in vec4 color;\n"
   "layout(location=2) in float fog;\n"
   "layout(location=3) in vec2 texcoord0;\n"
   "layout(location=4) in vec2 texcoord1;\n"
   "layout(location=5) in vec4 world;\n"
   "uniform vec2 viewportSize;\n"
   // the world drawn from buffers (worldbuf): its points in the world, by
   // the game's own projection
   "uniform float worldMode;\n"
   "uniform mat4 worldToClip;\n"
   "uniform vec2 uvScale0;\n"
   // a model drawn from buffers (modelbuf): its corners' points, lights and
   // normals looked up in this draw's buffers
   "uniform float modelMode;\n"
   "uniform samplerBuffer mdData;\n"
   "uniform ivec3 mdBase;\n"      // its points', lights', normals' first texel
   "uniform vec4 mdPrj;\n"       // A, B, C, D
   "uniform vec3 mdDepth;\n"     // z1, z2, lighting
   "uniform float mdAlpha;\n"
   "out vec4 worldPos;\n"
   "out vec4 linearColor;\n"
   "out float linearFog;\n"
   "out float linearWeight;\n"
   "out vec2 uv0;\n"
   "out vec2 uv1;\n"
   "void main(){\n"
   // (its corners placed already, by the CPU: clip coordinates)
   " if(modelMode>1.5){\n"
   "  gl_Position=position;linearColor=color*position.w;linearFog=position.w;linearWeight=position.w;\n"
   "  uv0=texcoord0*uvScale0;uv1=vec2(0.0);gl_PointSize=1.0;worldPos=vec4(0.0);return;\n"
   " }\n"
   " if(modelMode>0.5){\n"
   "  vec3 c=texelFetch(mdData,mdBase.x+int(position.x+0.5)).xyz;\n"
   "  float nd=texelFetch(mdData,mdBase.z+int(position.z+0.5)).x;\n"
   "  uv0=texcoord0*uvScale0;uv1=vec2(0.0);gl_PointSize=1.0;worldPos=vec4(0.0);\n"
   "  if(nd+position.w<=0.0){gl_Position=vec4(0.0,0.0,-2.0,1.0);linearColor=vec4(0.0);linearFog=0.0;linearWeight=1.0;return;}\n"
   "  float sw=2.0/viewportSize.x,sh=2.0/viewportSize.y;\n"
   "  gl_Position=vec4(sw*(mdPrj.x*c.x+mdPrj.y*c.z)-c.z,c.z-sh*(mdPrj.z*c.y+mdPrj.w*c.z),"
        "(2.0*mdDepth.x-1.0)*c.z-2.0*mdDepth.y,c.z);\n"
   // (as lgd3d: a texture's light 255 * l, a solid polygon's colour * l, to
   // 8 bits; unlit, the colour as it is. The colour whole as sent: with 0.5
   // added white, 2^24 - 1, became 2^24, red -- the core of a torch's flame)
   "  vec3 base=vec3(255.0);if(fog>=0.0){float pc=fog;"
        "base=vec3(floor(pc/65536.0),mod(floor(pc/256.0),256.0),mod(pc,256.0));}\n"
   "  vec3 l=base;int li=int(position.y+0.5);\n"
   "  if(mdDepth.z>0.5&&li>0){vec3 lv=texelFetch(mdData,mdBase.y+li-1).rgb;if(mdDepth.z<1.5)lv=vec3(min(lv.r,1.0));"
        "l=floor(clamp(base*lv,0.0,255.0));}\n"
   "  l/=255.0;\n"
   "  float qm=c.z;linearColor=vec4(l,mdAlpha)*qm;linearFog=qm;linearWeight=qm;return;\n"
   " }\n"
   " if(worldMode>0.5){\n"
   "  gl_Position=worldToClip*vec4(position.xyz,1.0);float qw=gl_Position.w;\n"
   "  linearColor=color*qw;linearFog=fog*qw;linearWeight=qw;\n"
   "  uv0=texcoord0*uvScale0;uv1=texcoord1;gl_PointSize=1.0;worldPos=vec4(position.xyz,1.0);return;\n"
   " }\n"
   " float q=1.0/max(position.w,0.000001);\n"
   " gl_Position=vec4((position.x/viewportSize.x*2.0-1.0)*q,"
      "(1.0-position.y/viewportSize.y*2.0)*q,"
      "(position.z*2.0-1.0)*q,q);\n"
   " linearColor=color*q;linearFog=fog*q;linearWeight=q;\n"
   " uv0=texcoord0;uv1=texcoord1;gl_PointSize=1.0;\n"
   " worldPos=world;\n"
   "}\n";

const char kSceneFragmentShader[] =
   "in vec4 worldPos;\n"
   "#ifdef DYN_LIGHTS\n"
   // The real-time lights (sRenderBackendLight): the light a level's lamp
   // gives its lightmap, or a moving light's, per pixel, with its shadow.
   "uniform int dynCount;\n"
   "uniform float dynEnabled;\n"
   "uniform vec3 dynCamera;\n"
   "uniform vec4 dynPos[40];\n"      // xyz, radius
   "uniform vec4 dynCol[40];\n"      // rgb, bright
   "uniform vec4 dynSpot[40];\n"     // spot direction
   "uniform vec4 dynPar[40];\n"      // kind, inner radius, spot inner, spot outer
   "uniform vec4 dynShadow[40];\n"   // cube layer (-1 none), far, softness
   "uniform samplerCubeArrayShadow dynShadowMaps;\n"
   "uniform samplerCubeArrayShadow dynCasterMaps;\n"
   "uniform float dynDebug;\n"
   "uniform sampler2D dynNormalMap;\n"
   "uniform float dynUseNormal;\n"
   // the surface's normal bent by its bump map (Y up), in a frame made from
   // the screen's derivatives of its place and texture coordinates
   "vec3 dyn_bumped(vec3 p,vec3 n,vec2 uv){\n"
   " if(dynUseNormal<0.5)return n;\n"
   " vec3 dp1=dFdx(p),dp2=dFdy(p);vec2 du1=dFdx(uv),du2=dFdy(uv);\n"
   " vec3 p2=cross(dp2,n),p1=cross(n,dp1);\n"
   " vec3 T=p2*du1.x+p1*du2.x,B=p2*du1.y+p1*du2.y;\n"
   " float k=inversesqrt(max(max(dot(T,T),dot(B,B)),1e-20));\n"
   // (the maps made for the path tracer are deep: half as deep here, the
   // light along a wall would otherwise leave half of each stone black)
   " vec3 m=texture(dynNormalMap,uv).xyz*2.0-1.0;m.xy*=0.45;\n"
   " return normalize(T*k*m.x-B*k*m.y+n*max(m.z,0.2));\n"
   "}\n"
   // The shadows: 4 looks round the point's direction, each compared with
   // the surface's own plane along it (not the point's distance: a wall the
   // light runs along shadowed itself across the looks). dynShadow.z: the
   // map's texel (the fraction); a flame's looks half as wide again. The
   // models' maps are made from where the light is before a flame's sway
   // (dynCasterPos): a fixture by the flame went in and out of them.
   "uniform vec4 dynCasterPos[40];\n"
   "float dyn_plane(vec3 v,vec3 n,vec3 dd,float dr,float far){\n"
   " float den=dot(normalize(dd),n);float pv=dot(v,n);\n"
   " float z=(den*pv>0.0)?pv/den:dr*4.0;\n"
   " return min(z,dr*4.0)/far-0.0015;\n"
   "}\n"
   "float dyn_look(int i,vec3 v,vec3 n,float L,bool models){\n"
   " float far=dynShadow[i].y;float dr=max(length(v),0.001);vec3 d=v/dr;\n"
   " vec3 t=normalize(cross(d,abs(d.z)<0.9?vec3(0.0,0.0,1.0):vec3(1.0,0.0,0.0)));\n"
   " vec3 b=cross(d,t);float r=fract(dynShadow[i].z)*(dynShadow[i].z>=1.0?1.5:1.0)*(models?1.5:1.0);\n"
   " vec3 o0=d+(t+b)*r,o1=d+(t-b)*r,o2=d+(-t+b)*r,o3=d+(-t-b)*r;float s=0.0;\n"
   " if(models){\n"
   "  s+=texture(dynCasterMaps,vec4(o0,L),dyn_plane(v,n,o0,dr,far));\n"
   "  s+=texture(dynCasterMaps,vec4(o1,L),dyn_plane(v,n,o1,dr,far));\n"
   "  s+=texture(dynCasterMaps,vec4(o2,L),dyn_plane(v,n,o2,dr,far));\n"
   "  s+=texture(dynCasterMaps,vec4(o3,L),dyn_plane(v,n,o3,dr,far));\n"
   " }else{\n"
   "  s+=texture(dynShadowMaps,vec4(o0,L),dyn_plane(v,n,o0,dr,far));\n"
   "  s+=texture(dynShadowMaps,vec4(o1,L),dyn_plane(v,n,o1,dr,far));\n"
   "  s+=texture(dynShadowMaps,vec4(o2,L),dyn_plane(v,n,o2,dr,far));\n"
   "  s+=texture(dynShadowMaps,vec4(o3,L),dyn_plane(v,n,o3,dr,far));\n"
   " }\n"
   " return s*0.25;\n"
   "}\n"
   "float dyn_shadow(int i,vec3 p,vec3 n){\n"
   " float s=1.0;\n"
   " if(dynShadow[i].x>=0.0)s=dyn_look(i,p-dynPos[i].xyz,n,dynShadow[i].x,false);\n"
   // the models' shadows (dynShadow.w: their layer, -1 none)
   " if(dynShadow[i].w>=0.0&&s>0.0)s*=mix(1.0,dyn_look(i,p-dynCasterPos[i].xyz,n,dynShadow[i].w,true),dynSpot[i].w);\n"
   " return s;\n"
   "}\n"
   "vec3 dyn_light(vec3 p,vec2 uv){\n"
   " vec3 n=normalize(cross(dFdx(p),dFdy(p)));\n"
   " if(dot(n,dynCamera-p)<0.0)n=-n;\n"
   " vec3 nb=dyn_bumped(p,n,uv);\n"
   " vec3 sum=vec3(0.0);\n"
   " for(int i=0;i<dynCount;++i){\n"
   "  vec3 L=dynPos[i].xyz-p;float d=max(length(L),0.001);vec3 l=L/d;\n"
   "  float c=dot(n,l);if(c<=0.0)continue;\n"
   "  float R=dynPos[i].w,B=dynCol[i].w,f;\n"
   "  if(dynPar[i].x<0.5){\n"
   "   if(R>0.0&&d>R)continue;\n"
   // (the game's own half-Lambert -- half its light on a surface edge-on --
   // faded to nothing as the surface turns edge-on to it: else a wall
   // flush with a torch's niche, its flame swaying an inch in and out of
   // the niche, went from half lit to dark at once)
   "   f=(0.5+0.5*c)*B/max(d,0.5)*clamp(c*20.0,0.0,1.0);\n"
   "   float inner=dynPar[i].y;\n"
   "   if(R>0.0&&inner>0.0&&d>inner)f*=(R-d)/(R-inner);\n"
   "  }else{\n"
   "   if(R<=0.0||d>=R)continue;\n"
   "   f=c*B/max(d,0.5)*(1.0-d*d/(R*R));\n"
   "  }\n"
   "  if(dynPar[i].z>-0.999){float s=dot(-l,dynSpot[i].xyz);"
       "f*=clamp((s-dynPar[i].w)/max(dynPar[i].z-dynPar[i].w,0.0001),0.0,1.0);}\n"
   "  f=min(f,255.0)/255.0;\n"
   // (its bumps: the light on the bent surface over that on the flat one)
   "  if(dynUseNormal>0.5)f*=clamp((max(dot(nb,l),0.0)+0.1)/(c+0.1),0.25,2.0);\n"
   "  if(f<0.002)continue;\n"
   // (the point moved off its surface by a shadow map texel or so at its
   // distance, more at a glancing angle: no shadow of a surface on itself)
   "  if(dynShadow[i].x>=0.0||dynShadow[i].w>=0.0)"
        "f*=dyn_shadow(i,p+n*(0.06+d*fract(dynShadow[i].z)*(1.0+2.0*(1.0-c))),n);\n"
   "  sum+=dynCol[i].rgb*f;\n"
   " }\n"
   " return sum;\n"
   "}\n"
   "#endif\n"
   "in vec4 linearColor;\n"
   "in float linearFog;\n"
   "in float linearWeight;\n"
   "in vec2 uv0;\n"
   "in vec2 uv1;\n"
   "uniform sampler2D texture0;\n"
   "uniform sampler2D texture1;\n"
   "uniform float useTexture1;\n"
   "uniform float minLight;\n"
   "uniform float fogEnabled;\n"
   "uniform vec3 fogColor;\n"
   "uniform float alphaTest;\n"
   "uniform float transparentBlack;\n"
   "out vec4 fragmentColor;\n"
   "void main(){\n"
   " float weight=max(linearWeight,0.000001);\n"
   " vec4 texel=texture(texture0,uv0);\n"
   " if(transparentBlack>0.5&&all(equal(texel.rgb,vec3(0.0))))texel.a=0.0;\n"
   " vec4 color=(linearColor/weight)*texel;\n"
   " if(useTexture1>0.5){vec4 light=texture(texture1,uv1);\n"
   "#ifdef DYN_LIGHTS\n"
   "  if(dynEnabled>0.5&&dynCount>0&&worldPos.w>0.99)"
        // (over full, brought down whole, not each colour to full: an orange
        // light near a wall made it white)
        "{vec3 t=light.rgb+dyn_light(worldPos.xyz,uv0);light.rgb=t/max(1.0,max(t.r,max(t.g,t.b)));}\n"
   // (DARK_GL_LIGHTS_DEBUG: 1 the real-time light alone, 2 the lightmap alone)
   "  if(dynDebug>0.5){vec3 dl=(dynEnabled>0.5&&worldPos.w>0.99)?dyn_light(worldPos.xyz,uv0):vec3(0.0);"
        "light.rgb=dynDebug<1.5?dl:texture(texture1,uv1).rgb;color.rgb=vec3(1.0);\n"
   // (3: the first light with models' shadows: where they fall, red)
   "   if(dynDebug>2.5&&dynEnabled>0.5&&worldPos.w>0.99){for(int i=0;i<dynCount;++i)if(dynShadow[i].w>=0.0){"
        "vec3 nn=normalize(cross(dFdx(worldPos.xyz),dFdy(worldPos.xyz)));if(dot(nn,dynCamera-worldPos.xyz)<0.0)nn=-nn;"
        "float dd=length(dynPos[i].xyz-worldPos.xyz);"
        "float s=dyn_shadow(i,worldPos.xyz+nn*(0.06+dd*fract(dynShadow[i].z)*2.0),nn);light.rgb=vec3(1.0,s,s);break;}}}\n"
   "#endif\n"
   "  light.rgb+=minLight*(vec3(1.0)-light.rgb);color*=light;}\n"
   " if(alphaTest>0.5&&texel.a<0.5)discard;\n"
   " if(fogEnabled>0.5)color.rgb=mix(fogColor,color.rgb,"
      "clamp(linearFog/weight,0.0,1.0));\n"
   " fragmentColor=color;\n"
   "}\n";

GLuint compile_shader(GLenum type, const char *source)
{
   GLuint shader = glCreateShader(type);
   const GLchar *parts[] = {shader_preamble(), source};
   glShaderSource(shader, 2, parts, nullptr);
   glCompileShader(shader);
   GLint compiled = GL_FALSE;
   glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
   if (compiled == GL_TRUE)
      return shader;
   GLint length = 0;
   glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
   std::vector<GLchar> log(static_cast<size_t>(std::max(length, 1)));
   glGetShaderInfoLog(shader, static_cast<GLsizei>(log.size()), nullptr,
      log.data());
   fprintf(stderr, "OpenGL shader compilation failed: %s\n", log.data());
   glDeleteShader(shader);
   return 0;
}

// ---------------------------------------------------------------------------
// The real-time lights (as NewDark's hardware renderer has them): the
// animated and moving lights light the world per pixel, with shadows from
// the level's walls in a cube map each, their own light taken out of the
// lightmaps (objlight.c). gl_settings.txt: dynamic_lights (how many at most,
// 0 off), light_shadows (0/1), shadow_size (each cube face, pixels).
// ---- where a frame's time goes (the frame counter on: shown under it, and
// in the log every few seconds) ----------------------------------------------
// the build as shipped (the launcher's launch.sh: THIEF_RT_SHIPPING=1): the
// frame counter shows the frame rate alone, and nothing of where a frame's
// time goes (on the screen or in the log), as the ray tracer's
bool shipping()
{
   static const bool s = [] {
      const char *e = getenv("THIEF_RT_SHIPPING");
      return e && atof(e) != 0.0;
   }();
   return s;
}

namespace perf {
using clk = std::chrono::steady_clock;
enum { kGame, kRender, kShadowCpu, kCanvas, kSwap, kCpuN };
enum { kGpuScene, kGpuShadow, kGpuCanvas, kGpuN };
float g_cpu[kCpuN], g_gpu[kGpuN];   // (ms, averaged)
double g_frameCpu[kCpuN];
double g_shadowPending = 0;   // (the lights are set before the frame begins)
int g_draws = 0, g_drawsShown = 0;
bool g_inFrame = false;
clk::time_point g_swapEnd, g_begin, g_present;
#ifdef GL_TIME_ELAPSED
constexpr int kRing = 4, kQ = 12;
GLuint g_q[kRing][kQ];
int g_qSec[kRing][kQ], g_qN[kRing], g_ring = 0, g_cur = -1;
bool g_qMade = false;
#endif
bool on() { return g_glFps && !shipping(); }
float ms(clk::time_point a, clk::time_point b) { return std::chrono::duration<float, std::milli>(b - a).count(); }
void avg(float &into, float v) { into += (v - into) * 0.05f; }
// the GPU's time from here on is the section's (-1: none)
void gpu(int sec)
{
#ifdef GL_TIME_ELAPSED
   if (!on())
      return;
   if (!g_qMade) {
      glGenQueries(kRing * kQ, &g_q[0][0]);
      g_qMade = true;
   }
   if (g_cur >= 0)
      glEndQuery(GL_TIME_ELAPSED);
   g_cur = -1;
   if (sec < 0 || g_qN[g_ring] >= kQ)
      return;
   glBeginQuery(GL_TIME_ELAPSED, g_q[g_ring][g_qN[g_ring]]);
   g_qSec[g_ring][g_qN[g_ring]++] = sec;
   g_cur = sec;
#else
   (void)sec;
#endif
}
void frame_begin()
{
   if (!on()) {
      g_inFrame = false;
      return;
   }
   const auto now = clk::now();
   for (double &c : g_frameCpu)
      c = 0;
   g_frameCpu[kShadowCpu] = g_shadowPending;
   g_shadowPending = 0;
   if (g_swapEnd.time_since_epoch().count())
      g_frameCpu[kGame] = std::max(0.0, ms(g_swapEnd, now) - g_frameCpu[kShadowCpu]);
   g_begin = now;
   g_draws = 0;
   g_inFrame = true;
   gpu(kGpuScene);
}
void present_begin()
{
   if (!g_inFrame)
      return;
   g_present = clk::now();
   g_frameCpu[kRender] = ms(g_begin, g_present);
   gpu(kGpuCanvas);
}
void log_line();
// (around the swap)
void swap_begin()
{
   if (!g_inFrame)
      return;
   g_frameCpu[kCanvas] = ms(g_present, clk::now());
#ifdef GL_TIME_ELAPSED
   gpu(-1);
   // the oldest frame's answers (3 frames on: had)
   const int old = (g_ring + 1) % kRing;
   float sum[kGpuN] = {};
   bool all = g_qN[old] > 0;
   for (int k = 0; k < g_qN[old]; ++k) {
      GLint ready = 0;
      glGetQueryObjectiv(g_q[old][k], GL_QUERY_RESULT_AVAILABLE, &ready);
      if (!ready) { all = false; break; }
      GLuint64 ns = 0;
      glGetQueryObjectui64v(g_q[old][k], GL_QUERY_RESULT, &ns);
      sum[g_qSec[old][k]] += float(double(ns) / 1.0e6);
   }
   if (all)
      for (int s = 0; s < kGpuN; ++s)
         avg(g_gpu[s], sum[s]);
   g_ring = old;
   g_qN[g_ring] = 0;
#endif
}
void swap_end(clk::time_point before)
{
   if (!g_inFrame)
      return;
   g_swapEnd = clk::now();
   g_frameCpu[kSwap] = ms(before, g_swapEnd);
   for (int s = 0; s < kCpuN; ++s)
      if (g_frameCpu[kGame] < 250.0)
         avg(g_cpu[s], float(g_frameCpu[s]));
   g_drawsShown = g_draws;
   g_inFrame = false;
   log_line();
}
} // namespace perf

namespace dyn {
int &g_max = g_dynMaxSetting;            // the settings
bool &g_shadows = g_dynShadowsSetting;
int &g_shadowSize = g_dynShadowSizeSetting;
constexpr int kMaxLights = 40;   // (the shader's arrays)

GLint uNormal = -1;
GLint uCount = -1, uEnabled = -1, uCamera = -1, uPos = -1, uCol = -1, uSpot = -1, uPar = -1,
      uShadow = -1, uMaps = -1;
int g_count = 0;          // this frame's lights
bool g_active = false;    // lights set this frame

// the level's solid surfaces, by cell
GLuint g_meshBuffer = 0, g_meshArray = 0;
std::vector<int> g_cellFirst;
std::vector<float> g_cellSphere;
int g_meshTriangles = 0;
unsigned g_meshGeneration = 0;

// the shadows: a cube map array of depth, a slot (6 layers) per light
GLuint g_shadowProgram = 0, g_shadowTex = 0, g_shadowFbo = 0;
GLint uCasterPos = -1;
GLint suViewProj = -1, suLight = -1, suFar = -1;
int g_slots = 0, g_slotSize = 0;
struct Slot { int id = -1; unsigned generation = 0; float pos[3] = {0, 0, 0}; float far = 0; int used = 0; };
std::vector<Slot> g_slot;
int g_frame = 0;

// The models that cast shadows (solid ones, their world triangles): drawn
// whole for the lights alone (RenderGLGameDrawShadowObjects), nothing on the
// screen, and kept while each stays where it is -- whether the view shows it
// or not. Into a second cube map array, a slot each for the nearest lights.
bool g_collect = false;      // (capturing: the draws only kept, not drawn)
uint32_t g_curObj = 0;
float g_cam[3] = {0, 0, 0};
// Two poses the same for the models' shadows: within a centimetre and a third
// of a degree (objects resting under physics -- in the pool at Bafford's --
// shifted a millimetre or two every frame, each time their shadows drawn
// again for every light near them)
bool pose_near(const float a[6], const float b[6])
{
   for (int k = 0; k < 3; ++k)
      if (std::fabs(a[k] - b[k]) > 0.03f)
         return false;
   for (int k = 3; k < 6; ++k) {
      float d = std::fabs(a[k] - b[k]);
      d = std::fmod(d, 65536.0f);
      if (std::min(d, 65536.0f - d) > 64.0f)
         return false;
   }
   return true;
}

struct Caster { std::vector<float> tris; float pose[6]; float c[3] = {0, 0, 0}; float r = 0; int frame = 0; };
std::unordered_map<uint32_t, Caster> g_objs;
GLuint g_casterTex = 0, g_casterBuffer = 0, g_casterArray = 0;
constexpr int kCasterSlots = 16;
// The models' maps kept: drawn again only when the light, or a model in its
// reach (moved, captured again), changed -- they were drawn every frame, for
// every light with them.
// (each face's models and their poses, as last drawn: a face no model in it
// moved in kept -- a guard breathing redrew all six of each light near him)
struct CasterSlotState { int id = INT_MIN; float pos[3] = {0, 0, 0}; float far = 0; uint64_t faceSig[6] = {}; bool any = false; };
CasterSlotState g_casterSlots[kCasterSlots];

int g_casterSize = 0;
GLint uCasters = -1;
// each light's models' shadows faded in as it becomes real-time (by its id)
std::unordered_map<int, float> g_fade;
std::chrono::steady_clock::time_point g_lastLights;

const char kShadowVertex[] =
   "layout(location=0) in vec3 position;\n"
   "uniform mat4 viewProj;\n"
   "out vec3 wp;\n"
   "void main(){wp=position;gl_Position=viewProj*vec4(position,1.0);}\n";
const char kShadowFragment[] =
   "in vec3 wp;\n"
   "uniform vec3 lightPos;\n"
   "uniform float far;\n"
   "void main(){gl_FragDepth=clamp(length(wp-lightPos)/far,0.0,1.0);}\n";

GLuint compile(GLenum type, const char *src) { return compile_shader(type, src); }

void init(GLuint scene)
{
   if (!g_dynSupported || !scene)
      return;
   uCount = glGetUniformLocation(scene, "dynCount");
   uEnabled = glGetUniformLocation(scene, "dynEnabled");
   uCamera = glGetUniformLocation(scene, "dynCamera");
   uPos = glGetUniformLocation(scene, "dynPos");
   uCol = glGetUniformLocation(scene, "dynCol");
   uSpot = glGetUniformLocation(scene, "dynSpot");
   uPar = glGetUniformLocation(scene, "dynPar");
   uShadow = glGetUniformLocation(scene, "dynShadow");
   uMaps = glGetUniformLocation(scene, "dynShadowMaps");
   glUseProgram(scene);
   if (uMaps >= 0) glUniform1i(uMaps, 2);
   uCasters = glGetUniformLocation(scene, "dynCasterMaps");
   if (uCasters >= 0) glUniform1i(uCasters, 3);
   uCasterPos = glGetUniformLocation(scene, "dynCasterPos");
   uNormal = glGetUniformLocation(scene, "dynUseNormal");
   if (GLint u = glGetUniformLocation(scene, "dynNormalMap"); u >= 0) glUniform1i(u, 4);
   if (uNormal >= 0) glUniform1f(uNormal, 0.0f);
   if (const char *d = getenv("DARK_GL_LIGHTS_DEBUG"))
      glUniform1f(glGetUniformLocation(scene, "dynDebug"), float(atof(d)));
   if (uCount >= 0) glUniform1i(uCount, 0);
   GLuint vs = compile(GL_VERTEX_SHADER, kShadowVertex), fs = compile(GL_FRAGMENT_SHADER, kShadowFragment);
   if (vs && fs) {
      g_shadowProgram = glCreateProgram();
      glAttachShader(g_shadowProgram, vs);
      glAttachShader(g_shadowProgram, fs);
      glLinkProgram(g_shadowProgram);
      GLint ok = GL_FALSE;
      glGetProgramiv(g_shadowProgram, GL_LINK_STATUS, &ok);
      if (ok != GL_TRUE) {
         glDeleteProgram(g_shadowProgram);
         g_shadowProgram = 0;
      } else {
         suViewProj = glGetUniformLocation(g_shadowProgram, "viewProj");
         suLight = glGetUniformLocation(g_shadowProgram, "lightPos");
         suFar = glGetUniformLocation(g_shadowProgram, "far");
      }
   }
   if (vs) glDeleteShader(vs);
   if (fs) glDeleteShader(fs);
   glGenFramebuffers(1, &g_shadowFbo);
   fprintf(stderr, "OpenGL: real-time lights %s (gl_settings.txt dynamic_lights %d, light_shadows %d, shadow_size %d)\n",
           uCount >= 0 && g_shadowProgram ? "ready" : "not available", g_max, g_shadows ? 1 : 0, g_shadowSize);
}

bool wanted() { return g_dynSupported && uCount >= 0 && g_max > 0 && !g_rt; }

// the shadow maps' storage, for this many lights at this size
void ensure_slots(int slots)
{
   if (slots == g_slots && g_shadowSize == g_slotSize && g_shadowTex)
      return;
   if (!g_shadowTex)
      glGenTextures(1, &g_shadowTex);
   glActiveTexture(GL_TEXTURE2);
   glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, g_shadowTex);
   glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_DEPTH_COMPONENT16, g_shadowSize, g_shadowSize,
                slots * 6, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
   glActiveTexture(GL_TEXTURE0);
   g_slots = slots;
   g_slotSize = g_shadowSize;
   g_slot.assign(size_t(slots), Slot());
}

void mesh(const float *xyz, int triangles, const int *cellFirst, const float *cellSphere, int cells)
{
   if (!g_dynSupported)
      return;
   if (!g_meshBuffer) {
      glGenVertexArrays(1, &g_meshArray);
      glGenBuffers(1, &g_meshBuffer);
   }
   GLint array = 0, buffer = 0;
   glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &array);
   glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
   glBindVertexArray(g_meshArray);
   glBindBuffer(GL_ARRAY_BUFFER, g_meshBuffer);
   glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(size_t(triangles) * 9 * sizeof(float)), xyz, GL_STATIC_DRAW);
   glEnableVertexAttribArray(0);
   glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
   glBindVertexArray(GLuint(array));
   glBindBuffer(GL_ARRAY_BUFFER, GLuint(buffer));
   g_cellFirst.assign(cellFirst, cellFirst + cells + 1);
   g_cellSphere.assign(cellSphere, cellSphere + size_t(cells) * 4);
   g_meshTriangles = triangles;
   ++g_meshGeneration;   // (every shadow drawn again)
   fprintf(stderr, "OpenGL: the level's walls for the lights' shadows: %d triangles in %d cells\n",
           triangles, cells);
}

// column-major 4x4: perspective (90 degrees, square) times look-at
void face_matrix(float out[16], const float eye[3], int face, float nearZ, float farZ)
{
   static const float dirs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
   static const float ups[6][3] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
   const float *f = dirs[face], *u0 = ups[face];
   // s = f x up, u = s x f
   float s[3] = {f[1] * u0[2] - f[2] * u0[1], f[2] * u0[0] - f[0] * u0[2], f[0] * u0[1] - f[1] * u0[0]};
   float u[3] = {s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0]};
   float view[16] = {s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0,
                     -(s[0] * eye[0] + s[1] * eye[1] + s[2] * eye[2]),
                     -(u[0] * eye[0] + u[1] * eye[1] + u[2] * eye[2]),
                     (f[0] * eye[0] + f[1] * eye[1] + f[2] * eye[2]), 1};
   const float a = (farZ + nearZ) / (nearZ - farZ), b = 2.0f * farZ * nearZ / (nearZ - farZ);
   float proj[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, a, -1, 0, 0, b, 0};
   for (int c = 0; c < 4; ++c)
      for (int r = 0; r < 4; ++r) {
         float v = 0;
         for (int k = 0; k < 4; ++k)
            v += proj[k * 4 + r] * view[c * 4 + k];
         out[c * 4 + r] = v;
      }
}

// how far a light reaches (its shadow's far plane)
float reach(const sRenderBackendLight &l)
{
   if (l.radius > 0.0f)
      return l.radius;
   // (no radius: out to where it gives a lightmap less than 2 of 255)
   return std::clamp(l.bright / 2.0f, 10.0f, 80.0f);
}

void ensure_casters()
{
   if (g_casterTex && g_casterSize == g_shadowSize)
      return;
   if (!g_casterTex) {
      glGenTextures(1, &g_casterTex);
      glGenVertexArrays(1, &g_casterArray);
      glGenBuffers(1, &g_casterBuffer);
      GLint array = 0, buffer = 0;
      glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &array);
      glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
      glBindVertexArray(g_casterArray);
      glBindBuffer(GL_ARRAY_BUFFER, g_casterBuffer);
      glEnableVertexAttribArray(0);
      glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
      glBindVertexArray(GLuint(array));
      glBindBuffer(GL_ARRAY_BUFFER, GLuint(buffer));
   }
   glActiveTexture(GL_TEXTURE3);
   glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, g_casterTex);
   glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_DEPTH_COMPONENT16, g_shadowSize, g_shadowSize,
                kCasterSlots * 6, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
   glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
   glActiveTexture(GL_TEXTURE0);
   g_casterSize = g_shadowSize;
   for (CasterSlotState &s : g_casterSlots)
      s = CasterSlotState();
}

// Is a sphere (its centre v from the light, radius r) in a cube face's view
// (90 degrees along +-x, +-y, +-z)? Each face draws only what it sees: the
// six used to draw everything in the light's reach, six times over.
bool in_face(const float v[3], float r, int face)
{
   const int ax = face / 2;
   const float a = (face & 1) ? -v[ax] : v[ax];
   const float o1 = std::fabs(v[(ax + 1) % 3]), o2 = std::fabs(v[(ax + 2) % 3]);
   const float slack = r * 1.4143f;
   return a >= -r && a - o1 >= -slack && a - o2 >= -slack;
}

// the models near a light, into its slot of the models' shadows; false: none
void runs_begin();
void runs_add(GLint first, GLsizei n);
void runs_draw();
// (a frame's redraws of models' maps for models having moved: a guard walking
// through a courtyard was in reach of most of the 16 lights, all of them
// drawn again every frame, 8-10 ms; the rest wait a frame or two, by turns)
int g_casterBudget = 0, g_casterDrawn = 0, g_casterDeferred = 0;
bool draw_casters(const sRenderBackendLight &l, int slot, float farZ)
{
   struct Mine { const Caster *o; float v[3]; int id; };
   static std::vector<Mine> mine;
   static std::vector<float> tris;
   mine.clear();
   for (const auto &e : g_objs) {
      const Caster &o = e.second;
      if (o.tris.empty() || e.first == l.owner)
         continue;
      const float dx = o.c[0] - l.pos[0], dy = o.c[1] - l.pos[1], dz = o.c[2] - l.pos[2];
      const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
      // (out of its reach; or round the light itself: a lamp's, a torch's
      // own fixture, another object than the light's)
      if (d > farZ + o.r || (d < 2.0f && o.r < 2.5f))
         continue;
      mine.push_back({&o, {dx, dy, dz}, int(e.first)});
   }
   CasterSlotState &st = g_casterSlots[slot];
   bool fresh = false;
   if (!(st.id == l.id && st.far == farZ && !memcmp(st.pos, l.pos, sizeof(st.pos)))) {
      fresh = true;
      st.id = l.id;
      st.far = farZ;
      memcpy(st.pos, l.pos, sizeof(st.pos));
      for (uint64_t &f : st.faceSig)
         f = 0;   // (another light, or moved: all six again)
   }
   st.any = !mine.empty();
   if (mine.empty()) {
      for (uint64_t &f : st.faceSig)
         f = 0;
      return false;
   }
   uint64_t sig[6];
   bool need = false;
   for (int face = 0; face < 6; ++face) {
      uint64_t s = 1469598103934665603ull;
      for (const Mine &m : mine)
         if (in_face(m.v, m.o->r, face)) {
            s = (s ^ uint64_t(uint32_t(m.id))) * 1099511628211ull;
            s = (s ^ uint64_t(uint32_t(m.o->frame))) * 1099511628211ull;
            s = (s ^ uint64_t(m.o->tris.size())) * 1099511628211ull;
         }
      sig[face] = s;
      need |= s != st.faceSig[face];
   }
   if (!need)
      return true;
   if (!fresh) {
      if (g_casterBudget <= 0) {
         ++g_casterDeferred;
         return true;   // (its map as it was, a frame longer)
      }
      --g_casterBudget;
   }
   ++g_casterDrawn;
   // one buffer, each model's run of it
   static std::vector<std::pair<GLint, GLsizei>> runs;
   tris.clear();
   runs.clear();
   for (const Mine &m : mine) {
      runs.push_back({GLint(tris.size() / 3), GLsizei(m.o->tris.size() / 3)});
      tris.insert(tris.end(), m.o->tris.begin(), m.o->tris.end());
   }
   glUseProgram(g_shadowProgram);
   glUniform3f(suLight, l.pos[0], l.pos[1], l.pos[2]);
   glUniform1f(suFar, farZ);
   glBindVertexArray(g_casterArray);
   glBindBuffer(GL_ARRAY_BUFFER, g_casterBuffer);
   glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(tris.size() * sizeof(float)), tris.data(), GL_STREAM_DRAW);
   for (int face = 0; face < 6; ++face) {
      if (sig[face] == st.faceSig[face])
         continue;
      st.faceSig[face] = sig[face];
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, g_casterTex, 0, slot * 6 + face);
      glClear(GL_DEPTH_BUFFER_BIT);
      float m[16];
      // (from a foot out: a lamp's own fixture, round its light, casts nothing)
      face_matrix(m, l.pos, face, 1.0f, farZ);
      glUniformMatrix4fv(suViewProj, 1, GL_FALSE, m);
      runs_begin();
      for (size_t k = 0; k < mine.size(); ++k)
         if (in_face(mine[k].v, mine[k].o->r, face))
            runs_add(runs[k].first, runs[k].second);
      runs_draw();
   }
   return true;
}

// Triangles in runs of the bound buffer, joined where they meet, in one call
// (a light's six faces were a call a run: hundreds, the frame's time with
// them going up and down as the lights' shadows were drawn again)
std::vector<GLint> g_runFirst;
std::vector<GLsizei> g_runCount;
void runs_begin()
{
   g_runFirst.clear();
   g_runCount.clear();
}
void runs_add(GLint first, GLsizei n)
{
   if (n <= 0)
      return;
   if (!g_runFirst.empty() && g_runFirst.back() + g_runCount.back() == first)
      g_runCount.back() += n;
   else {
      g_runFirst.push_back(first);
      g_runCount.push_back(n);
   }
}
void runs_draw()
{
   if (g_runFirst.empty())
      return;
#ifdef DARK_OPENGL_ES
   for (size_t k = 0; k < g_runFirst.size(); ++k)
      glDrawArrays(GL_TRIANGLES, g_runFirst[k], g_runCount[k]);
#else
   glMultiDrawArrays(GL_TRIANGLES, g_runFirst.data(), g_runCount.data(), GLsizei(g_runFirst.size()));
#endif
}

void draw_shadow(const sRenderBackendLight &l, int slot, float farZ)
{
   glUseProgram(g_shadowProgram);
   glUniform3f(suLight, l.pos[0], l.pos[1], l.pos[2]);
   glUniform1f(suFar, farZ);
   glBindVertexArray(g_meshArray);
   // the cells near enough
   // (the cells in reach, then for each face those it sees, in runs)
   struct Near { int c; float v[3]; float r; };
   static std::vector<Near> near;
   static std::vector<std::pair<int, int>> runs;
   near.clear();
   const int cells = int(g_cellFirst.size()) - 1;
   for (int c = 0; c < cells; ++c) {
      const float *sp = &g_cellSphere[size_t(c) * 4];
      const float dx = sp[0] - l.pos[0], dy = sp[1] - l.pos[1], dz = sp[2] - l.pos[2];
      if (dx * dx + dy * dy + dz * dz > (farZ + sp[3]) * (farZ + sp[3]))
         continue;
      if (g_cellFirst[size_t(c) + 1] <= g_cellFirst[size_t(c)])
         continue;
      near.push_back({c, {dx, dy, dz}, sp[3]});
   }
   for (int face = 0; face < 6; ++face) {
      runs.clear();
      for (const Near &n : near) {
         if (!in_face(n.v, n.r, face))
            continue;
         const int a = g_cellFirst[size_t(n.c)], b = g_cellFirst[size_t(n.c) + 1];
         if (!runs.empty() && runs.back().second == a)
            runs.back().second = b;
         else
            runs.push_back({a, b});
      }
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, g_shadowTex, 0, slot * 6 + face);
      glClear(GL_DEPTH_BUFFER_BIT);
      float m[16];
      face_matrix(m, l.pos, face, 0.05f, farZ);   // (a wall right behind a swaying flame kept whole)
      glUniformMatrix4fv(suViewProj, 1, GL_FALSE, m);
      runs_begin();
      for (const auto &r : runs)
         runs_add(r.first * 3, (r.second - r.first) * 3);
      runs_draw();
   }
}

void poll_normals();
void lights(const sRenderBackendLight *in, int count)
{
   g_active = false;
   g_count = 0;
   if (!wanted() || uCount < 0)
      return;
   ++g_frame;
   poll_normals();
   count = std::min(count, kMaxLights);
   float pos[kMaxLights * 4], col[kMaxLights * 4], spot[kMaxLights * 4], par[kMaxLights * 4],
         sh[kMaxLights * 4], cpos[kMaxLights * 4];
   // (the walls' shadows always: without them the lights, their own light
   // taken out of the lightmaps, shone through every wall; the setting is
   // the models' shadows)
   const bool shadows = g_shadowProgram && g_meshTriangles > 0;
   GLint program = 0, array = 0, buffer = 0, fbo = 0, view[4];
   GLboolean depthTest = GL_FALSE, blend = GL_FALSE, depthMask = GL_TRUE, colorMask[4];
   GLint depthFunc = GL_LESS;
   const bool casters = shadows && g_shadows && !g_objs.empty();
   // the models kept: gone, or moved since and not drawn again for a while
   // (out of reach), let go. One moving -- a door opening -- is drawn again
   // each frame after the shadows are: kept as it was meanwhile, or its
   // shadow flickered, missing every few frames.
   if ((g_frame & 3) == 0)
      for (auto it = g_objs.begin(); it != g_objs.end();) {
         float pose[6];
         if (!RenderRTGameObjectPose(it->first, pose) ||
             (!pose_near(pose, it->second.pose) && g_frame - it->second.frame > 8))
            it = g_objs.erase(it);
         else
            ++it;
      }
   // the models' shadows of a light that has just become real-time faded in
   const auto now = std::chrono::steady_clock::now();
   const float dt = std::clamp(std::chrono::duration<float>(now - g_lastLights).count(), 0.0f, 0.1f);
   g_lastLights = now;
   std::unordered_map<int, float> fade;
   for (int i = 0; i < count; ++i) {
      auto f = g_fade.find(in[i].id);
      fade[in[i].id] = std::min(1.0f, (f != g_fade.end() ? f->second : 0.0f) + dt * 2.5f);
   }
   g_fade.swap(fade);
   int casterSlot = 0;
   if (shadows) {
      // (enough for the setting's lights and a few moving ones; grown, never
      // shrunk -- made again, every shadow is drawn again)
      // (one for each light and a few more: a light given none shone through
      // every wall -- the lava's and the effects' lights, put before the
      // lamps, took the last of them, and the room went bright a moment)
      ensure_slots(std::max(g_slots, std::min(kMaxLights, std::max(count + 4, g_max + 8))));
      if (casters)
         ensure_casters();
      glGetIntegerv(GL_CURRENT_PROGRAM, &program);
      glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &array);
      glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
      glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
      glGetIntegerv(GL_VIEWPORT, view);
      glGetBooleanv(GL_DEPTH_TEST, &depthTest);
      glGetBooleanv(GL_BLEND, &blend);
      glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
      glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
      glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
      glBindFramebuffer(GL_FRAMEBUFFER, g_shadowFbo);
      glDrawBuffer(GL_NONE);
      glReadBuffer(GL_NONE);
      glViewport(0, 0, g_shadowSize, g_shadowSize);
      glEnable(GL_DEPTH_TEST);
      glDepthFunc(GL_LESS);
      glDepthMask(GL_TRUE);
      glDisable(GL_BLEND);
      glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
      for (Slot &s : g_slot)
         s.used = 0;
   }
   int drawn = 0;
   // flames flicker and sway a little, the nearest few's shadows with them
   static std::vector<sRenderBackendLight> s_live;
   s_live.assign(in, in + count);
   const sRenderBackendLight *base = in;   // (as given: before a flame's sway)
   {
      float t = float(std::fmod(std::chrono::duration<double>(now.time_since_epoch()).count(), 3600.0));
      int swaying = 0, swayers = 0;
      for (const sRenderBackendLight &l : s_live)
         swayers += l.flicker ? 1 : 0;
      swayers = std::min(swayers, 6);
      // (each its own place kept, two of them moved a frame by turns: as
      // many shadows drawn again each frame, not all at once now and then)
      static std::unordered_map<int, std::array<float, 3>> s_sway;
      static int s_turn = 0;
      s_turn = swayers > 0 ? (s_turn + 2) % swayers : 0;
      for (sRenderBackendLight &l : s_live) {
         if (!l.flicker)
            continue;
         auto noise = [&](float speed, int k) {
            const float a = float((l.id * 7919 + k * 104729) % 1000) * 0.0063f;
            const float b = float((l.id * 6151 + k * 7727) % 1000) * 0.0071f;
            return 0.55f * std::sin(t * speed + a) + 0.3f * std::sin(t * speed * 1.93f + b) +
                   0.15f * std::sin(t * speed * 3.71f + a * 1.7f);
         };
         const float k = 1.0f + 0.09f * noise(9.0f, 0);
         for (float &c : l.color)
            c *= k;
         if (swaying < 6 && g_shadows) {
            const int k = swaying++;
            auto it = s_sway.find(l.id);
            if (it == s_sway.end() || (k - s_turn + swayers) % swayers < 2)
               it = s_sway.insert_or_assign(l.id, std::array<float, 3>{0.05f * noise(5.3f, 1), 0.05f * noise(5.9f, 2),
                                                                     0.06f * noise(7.1f, 3)}).first;
            l.pos[0] += it->second[0];
            l.pos[1] += it->second[1];
            l.pos[2] += it->second[2];
         }
      }
      in = s_live.data();
   }
   // Which lights the models' shadows (kCasterSlots of them): those whose
   // light reaches nearest the camera, the ones that had them keeping them
   // (with dynamic_lights 32 the 16 changed hands as the view moved, and the
   // models' shadows of a light went and came back)
   static std::unordered_map<int, bool> s_hadCasters;
   bool wantCasters[kMaxLights] = {};
   if (shadows && casters) {
      std::pair<float, int> rank[kMaxLights];
      for (int i = 0; i < count; ++i) {
         const sRenderBackendLight &b = base[i];
         const float dx = b.pos[0] - g_cam[0], dy = b.pos[1] - g_cam[1], dz = b.pos[2] - g_cam[2];
         float score = std::sqrt(dx * dx + dy * dy + dz * dz) - reach(b);
         if (s_hadCasters.count(b.id))
            score -= 12.0f;
         rank[i] = {score, i};
      }
      std::sort(rank, rank + count);
      for (int k = 0; k < count && k < kCasterSlots; ++k)
         wantCasters[rank[k].second] = true;
   }
   s_hadCasters.clear();
   // each its own slot of the models' maps, kept from frame to frame (so a
   // map kept is still its own)
   int casterSlotOf[kMaxLights];
   for (int i = 0; i < count; ++i)
      casterSlotOf[i] = -1;
   {
      static std::unordered_map<int, int> s_slotOf;
      bool taken[kCasterSlots] = {};
      for (int i = 0; i < count; ++i) {
         const auto it = wantCasters[i] ? s_slotOf.find(in[i].id) : s_slotOf.end();
         if (it != s_slotOf.end() && !taken[it->second]) {
            casterSlotOf[i] = it->second;
            taken[it->second] = true;
         }
      }
      for (int i = 0; i < count; ++i)
         if (wantCasters[i] && casterSlotOf[i] < 0)
            for (int s = 0; s < kCasterSlots; ++s)
               if (!taken[s]) {
                  casterSlotOf[i] = s;
                  taken[s] = true;
                  break;
               }
      s_slotOf.clear();
      for (int i = 0; i < count; ++i)
         if (casterSlotOf[i] >= 0)
            s_slotOf[in[i].id] = casterSlotOf[i];
   }
   // the models' maps first, from a light further on each frame
   bool casterOk[kMaxLights] = {};
   g_casterDrawn = g_casterDeferred = 0;
   if (shadows) {
      static int s_turn = 0;
      g_casterBudget = 4;
      int last = -1;
      for (int k = 0; k < count; ++k) {
         const int i = (k + s_turn) % count;
         if (casterSlotOf[i] < 0)
            continue;
         const int before = g_casterBudget;
         casterOk[i] = draw_casters(base[i], casterSlotOf[i], reach(in[i]) + 1.0f);
         if (g_casterBudget < before)
            last = i;
      }
      if (last >= 0 && count > 0)
         s_turn = (last + 1) % count;
   }
   for (int i = 0; i < count; ++i) {
      const sRenderBackendLight &l = in[i];
      const float farZ = reach(l) + 1.0f;
      pos[i * 4] = l.pos[0]; pos[i * 4 + 1] = l.pos[1]; pos[i * 4 + 2] = l.pos[2]; pos[i * 4 + 3] = l.radius;
      col[i * 4] = l.color[0]; col[i * 4 + 1] = l.color[1]; col[i * 4 + 2] = l.color[2]; col[i * 4 + 3] = l.bright;
      spot[i * 4] = l.dir[0]; spot[i * 4 + 1] = l.dir[1]; spot[i * 4 + 2] = l.dir[2];
      spot[i * 4 + 3] = g_fade[l.id];
      par[i * 4] = float(l.kind); par[i * 4 + 1] = l.inner_radius;
      par[i * 4 + 2] = l.spot_inner; par[i * 4 + 3] = l.spot_outer;
      sh[i * 4] = -1.0f; sh[i * 4 + 1] = farZ; sh[i * 4 + 3] = -1.0f;
      // (a texel's angle; 1 more, a flame's: its shadows' edges softer)
      sh[i * 4 + 2] = (l.flicker ? 1.0f : 0.0f) + 2.5f / float(g_shadowSize);
      cpos[i * 4] = base[i].pos[0]; cpos[i * 4 + 1] = base[i].pos[1]; cpos[i * 4 + 2] = base[i].pos[2];
      cpos[i * 4 + 3] = 0.0f;
      if (!shadows)
         continue;
      // (the models' maps from where the light is before its sway: a torch's
      // bracket, a foot from the flame, went in and out of them, and its
      // shadow over the walls above with it)
      if (casterSlotOf[i] >= 0 && casterOk[i]) {
         sh[i * 4 + 3] = float(casterSlotOf[i]);
         ++casterSlot;
         s_hadCasters[l.id] = true;
      } else
         g_fade[l.id] = 0.0f;   // (its models' shadows fade in when it has them again)
      // its slot: the one it had (still good if it has not moved), else a free one
      int slot = -1;
      for (int s = 0; s < g_slots; ++s)
         if (g_slot[size_t(s)].id == l.id && !g_slot[size_t(s)].used) { slot = s; break; }
      if (slot < 0)
         for (int s = 0; s < g_slots; ++s)
            if (!g_slot[size_t(s)].used) {
               // (the one least likely wanted again: not a light of this frame)
               bool mine = false;
               for (int j = i + 1; j < count && !mine; ++j)
                  mine = in[j].id == g_slot[size_t(s)].id;
               if (!mine) { slot = s; g_slot[size_t(s)].id = -1; break; }
            }
      if (slot < 0) {
         col[i * 4 + 3] = 0.0f;   // (none to be had: not lit at all, rather than through the walls)
         continue;
      }
      Slot &s = g_slot[size_t(slot)];
      s.used = 1;
      const bool same = s.id == l.id && s.generation == g_meshGeneration && !l.moving &&
                        s.pos[0] == l.pos[0] && s.pos[1] == l.pos[1] && s.pos[2] == l.pos[2] && s.far == farZ;
      if (!same) {
         draw_shadow(l, slot, farZ);
         s.id = l.id;
         s.generation = g_meshGeneration;
         s.pos[0] = l.pos[0]; s.pos[1] = l.pos[1]; s.pos[2] = l.pos[2];
         s.far = farZ;
         ++drawn;
      }
      sh[i * 4] = float(slot);
   }
   if (shadows) {
      glBindFramebuffer(GL_FRAMEBUFFER, GLuint(fbo));
      if (fbo == 0) { glDrawBuffer(GL_BACK); glReadBuffer(GL_BACK); }
      glViewport(view[0], view[1], view[2], view[3]);
      if (depthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
      if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
      glDepthMask(depthMask);
      glDepthFunc(GLenum(depthFunc));
      glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
      glBindVertexArray(GLuint(array));
      glBindBuffer(GL_ARRAY_BUFFER, GLuint(buffer));
      glUseProgram(GLuint(program));
   }
   glUseProgram(g_sceneProgram);
   glUniform1i(uCount, count);
   if (count > 0) {
      glUniform4fv(uPos, count, pos);
      glUniform4fv(uCol, count, col);
      glUniform4fv(uSpot, count, spot);
      glUniform4fv(uPar, count, par);
      glUniform4fv(uShadow, count, sh);
      if (uCasterPos >= 0)
         glUniform4fv(uCasterPos, count, cpos);
   }
   if (g_shadowTex) {
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, g_shadowTex);
      glActiveTexture(GL_TEXTURE0);
   }
   if (g_casterTex) {
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, g_casterTex);
      glActiveTexture(GL_TEXTURE0);
   }

   g_count = count;
   g_active = count > 0;
   if (getenv("DARK_GL_LIGHTS_LIST") && (g_frame % 50) == 0)
      for (int i = 0; i < count; ++i)
         fprintf(stderr, "  light %d id %d kind %d at (%.1f %.1f %.1f) bright %.0f colour %.2f %.2f %.2f radius %.1f inner %.1f spot %.2f %.2f shadow %.0f\n",
                 i, in[i].id, in[i].kind, in[i].pos[0], in[i].pos[1], in[i].pos[2], in[i].bright,
                 in[i].color[0], in[i].color[1], in[i].color[2], in[i].radius, in[i].inner_radius,
                 in[i].spot_inner, in[i].spot_outer, sh[i * 4]);
   static int s_logged = -1;
   if ((count != s_logged && (g_frame % 120) == 1 && !shipping()) || (getenv("DARK_GL_LIGHTS_LIST") && g_frame % 50 == 0)) {
      s_logged = count;
      fprintf(stderr, "OpenGL: %d real-time lights, %d shadows drawn this frame; models' shadows for %d of them (%zu models kept)\n",
              count, drawn, casterSlot, g_objs.size());
   }
}

// ---- bump maps ----
std::vector<Texture *> g_matPending;
bool g_normalBound = false;

void texture_made(Texture *t, const void *rgba, int w, int h, int rowBytes)
{
#ifdef DARK_RT
   float illum = 0.0f;
   const std::string source = darkrt::GlMaterialSource(&illum);
   // (a texture with a glow map has its maps under another name: left flat)
   if (!g_dynSupported || !g_dynBumpSetting || g_max <= 0 || source.empty() || illum > 0.0f)
      return;
   t->mat = darkrt::GlMaterialStart(source, rgba, w, h, rowBytes);
   if (t->mat)
      g_matPending.push_back(t);
#else
   (void)t; (void)rgba; (void)w; (void)h; (void)rowBytes;
#endif
}

void texture_gone(Texture *t)
{
#ifdef DARK_RT
   if (t->mat) {
      darkrt::GlMaterialFree(t->mat);
      t->mat = nullptr;
      g_matPending.erase(std::remove(g_matPending.begin(), g_matPending.end(), t), g_matPending.end());
   }
#endif
   if (t->normal) {
      glDeleteTextures(1, &t->normal);
      t->normal = 0;
   }
}

// the bump maps made since: a few a frame into textures
void poll_normals()
{
#ifdef DARK_RT
   int uploads = 0;
   for (size_t i = 0; i < g_matPending.size() && uploads < 6;) {
      Texture *t = g_matPending[i];
      std::vector<uint8_t> n;
      int w = 0, h = 0;
      const int r = darkrt::GlMaterialPoll(t->mat, n, w, h);
      if (r == 0) {
         ++i;
         continue;
      }
      darkrt::GlMaterialFree(t->mat);
      t->mat = nullptr;
      g_matPending.erase(g_matPending.begin() + long(i));
      if (r == 1 && w > 0 && h > 0 && n.size() >= size_t(w) * h * 4) {
         glGenTextures(1, &t->normal);
         glActiveTexture(GL_TEXTURE4);
         glBindTexture(GL_TEXTURE_2D, t->normal);
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, n.data());
         glGenerateMipmap(GL_TEXTURE_2D);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
         glActiveTexture(GL_TEXTURE0);
         g_normalBound = false;
         ++uploads;
      }
   }
#endif
}

// the bump map of the texture a lightmapped draw has (or none)
void bind_normal(Texture *t)
{
   const bool on = g_dynBumpSetting && t && t->normal;
   glUseProgram(g_sceneProgram);
   glUniform1f(uNormal, on ? 1.0f : 0.0f);
   if (on) {
      glActiveTexture(GL_TEXTURE4);
      glBindTexture(GL_TEXTURE_2D, t->normal);
      glActiveTexture(GL_TEXTURE0);
   }
}

// a draw of the view's: its solid triangles kept, for the models' shadows
void collect(const sRenderBackendVertex *v, int count, bool second, int primitive)
{
   if (!g_collect || !g_curObj || second || primitive != kRenderBackendTriangles || count < 3)
      return;
   std::vector<float> &out = g_objs[g_curObj].tris;
   if (g_blendMode != kRenderBackendBlendOpaque && !g_alphaTest)
      return;
   for (int t = 0; t + 2 < count; t += 3) {
      const sRenderBackendVertex *a = &v[t], *b = &v[t + 1], *c = &v[t + 2];
      if (a->wvalid < 0.5f || b->wvalid < 0.5f || c->wvalid < 0.5f)
         continue;
      const float tri[9] = {a->wx, a->wy, a->wz, b->wx, b->wy, b->wz, c->wx, c->wy, c->wz};
      out.insert(out.end(), tri, tri + 9);
   }
}

void object_begin(uint32_t obj, const float pose[6])
{
   g_curObj = obj;
   Caster &o = g_objs[obj];
   o.tris.clear();
   memcpy(o.pose, pose, sizeof(o.pose));
   o.frame = g_frame;
}

void object_end()
{
   if (!g_curObj)
      return;
   Caster &o = g_objs[g_curObj];
   // its bounding sphere
   float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
   for (size_t k = 0; k + 3 <= o.tris.size(); k += 3)
      for (int a = 0; a < 3; ++a) {
         lo[a] = std::min(lo[a], o.tris[k + a]);
         hi[a] = std::max(hi[a], o.tris[k + a]);
      }
   if (!o.tris.empty()) {
      float r2 = 0;
      for (int a = 0; a < 3; ++a) {
         o.c[a] = (lo[a] + hi[a]) * 0.5f;
         r2 += (hi[a] - lo[a]) * (hi[a] - lo[a]) * 0.25f;
      }
      o.r = std::sqrt(r2);
   }
   g_curObj = 0;
}

bool object_cached(uint32_t obj, const float pose[6])
{
   auto it = g_objs.find(obj);
   return it != g_objs.end() && pose_near(it->second.pose, pose);
}

void view_end() {}

void camera(const float pos[3])
{
   g_cam[0] = pos[0]; g_cam[1] = pos[1]; g_cam[2] = pos[2];
   if (uCamera >= 0 && g_sceneProgram) {
      glUseProgram(g_sceneProgram);
      glUniform3f(uCamera, pos[0], pos[1], pos[2]);
   }
}
}   // namespace dyn

bool create_scene_pipeline()
{
   while (glGetError() != GL_NO_ERROR) {}
#ifndef DARK_OPENGL_ES
   {
      // OpenGL 4 (cube map arrays): the real-time lights
      GLint major = 0, minor = 0;
      glGetIntegerv(GL_MAJOR_VERSION, &major);
      glGetIntegerv(GL_MINOR_VERSION, &minor);
#ifdef DARK_RT
      g_dynSupported = major >= 4 && !getenv("DARK_GL_NO_LIGHTS");
#endif
      fprintf(stderr, "OpenGL %d.%d%s\n", major, minor, g_dynSupported ? ": the real-time lights' shaders" : "");
   }
#endif
   GLuint vertexShader = compile_shader(GL_VERTEX_SHADER, kSceneVertexShader);
   GLuint fragmentShader = compile_shader(GL_FRAGMENT_SHADER, kSceneFragmentShader);
   if (!vertexShader || !fragmentShader) {
      if (vertexShader) glDeleteShader(vertexShader);
      if (fragmentShader) glDeleteShader(fragmentShader);
      return false;
   }
   g_sceneProgram = glCreateProgram();
   glAttachShader(g_sceneProgram, vertexShader);
   glAttachShader(g_sceneProgram, fragmentShader);
   glLinkProgram(g_sceneProgram);
   glDeleteShader(vertexShader);
   glDeleteShader(fragmentShader);
   GLint linked = GL_FALSE;
   glGetProgramiv(g_sceneProgram, GL_LINK_STATUS, &linked);
   if (linked != GL_TRUE) {
      GLint length = 0;
      glGetProgramiv(g_sceneProgram, GL_INFO_LOG_LENGTH, &length);
      std::vector<GLchar> log(static_cast<size_t>(std::max(length, 1)));
      glGetProgramInfoLog(g_sceneProgram, static_cast<GLsizei>(log.size()),
         nullptr, log.data());
      fprintf(stderr, "OpenGL shader link failed: %s\n", log.data());
      glDeleteProgram(g_sceneProgram);
      g_sceneProgram = 0;
      return false;
   }

   glUseProgram(g_sceneProgram);
   glUniform1i(glGetUniformLocation(g_sceneProgram, "texture0"), 0);
   glUniform1i(glGetUniformLocation(g_sceneProgram, "texture1"), 1);
   // (the models' buffer, modelbuf: its own unit -- left on unit 0, a
   // buffer sampler beside texture0's 2D one, every draw failed: black)
   if (GLint u = glGetUniformLocation(g_sceneProgram, "mdData"); u >= 0)
      glUniform1i(u, 8);
   g_viewportUniform = glGetUniformLocation(g_sceneProgram, "viewportSize");
   g_useTexture1Uniform = glGetUniformLocation(g_sceneProgram, "useTexture1");
   g_minLightUniform = glGetUniformLocation(g_sceneProgram, "minLight");
   load_gl_settings();
   dyn::init(g_sceneProgram);
   glUseProgram(g_sceneProgram);
   g_fogEnabledUniform = glGetUniformLocation(g_sceneProgram, "fogEnabled");
   g_fogColorUniform = glGetUniformLocation(g_sceneProgram, "fogColor");
   g_alphaTestUniform = glGetUniformLocation(g_sceneProgram, "alphaTest");
   g_transparentBlackUniform = glGetUniformLocation(g_sceneProgram,
      "transparentBlack");

   glGenVertexArrays(1, &g_sceneVertexArray);
   glBindVertexArray(g_sceneVertexArray);
   glGenBuffers(1, &g_sceneBuffer);
   glBindBuffer(GL_ARRAY_BUFFER, g_sceneBuffer);
   const GLsizei stride = sizeof(sRenderBackendVertex);
   const size_t offsets[] = {
      offsetof(sRenderBackendVertex, x), offsetof(sRenderBackendVertex, r),
      offsetof(sRenderBackendVertex, fog), offsetof(sRenderBackendVertex, u0),
      offsetof(sRenderBackendVertex, u1), offsetof(sRenderBackendVertex, wx)};
   const GLint sizes[] = {4, 4, 1, 2, 2, 4};
   for (GLuint i = 0; i < 6; ++i) {
      glEnableVertexAttribArray(i);
      glVertexAttribPointer(i, sizes[i], GL_FLOAT, GL_FALSE, stride,
         reinterpret_cast<const void *>(offsets[i]));
   }
   return g_sceneProgram && g_sceneBuffer && g_sceneVertexArray &&
      glGetError() == GL_NO_ERROR;
}

void destroy_scene_pipeline()
{
   if (g_sceneBuffer) glDeleteBuffers(1, &g_sceneBuffer);
   if (g_sceneVertexArray) glDeleteVertexArrays(1, &g_sceneVertexArray);
   if (g_sceneProgram) glDeleteProgram(g_sceneProgram);
   g_sceneBuffer = g_sceneVertexArray = g_sceneProgram = 0;
}

void viewport(int &x, int &y, int &w, int &h)
{
   x = y = 0; w = g_clientWidth; h = g_clientHeight;
   if (!g_scale) {
      w = std::min(w, g_width);
      h = std::min(h, g_height);
      return;
   }
   // Fit gameplay owns the settled client-sized canvas and fills the output.
   // Fixed gameplay and 2D panels retain their logical aspect ratio.
   if (!(g_fit && g_scene) && g_width > 0 && g_height > 0 &&
       w * g_height != h * g_width) {
      if (w * g_height > h * g_width) { int nw = h * g_width / g_height; x = (w - nw) / 2; w = nw; }
      else { int nh = w * g_height / g_width; y = (h - nh) / 2; h = nh; }
   }
}

uchar key_scan(SDL_Scancode key)
{
   if (key >= SDL_SCANCODE_F1 && key <= SDL_SCANCODE_F10)
      return static_cast<uchar>(0x3b + key - SDL_SCANCODE_F1);
   switch (key) {
   case SDL_SCANCODE_ESCAPE: return 0x01; case SDL_SCANCODE_1: return 0x02; case SDL_SCANCODE_2: return 0x03;
   case SDL_SCANCODE_3: return 0x04; case SDL_SCANCODE_4: return 0x05; case SDL_SCANCODE_5: return 0x06;
   case SDL_SCANCODE_6: return 0x07; case SDL_SCANCODE_7: return 0x08; case SDL_SCANCODE_8: return 0x09;
   case SDL_SCANCODE_9: return 0x0a; case SDL_SCANCODE_0: return 0x0b; case SDL_SCANCODE_MINUS: return 0x0c;
   case SDL_SCANCODE_EQUALS: return 0x0d; case SDL_SCANCODE_BACKSPACE: return 0x0e; case SDL_SCANCODE_TAB: return 0x0f;
   case SDL_SCANCODE_Q: return 0x10; case SDL_SCANCODE_W: return 0x11; case SDL_SCANCODE_E: return 0x12;
   case SDL_SCANCODE_R: return 0x13; case SDL_SCANCODE_T: return 0x14; case SDL_SCANCODE_Y: return 0x15;
   case SDL_SCANCODE_U: return 0x16; case SDL_SCANCODE_I: return 0x17; case SDL_SCANCODE_O: return 0x18;
   case SDL_SCANCODE_P: return 0x19; case SDL_SCANCODE_LEFTBRACKET: return 0x1a; case SDL_SCANCODE_RIGHTBRACKET: return 0x1b;
   case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x1c;
   case SDL_SCANCODE_LCTRL: return KBC_LCTRL; case SDL_SCANCODE_RCTRL: return KBC_RCTRL;
   case SDL_SCANCODE_A: return 0x1e; case SDL_SCANCODE_S: return 0x1f; case SDL_SCANCODE_D: return 0x20;
   case SDL_SCANCODE_F: return 0x21; case SDL_SCANCODE_G: return 0x22; case SDL_SCANCODE_H: return 0x23;
   case SDL_SCANCODE_J: return 0x24; case SDL_SCANCODE_K: return 0x25; case SDL_SCANCODE_L: return 0x26;
   case SDL_SCANCODE_SEMICOLON: return 0x27; case SDL_SCANCODE_APOSTROPHE: return 0x28; case SDL_SCANCODE_GRAVE: return 0x29;
   case SDL_SCANCODE_LSHIFT: return KBC_LSHIFT; case SDL_SCANCODE_BACKSLASH: return 0x2b; case SDL_SCANCODE_Z: return 0x2c;
   case SDL_SCANCODE_X: return 0x2d; case SDL_SCANCODE_C: return 0x2e; case SDL_SCANCODE_V: return 0x2f;
   case SDL_SCANCODE_B: return 0x30; case SDL_SCANCODE_N: return 0x31; case SDL_SCANCODE_M: return 0x32;
   case SDL_SCANCODE_COMMA: return 0x33; case SDL_SCANCODE_PERIOD: return 0x34; case SDL_SCANCODE_SLASH: return 0x35;
   case SDL_SCANCODE_RSHIFT: return KBC_RSHIFT; case SDL_SCANCODE_LALT: return KBC_LALT; case SDL_SCANCODE_RALT: return KBC_RALT;
   case SDL_SCANCODE_SPACE: return 0x39; case SDL_SCANCODE_CAPSLOCK: return KBC_CAPS;
   case SDL_SCANCODE_NUMLOCKCLEAR: return KBC_NUM; case SDL_SCANCODE_SCROLLLOCK: return KBC_SCROLL;
   case SDL_SCANCODE_F11: return 0x57; case SDL_SCANCODE_F12: return 0x58;
   case SDL_SCANCODE_HOME: return 0xc7; case SDL_SCANCODE_UP: return 0xc8; case SDL_SCANCODE_PAGEUP: return 0xc9;
   case SDL_SCANCODE_LEFT: return 0xcb; case SDL_SCANCODE_RIGHT: return 0xcd; case SDL_SCANCODE_END: return 0xcf;
   case SDL_SCANCODE_DOWN: return 0xd0; case SDL_SCANCODE_PAGEDOWN: return 0xd1; case SDL_SCANCODE_INSERT: return 0xd2;
   case SDL_SCANCODE_DELETE: return 0xd3; default: return KBC_NONE;
   }
}

void logical_point(int &x, int &y)
{
   int vx, vy, vw, vh; viewport(vx, vy, vw, vh);
   x = vw ? (x - vx) * g_width / vw : 0;
   y = vh ? (y - vy) * g_height / vh : 0;
   x = std::clamp(x, 0, std::max(g_width - 1, 0));
   y = std::clamp(y, 0, std::max(g_height - 1, 0));
}

void set_swap_interval(int interval);
// Adaptive v-sync: the time from one shown frame to the next, the last 30.
// With v-sync on and most of them a refresh and more late (taking 2), off;
// with it off and nearly all of them inside a refresh (the cap's 16 ms), on
// again -- each change held 2 seconds at least.
void adapt_vsync()
{
   using clock = std::chrono::steady_clock;
   static clock::time_point s_last, s_changed;
   static float s_ms[30];
   static int s_n = 0;
   const auto now = clock::now();
   const float ms = s_last.time_since_epoch().count() ? std::chrono::duration<float, std::milli>(now - s_last).count() : 0.0f;
   s_last = now;
   if (ms <= 0.0f || ms > 250.0f)
      return;   // (a load, a pause)
   s_ms[s_n++ % 30] = ms;
   if (s_n < 30 || now - s_changed < std::chrono::seconds(2))
      return;
   int slow = 0, quick = 0;
   for (float m : s_ms) {
      slow += m > 24.0f;
      quick += m < 17.5f;
   }
   int want = g_adaptiveInterval;
   if (g_adaptiveInterval == 1 && slow >= 10)
      want = 0;
   else if (g_adaptiveInterval == 0 && quick >= 29)
      want = 1;
   if (want != g_adaptiveInterval) {
      g_adaptiveInterval = want;
      set_swap_interval(want);
      s_changed = now;
      s_n = 0;
   }
}

void set_swap_interval(int interval)
{
   if (g_rt) { g_swapInterval = interval; return; }
   if (!g_context || g_swapInterval == interval)
      return;
   // Remember the request even when the compositor cannot provide it.  Some
   // WSLg/X11 configurations reject vsync, and retrying once per rendered
   // frame only floods stderr without changing the result.
   g_swapInterval = interval;
   const unsigned unsupportedBit = interval == 0 ? 1u : interval == 1 ? 2u : 4u;
   if (g_unsupportedSwapIntervals & unsupportedBit) {
      g_swapIntervalApplied = false;
      return;
   }
   if (SDL_GL_SetSwapInterval(interval) != 0) {
      g_unsupportedSwapIntervals |= unsupportedBit;
      g_swapIntervalApplied = false;
      fprintf(stderr, "SDL swap interval %d unavailable: %s\n", interval,
         SDL_GetError());
      return;
   }
   g_swapIntervalApplied = true;
}

void update_relative_mouse()
{
   const bool active = g_relativeMouse && g_focused;
   g_relativeActive = SDL_GetRelativeMouseMode() == SDL_TRUE;
   const bool changed = active != g_relativeActive;
   if (changed) {
      if (SDL_SetRelativeMouseMode(active ? SDL_TRUE : SDL_FALSE) != 0) {
         SDL_SetWindowMouseGrab(g_window, SDL_FALSE);
         fprintf(stderr, "SDL relative pointer lock failed: %s\n", SDL_GetError());
         return;
      }
   }
   g_relativeActive = SDL_GetRelativeMouseMode() == SDL_TRUE;
   if (g_relativeActive != active) {
      fprintf(stderr, "SDL relative pointer lock did not enter the requested state\n");
      return;
   }

   // Relative mode supplies the motion deltas, but WSLg/XWayland can leave
   // its host cursor visible and able to cross the client edge unless the
   // mouse grab and confinement rectangle are also asserted explicitly.
   // Reassert these even when relative mode itself stayed active: focus and
   // compositor transitions can independently drop the grab or cursor state.
   if (SDL_GetWindowMouseGrab(g_window) != (active ? SDL_TRUE : SDL_FALSE))
      SDL_SetWindowMouseGrab(g_window, active ? SDL_TRUE : SDL_FALSE);
   // SDL relative mode owns confinement on native Wayland/X11. Capture and
   // an explicit confinement rectangle are only needed for WSLg's XWayland
   // bridge; applying them on native compositors can suppress relative motion
   // after a menu-to-game transition even though the pointer remains locked.
   if (g_wslPointerWorkaround) {
      SDL_CaptureMouse(active ? SDL_TRUE : SDL_FALSE);
      if (active) {
         SDL_Rect client = {0, 0, std::max(g_clientWidth, 1),
                            std::max(g_clientHeight, 1)};
         const SDL_Rect *current = SDL_GetWindowMouseRect(g_window);
         if (!current || current->x != client.x || current->y != client.y ||
             current->w != client.w || current->h != client.h)
            SDL_SetWindowMouseRect(g_window, &client);
      } else if (SDL_GetWindowMouseRect(g_window)) {
         SDL_SetWindowMouseRect(g_window, nullptr);
      }
   }
   if (g_invisibleCursor && SDL_GetCursor() != g_invisibleCursor)
      SDL_SetCursor(g_invisibleCursor);
   if (SDL_ShowCursor(SDL_QUERY) == SDL_ENABLE)
      SDL_ShowCursor(SDL_DISABLE);

   RenderBackendTrace("mouse-lock requested=%d active=%d focused=%d grabbed=%d",
      g_relativeMouse, g_relativeActive, g_focused,
      SDL_GetWindowMouseGrab(g_window) == SDL_TRUE);
   // Discard any delta accumulated while the compositor was changing pointer
   // mode. Gameplay consumes motion accumulated after the lock transition.
   if (changed) {
      int ignoredX, ignoredY;
      SDL_GetRelativeMouseState(&ignoredX, &ignoredY);
   }
}

// ---------------------------------------------------------------------------
// The OpenGL renderer's settings panel (F10 or Cmd+, in game, as the ray
// tracer's): what applies without the ray tracer. Kept in gl_settings.txt.
extern "C" void SetSimTimePassing(int passing);
extern "C" int IsSimTimePassing(void);
void bind_texture(int level, Texture *texture);
bool draw_vertices(GLenum primitive, const sRenderBackendVertex *vertices, int count, bool second,
                   int width, int height, bool fog, uint32_t fogColor, bool alphaTest,
                   bool transparentBlack);
namespace glpanel {
bool g_open = false;
int g_row = 0;
enum { kShadow, kMinLight, kDynLights, kDynShadows, kDynBump, kFlicker, kScale, kUpscaler, kVsync, kFps, kRows };
Texture *g_font = nullptr, *g_white = nullptr;

std::string settings_path()
{
   const char *home = getenv("HOME");
   return home && *home ?
#if defined(__APPLE__)
      std::string(home) + "/Library/Application Support/Dark Engine Restored/gl_settings.txt"
#else
      std::string(home) + "/.config/dark-engine-restored/gl_settings.txt"
#endif
      : std::string("gl_settings.txt");
}

void save()
{
   if (FILE *w = fopen(settings_path().c_str(), "w")) {
      fprintf(w, "min_light %.2f\nshadow_alert %d\nfps %d\ndynamic_lights %d\nlight_shadows %d\nshadow_size %d\nbump_maps %d\nvsync %d\nrender_scale %.2f\nupscaler %d\nsmooth_flicker %d\n",
              g_minLight, g_PlayerShadowAlert, g_glFps ? 1 : 0, g_dynMaxSetting, g_dynShadowsSetting ? 1 : 0,
              g_dynShadowSizeSetting, g_dynBumpSetting ? 1 : 0, g_vsyncSetting, g_renderScale, g_metalfx ? 1 : 0,
              g_AnimLightSmooth);
      fclose(w);
   }
}

const char *label(int row)
{
   switch (row) {
   case kShadow: return "Guards notice your shadow";
   case kMinLight: return "Unlit corners lifted to";
   case kDynLights: return "Real-time lights";
   case kDynShadows: return "Shadows from objects";
   case kDynBump: return "Bump maps";
   case kFlicker: return "Light flicker";
   case kScale: return "Resolution";
   case kUpscaler: return "  Scaled up by";
   case kVsync: return "V-sync";
   default: return "FPS counter";
   }
}

std::string value(int row)
{
   char b[64];
   switch (row) {
   case kShadow: return g_PlayerShadowAlert ? "On" : "Off (as the game)";
   case kMinLight:
      if (g_minLight <= 0.0f) return "Off (black, as the game)";
      snprintf(b, sizeof(b), "%.0f%% of full light", g_minLight * 100.0f);
      return b;
   case kDynLights:
      if (!g_dynSupported) return "Off (needs OpenGL 4)";
      if (g_dynMaxSetting <= 0) return "Off (lightmaps, as the game)";
      snprintf(b, sizeof(b), "The nearest %d", g_dynMaxSetting);
      return b;
   case kDynShadows: return g_dynShadowsSetting ? "On" : "Off";
   case kDynBump: return g_dynBumpSetting ? "On (real-time lights)" : "Off";
   case kFlicker: return g_AnimLightSmooth ? "Smoothed" : "As the game";
   case kVsync: return g_vsyncSetting == 2 ? "Adaptive" : g_vsyncSetting ? "On" : "Off (unlocked, may tear)";
   case kUpscaler:
#ifdef DARK_GL_METALFX
      if (!GlMetalFXAvailable()) return "Bilinear (MetalFX: not on this Mac)";
      return g_metalfx ? "MetalFX" : "Bilinear";
#else
      return "Bilinear";
#endif
   case kScale: {
      int dw = 0, dh = 0;
      window_drawable_size(dw, dh);
      snprintf(b, sizeof(b), "%.0f%% (%d x %d)", g_renderScale * 100.0f, int(dw * g_renderScale + 0.5f),
               int(dh * g_renderScale + 0.5f));
      return b;
   }
   default: return g_glFps ? "On" : "Off";
   }
}

void change(int row, int dir)
{
   switch (row) {
   case kShadow: g_PlayerShadowAlert = !g_PlayerShadowAlert; break;
   case kMinLight: g_minLight = std::clamp(std::round((g_minLight + 0.02f * dir) * 50.0f) / 50.0f, 0.0f, 0.5f); break;
   case kDynLights: {
      static const int steps[] = {0, 8, 16, 24, 32};
      int at = 0;
      for (int i = 0; i < 5; ++i)
         if (steps[i] <= g_dynMaxSetting) at = i;
      at = (at + (dir > 0 ? 1 : 4)) % 5;
      g_dynMaxSetting = steps[at];
      break;
   }
   case kDynShadows: g_dynShadowsSetting = !g_dynShadowsSetting; break;
   case kDynBump: g_dynBumpSetting = !g_dynBumpSetting; break;
   case kFlicker: g_AnimLightSmooth = !g_AnimLightSmooth; break;
   case kUpscaler:
#ifdef DARK_GL_METALFX
      g_metalfx = !g_metalfx && GlMetalFXAvailable();
#endif
      break;
   case kScale: {
      const int n = int(sizeof(kRenderScales) / sizeof(kRenderScales[0]));
      int at = 0;
      for (int k = 0; k < n; ++k)
         if (std::fabs(kRenderScales[k] - g_renderScale) < std::fabs(kRenderScales[at] - g_renderScale))
            at = k;
      at = std::clamp(at + (dir > 0 ? 1 : -1), 0, n - 1);   // (right: lower, faster)
      g_renderScale = kRenderScales[at];
      break;
   }
   case kVsync:
      g_vsyncSetting = (g_vsyncSetting + (dir > 0 ? 1 : 2)) % 3;
      g_adaptiveInterval = 1;
      if (g_scene) set_swap_interval(scene_interval());
      break;
   default: g_glFps = !g_glFps; break;
   }
   save();
}

void pause(bool open)
{
   static bool s_paused = false;
   static int s_was = 1;
   if (open && !s_paused && g_scene) {
      s_was = IsSimTimePassing();
      SetSimTimePassing(0);
      s_paused = true;
   } else if (!open && s_paused) {
      SetSimTimePassing(s_was);
      s_paused = false;
   }
}

// true: the key was the panel's
bool key(int scancode, int mods, bool down, bool repeat)
{
   const bool toggle = scancode == SDL_SCANCODE_F10 || (scancode == SDL_SCANCODE_COMMA && (mods & KMOD_GUI));
   if (toggle) {
      if (down && !repeat) {
         g_open = !g_open;
         pause(g_open);
      }
      return true;
   }
   if (!g_open || !down)
      return false;
   switch (scancode) {
   case SDL_SCANCODE_ESCAPE:
      g_open = false;
      pause(false);
      break;
   case SDL_SCANCODE_UP: g_row = (g_row + kRows - 1) % kRows; break;
   case SDL_SCANCODE_DOWN: g_row = (g_row + 1) % kRows; break;
   case SDL_SCANCODE_LEFT: change(g_row, -1); break;
   case SDL_SCANCODE_RIGHT:
   case SDL_SCANCODE_RETURN:
   case SDL_SCANCODE_SPACE: change(g_row, 1); break;
   default: break;
   }
   return true;
}

void make_textures()
{
   if (g_font)
      return;
   std::vector<uint8_t> rgba(size_t(rtfont::kWidth) * rtfont::kHeight * 4);
   for (int i = 0; i < rtfont::kWidth * rtfont::kHeight; ++i) {
      const uint8_t b = rtfont::kAlpha4[i / 2];
      const uint8_t a4 = (i & 1) ? (b >> 4) : (b & 15);
      rgba[size_t(i) * 4 + 0] = rgba[size_t(i) * 4 + 1] = rgba[size_t(i) * 4 + 2] = 255;
      rgba[size_t(i) * 4 + 3] = uint8_t(a4 * 17);
   }
   const uint8_t white[4] = {255, 255, 255, 255};
   auto make = [](int w, int h, const void *px) {
      Texture *t = new Texture;
      glGenTextures(1, &t->name);
      t->width = w, t->height = h;
      glBindTexture(GL_TEXTURE_2D, t->name);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      t->wrap = 0, t->smooth = 1;
      return t;
   };
   g_font = make(rtfont::kWidth, rtfont::kHeight, rgba.data());
   g_white = make(1, 1, white);
}

struct Batch {
   std::vector<sRenderBackendVertex> v;
   void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, const float c[4])
   {
      const sRenderBackendVertex q[4] = {
         {x0, y0, 0, 1, c[0], c[1], c[2], c[3], 1, u0, v0, 0, 0},
         {x1, y0, 0, 1, c[0], c[1], c[2], c[3], 1, u1, v0, 0, 0},
         {x1, y1, 0, 1, c[0], c[1], c[2], c[3], 1, u1, v1, 0, 0},
         {x0, y1, 0, 1, c[0], c[1], c[2], c[3], 1, u0, v1, 0, 0}};
      for (int i : {0, 1, 2, 0, 2, 3})
         v.push_back(q[i]);
   }
};

// text at (x, y) (its top left), cells s pixels of the font's
float text(Batch &b, float x, float y, float s, const char *str, const float c[4])
{
   for (; *str; ++str) {
      int ch = (unsigned char)*str;
      if (ch < 32 || ch > 127)
         ch = '?';
      const int i = ch - 32, cx = i % rtfont::kCols, cy = i / rtfont::kCols;
      const float u0 = float(cx * rtfont::kCellW) / rtfont::kWidth, v0 = float(cy * rtfont::kCellH) / rtfont::kHeight;
      const float u1 = float((cx + 1) * rtfont::kCellW) / rtfont::kWidth,
                  v1 = float((cy + 1) * rtfont::kCellH) / rtfont::kHeight;
      if (ch != ' ')
         b.quad(x, y, x + rtfont::kCellW * s, y + rtfont::kCellH * s, u0, v0, u1, v1, c);
      x += rtfont::kCellW * s;
   }
   return x;
}

// The pictures over the view in play (runtime.h's DarkRenderSetHudLayer)
struct Hud {
   Texture *tex = nullptr;
   std::vector<uint8_t> px;
   int pw = 0, ph = 0;
   float x = 0, y = 0, w = 0, h = 0;
   unsigned serial = ~0u;
   bool dirty = false;
   Uint64 touched = 0;
};
Hud g_hud[4];

void draw_hud()
{
   if (!g_scene)
      return;
   int dw, dh;
   window_drawable_size(dw, dh);
   if (dw <= 0 || dh <= 0)
      return;
   const Uint64 now = SDL_GetPerformanceCounter(), freq = SDL_GetPerformanceFrequency();
   bool any = false;
   for (Hud &l : g_hud)
      any = any || (l.touched && double(now - l.touched) / double(freq) <= 0.2 && !l.px.empty());
   if (!any)
      return;
   glViewport(0, 0, dw, dh);
   glDisable(GL_DEPTH_TEST);
   glDepthMask(GL_FALSE);
   glEnable(GL_BLEND);
   glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
   const bool wrap = g_samplerWrap[0], smooth = g_samplerSmooth[0];
   g_samplerWrap[0] = false, g_samplerSmooth[0] = true;
   const float white[4] = {1, 1, 1, 1};
   for (Hud &l : g_hud) {
      if (!l.touched || double(now - l.touched) / double(freq) > 0.2 || l.px.empty())
         continue;
      if (!l.tex) {
         l.tex = new Texture;
         glGenTextures(1, &l.tex->name);
         l.tex->wrap = 0, l.tex->smooth = 1;
         l.dirty = true;
      }
      if (l.dirty) {
         l.dirty = false;
         l.tex->width = l.pw, l.tex->height = l.ph;
         glBindTexture(GL_TEXTURE_2D, l.tex->name);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
         glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, l.pw, l.ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, l.px.data());
      }
      Batch b;
      b.quad(l.x, l.y, l.x + l.w, l.y + l.h, 0, 0, 1, 1, white);
      bind_texture(0, l.tex);
      draw_vertices(GL_TRIANGLES, b.v.data(), int(b.v.size()), false, dw, dh, false, 0, false, false);
   }
   g_samplerWrap[0] = wrap, g_samplerSmooth[0] = smooth;
}

void draw()
{
   static Uint64 s_last = 0;
   static float s_ms = 16.0f;
   draw_hud();
   const Uint64 now = SDL_GetPerformanceCounter();
   if (s_last)
      s_ms += (float(double(now - s_last) * 1000.0 / double(SDL_GetPerformanceFrequency())) - s_ms) * 0.1f;
   s_last = now;
   if (!g_open && !g_glFps)
      return;
   make_textures();
   int dw, dh;
   window_drawable_size(dw, dh);
   if (dw <= 0 || dh <= 0)
      return;
   glViewport(0, 0, dw, dh);
   glDisable(GL_DEPTH_TEST);
   glDepthMask(GL_FALSE);
   glEnable(GL_BLEND);
   glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
   const float s = std::max(1.0f, float(dh) / 1100.0f);
   const float white[4] = {1, 1, 1, 1}, dim[4] = {0.75f, 0.75f, 0.75f, 1}, pick[4] = {1.0f, 0.85f, 0.45f, 1},
               shade[4] = {0, 0, 0, 0.72f};
   Batch bg, fg;
   if (g_glFps) {
      char b[128];
      snprintf(b, sizeof(b), "%3.0f fps  %5.1f ms", 1000.0f / std::max(s_ms, 0.1f), s_ms);
      bg.quad(8 * s, 8 * s, 8 * s + (strlen(b) + 1) * rtfont::kCellW * s, 8 * s + rtfont::kCellH * s * 1.2f, 0, 0, 1, 1, shade);
      text(fg, 14 * s, 10 * s, s, b, white);
      // where the time goes (ms): the game's own work, the 3D view's
      // drawing (the lights' shadows of it), the HUD canvas, the wait in the
      // swap; and the graphics chip's
      if (!shipping()) {
         using namespace perf;
         char l1[128], l2[128];
         snprintf(l1, sizeof(l1), "CPU  game %4.1f  shadows %4.1f  draw %4.1f  hud %4.1f  swap %4.1f  draws %d",
                  g_cpu[kGame], g_cpu[kShadowCpu], g_cpu[kRender], g_cpu[kCanvas], g_cpu[kSwap], g_drawsShown);
         snprintf(l2, sizeof(l2), "GPU  scene %4.1f  shadows %4.1f  hud %4.1f", g_gpu[kGpuScene], g_gpu[kGpuShadow],
                  g_gpu[kGpuCanvas]);
         const float lh = rtfont::kCellH * s * 1.25f;
         const size_t n = std::max(strlen(l1), strlen(l2));
         bg.quad(8 * s, 8 * s + lh, 8 * s + (n + 1) * rtfont::kCellW * s, 8 * s + lh * 3.1f, 0, 0, 1, 1, shade);
         text(fg, 14 * s, 10 * s + lh, s, l1, dim);
         text(fg, 14 * s, 10 * s + lh * 2, s, l2, dim);
      }
   }
   if (g_open) {
      const float lineH = rtfont::kCellH * s * 1.3f, w = 64 * rtfont::kCellW * s;
      const float h = lineH * (kRows + 4);
      const float x0 = (dw - w) * 0.5f, y0 = (dh - h) * 0.5f;
      bg.quad(x0, y0, x0 + w, y0 + h, 0, 0, 1, 1, shade);
      float y = y0 + lineH * 0.5f;
      text(fg, x0 + 20 * s, y, s, "Settings (OpenGL)", white);
      y += lineH * 1.5f;
      for (int r = 0; r < kRows; ++r, y += lineH) {
         const float *c = r == g_row ? pick : dim;
         text(fg, x0 + 20 * s, y, s, r == g_row ? ">" : " ", c);
         text(fg, x0 + 40 * s, y, s, label(r), c);
         text(fg, x0 + w * 0.5f, y, s, value(r).c_str(), c);
      }
      text(fg, x0 + 20 * s, y + lineH * 0.5f, s, "Up/Down: choose   Left/Right: change   F10: close", dim);
   }
   const bool wrap = g_samplerWrap[0], smooth = g_samplerSmooth[0];
   g_samplerWrap[0] = false, g_samplerSmooth[0] = true;
   if (!bg.v.empty()) {
      bind_texture(0, g_white);
      draw_vertices(GL_TRIANGLES, bg.v.data(), int(bg.v.size()), false, dw, dh, false, 0, false, false);
   }
   if (!fg.v.empty()) {
      bind_texture(0, g_font);
      draw_vertices(GL_TRIANGLES, fg.v.data(), int(fg.v.size()), false, dw, dh, false, 0, false, false);
   }
   g_samplerWrap[0] = wrap, g_samplerSmooth[0] = smooth;
}
} // namespace glpanel

#ifdef DARK_RT
extern "C" double g_PortalPartSeconds[6];
extern "C" double g_PortalObjectSeconds;
#endif
extern "C" int g_RendObjProfile;
extern "C" double g_RendObjProfileLight, g_RendObjProfileSecs[3];
extern "C" int g_RendObjProfileCount[3];
extern "C" double g_MdSecs[3];
void perf::log_line()
{
   static clk::time_point s_at;
   static int s_frames = 0;
   ++s_frames;
   const auto now = clk::now();
   if (now - s_at < std::chrono::seconds(3))
      return;
   s_at = now;
#ifdef DARK_RT
   if (!g_rt && s_frames > 0) {
      // where the game's view spends its drawing (portal.c)
      const double k = 1000.0 / s_frames;
      fprintf(stderr, "OpenGL: the game's view (ms per frame): finding the cells %.2f, sorting them and their objects %.2f, "
                      "light maps %.2f, drawing them %.2f (of it the objects %.2f), after them %.2f\n",
              g_PortalPartSeconds[0] * k, g_PortalPartSeconds[1] * k, g_PortalPartSeconds[2] * k,
              g_PortalPartSeconds[3] * k, g_PortalObjectSeconds * k, g_PortalPartSeconds[4] * k);
      for (double &d : g_PortalPartSeconds)
         d = 0;
      g_PortalObjectSeconds = 0;
      g_RendObjProfile = 1;
      fprintf(stderr, "OpenGL: the objects (ms per frame): lighting them %.2f; models %.2f (%.0f), meshes %.2f (%.0f), "
                      "others %.2f (%.0f)\n",
              g_RendObjProfileLight * k, g_RendObjProfileSecs[0] * k, g_RendObjProfileCount[0] / double(s_frames),
              g_RendObjProfileSecs[1] * k, g_RendObjProfileCount[1] / double(s_frames), g_RendObjProfileSecs[2] * k,
              g_RendObjProfileCount[2] / double(s_frames));
      fprintf(stderr, "OpenGL: the md models (ms per frame): transforming %.2f (of it lighting %.2f), drawing %.2f\n",
              g_MdSecs[0] * k, g_MdSecs[1] * k, g_MdSecs[2] * k);
      g_MdSecs[0] = g_MdSecs[1] = g_MdSecs[2] = 0;
      g_RendObjProfileLight = 0;
      for (int q = 0; q < 3; ++q)
         g_RendObjProfileSecs[q] = 0, g_RendObjProfileCount[q] = 0;
   }
#endif
   s_frames = 0;
   int dw = 0, dh = 0;
   window_drawable_size(dw, dh);
   {
      // where, and what kept the game's draws apart (since the last line)
      char where[160];
      PlayerDescribeCamera(where, sizeof(where));
      fprintf(stderr, "OpenGL: %s; %d draws given, apart for: texture %d, lightmap %d, blend %d, depth %d, fog %d, "
                      "alpha test %d, bump %d\n",
              where, batch::g_adds, batch::g_why[0], batch::g_why[1], batch::g_why[2], batch::g_why[3],
              batch::g_why[4], batch::g_why[5], batch::g_why[6]);
      batch::g_adds = 0;
      memset(batch::g_why, 0, sizeof(batch::g_why));
   }
   fprintf(stderr,
           "OpenGL timing (ms): game %.1f, drawing %.1f, lights' shadows %.1f, hud %.1f, swap %.1f; "
           "GPU scene %.1f, shadows %.1f, hud %.1f; models' maps drawn %d, waiting %d; %d draws, %d lights (setting %d, shadows %s, bump %s), "
           "%dx%d at %.0f%%, canvas %dx%d\n",
           g_cpu[kGame], g_cpu[kRender], g_cpu[kShadowCpu], g_cpu[kCanvas], g_cpu[kSwap], g_gpu[kGpuScene],
           g_gpu[kGpuShadow], g_gpu[kGpuCanvas], dyn::g_casterDrawn, dyn::g_casterDeferred, g_drawsShown, dyn::g_count, g_dynMaxSetting,
           g_dynShadowsSetting ? "on" : "off", g_dynBumpSetting ? "on" : "off", dw, dh, g_renderScale * 100.0f,
           g_lastWidth, g_lastHeight);
}

void swap_presented_frame()
{
   batch::flush();
#ifdef DARK_RT
   if (g_rt) {
      if (!g_presentPending) return;
      int dw, dh; window_drawable_size(dw, dh);
      darkrt::Present(dw, dh, g_swapInterval == 1);
      g_presentPending = false;
      return;
   }
#endif
   if (!g_context || !g_presentPending)
      return;
   scene_fbo_end();
   // Automated capture only needs the completed back buffer.  Some headless
   // compositors (notably WSLg during CI-style runs) can block indefinitely
   // in the window-system swap before the editor reaches its first hardware
   // frame.  Keep ordinary interactive presentation unchanged and make the
   // no-swap behavior an explicit test-only opt-in.
   glpanel::draw();
   perf::swap_begin();
   const auto swapAt = perf::clk::now();
   const char *headlessCapture = getenv("DARK_RENDER_CAPTURE_HEADLESS");
   if (headlessCapture && atoi(headlessCapture) != 0)
      glFlush();
   else
      SDL_GL_SwapWindow(g_window);
   perf::swap_end(swapAt);

   // A working swap interval already paces gameplay. The old unconditional
   // post-swap delay occasionally added an extra millisecond (or a full
   // refresh on some compositors), producing visibly uneven camera motion.
   // (in play the game's own frame limit paces it: RenderGLFrameCap)
   if (g_scene) {
      g_lastPresentTicks = 0;
   } else if (g_swapInterval != 1 || !g_swapIntervalApplied) {
      const Uint64 now = SDL_GetTicks64();
      if (g_lastPresentTicks && now - g_lastPresentTicks < 16)
         SDL_Delay(static_cast<Uint32>(16 - (now - g_lastPresentTicks)));
      g_lastPresentTicks = SDL_GetTicks64();
   } else {
      g_lastPresentTicks = 0;
   }
   g_presentPending = false;
   if (g_scene && g_vsyncSetting == 2)
      adapt_vsync();
}

} // namespace

extern "C" int RenderGLFrameCap(void)
{
   if (!g_context || !g_scene || g_rt)
      return 0;
   if (g_vsyncSetting == 0)
      return 240;   // (unlocked, near enough: the game's least step 4 ms)
   SDL_DisplayMode mode{};
   const int display = g_window ? SDL_GetWindowDisplayIndex(g_window) : 0;
   int hz = SDL_GetCurrentDisplayMode(display < 0 ? 0 : display, &mode) == 0 ? mode.refresh_rate : 60;
   if (hz <= 0)
      hz = 60;
   return std::clamp(hz, 60, 240);
}

namespace {

void bind_texture(int level, Texture *texture)
{
   glActiveTexture(GL_TEXTURE0 + level);
   if (texture) {
      glBindTexture(GL_TEXTURE_2D, texture->name);
      if (texture->wrap != g_samplerWrap[level]) {
         texture->wrap = g_samplerWrap[level];
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S,
            texture->wrap ? GL_REPEAT : GL_CLAMP_TO_EDGE);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T,
            texture->wrap ? GL_REPEAT : GL_CLAMP_TO_EDGE);
      }
      if (texture->smooth != g_samplerSmooth[level]) {
         texture->smooth = g_samplerSmooth[level];
         texture->mipFilter = false;
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
            texture->smooth ? GL_LINEAR : GL_NEAREST);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
            texture->smooth ? GL_LINEAR : GL_NEAREST);
      }
   }
   else glBindTexture(GL_TEXTURE_2D, 0);
}

void apply_depth_state()
{
   // Dark uses compare-off/write-on while laying down terrain: that means
   // "always pass and write depth", not "disable the depth buffer".  OpenGL
   // suppresses depth writes when GL_DEPTH_TEST is disabled, regardless of
   // glDepthMask, so keep the test enabled whenever either operation is used.
   if (g_depthCompare || g_depthWrite)
      glEnable(GL_DEPTH_TEST);
   else
      glDisable(GL_DEPTH_TEST);
   glDepthFunc(g_depthCompare ? GL_LEQUAL : GL_ALWAYS);
   glDepthMask(g_depthWrite ? GL_TRUE : GL_FALSE);
}

void apply_blend_state()
{
   if (g_blendMode == kRenderBackendBlendOpaque) {
      glDisable(GL_BLEND);
   } else {
      glEnable(GL_BLEND);
      if (g_blendMode == kRenderBackendBlendMultiply)
         glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ONE, GL_ZERO);
      else if (g_blendMode == kRenderBackendBlendAdd)
         glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ONE);
      else
         glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
            GL_ONE_MINUS_SRC_ALPHA);
   }
}

const void *tight_texture_pixels(int width, int height, const void *pixels,
   int rowBytes, std::vector<uint8_t> &storage)
{
   const int tightRowBytes = width * 4;
   if (rowBytes == tightRowBytes)
      return pixels;
   storage.resize(static_cast<size_t>(tightRowBytes) * height);
   for (int y = 0; y < height; ++y)
      memcpy(storage.data() + static_cast<size_t>(y) * tightRowBytes,
         static_cast<const uint8_t *>(pixels) + static_cast<size_t>(y) * rowBytes,
         tightRowBytes);
   return storage.data();
}

// (the models' draws' uniforms set their way: modelbuf, below)
bool g_modelbufUniformsSet = false;
void modelbuf_uniforms_changed() { g_modelbufUniformsSet = false; }
bool draw_vertices(GLenum primitive, const sRenderBackendVertex *vertices,
   int count, bool second, int width, int height, bool fog, uint32_t fogColor,
   bool alphaTest, bool transparentBlack = false)
{
   if (!g_sceneProgram || !vertices || count <= 0 || width <= 0 || height <= 0)
      return false;
   modelbuf_uniforms_changed();
   glUseProgram(g_sceneProgram);
   glUniform2f(g_viewportUniform, static_cast<float>(width),
      static_cast<float>(height));
   glUniform1f(g_useTexture1Uniform, second ? 1.0f : 0.0f);
   glUniform1f(g_minLightUniform, g_minLight);
   glUniform1f(g_fogEnabledUniform, fog ? 1.0f : 0.0f);
   glUniform3f(g_fogColorUniform, ((fogColor >> 16) & 255) / 255.0f,
      ((fogColor >> 8) & 255) / 255.0f, (fogColor & 255) / 255.0f);
   glUniform1f(g_alphaTestUniform, alphaTest ? 1.0f : 0.0f);
   glUniform1f(g_transparentBlackUniform, transparentBlack ? 1.0f : 0.0f);
   if (dyn::uEnabled >= 0)
      glUniform1f(dyn::uEnabled, second && dyn::g_active ? 1.0f : 0.0f);
   glBindVertexArray(g_sceneVertexArray);
   glBindBuffer(GL_ARRAY_BUFFER, g_sceneBuffer);
   glBufferData(GL_ARRAY_BUFFER,
      static_cast<GLsizeiptr>(static_cast<size_t>(count) * sizeof(*vertices)),
      vertices, GL_STREAM_DRAW);
   glDrawArrays(primitive, 0, count);
   return true;
}

// ---- the game's draws, put together -----------------------------------------
//
// The game draws its world a polygon at a time: a big view (The Tarnished
// Mirror's harbour) was over 10,000 draws a frame, each its own buffer upload
// and uniforms -- 35 ms of the CPU's, the frame rate in the twenties. Draws in
// a row with the same textures and state are one draw now (their order kept:
// the game draws much of its world with the depth test off, painter's order).
// Anything that changes the state, or draws itself, flushes it first.
namespace batch {
struct Key {
   void *t0 = nullptr, *t1 = nullptr, *normal = nullptr;
   bool second = false, fog = false, alpha = false, dynOn = false;
   bool depthCompare = false, depthWrite = false;
   int blend = 0;
   uint32_t fogColor = 0;
   bool operator==(const Key &o) const
   {
      return t0 == o.t0 && t1 == o.t1 && normal == o.normal && second == o.second && fog == o.fog &&
             alpha == o.alpha && dynOn == o.dynOn && fogColor == o.fogColor && blend == o.blend &&
             depthCompare == o.depthCompare && depthWrite == o.depthWrite;
   }
};
Key g_key;
std::vector<sRenderBackendVertex> g_verts;
int g_merged = 0;   // (draws put into others this frame: the counter's)
bool g_off = getenv("DARK_GL_NO_BATCH") != nullptr;

void flush()
{
   if (g_verts.empty())
      return;
   // (the game's blend and depth as they were for these draws -- the game
   // sets them about every polygon, back and forth: they are kept with the
   // draws, not set as it asks)
   {
      const int blend = g_blendMode;
      const bool dc = g_depthCompare, dw = g_depthWrite;
      g_blendMode = g_key.blend;
      g_depthCompare = g_key.depthCompare;
      g_depthWrite = g_key.depthWrite;
      apply_blend_state();
      apply_depth_state();
      g_blendMode = blend;
      g_depthCompare = dc;
      g_depthWrite = dw;
   }
   bind_texture(0, static_cast<Texture *>(g_key.t0));
   bind_texture(1, g_key.second ? static_cast<Texture *>(g_key.t1) : nullptr);
   glActiveTexture(GL_TEXTURE0);
   if (g_key.dynOn)
      dyn::bind_normal(static_cast<Texture *>(g_key.normal));
   ++perf::g_draws;
   draw_vertices(GL_TRIANGLES, g_verts.data(), int(g_verts.size()), g_key.second, g_width, g_height, g_key.fog,
                 g_key.fogColor, g_key.alpha);
   g_verts.clear();
}

// (what parts draws, for the log: textures, lightmaps, blend, depth, fog, alpha test, other)
int g_why[8], g_adds = 0;
void add(const Key &k, const sRenderBackendVertex *v, int count)
{
   ++g_adds;
   if (!g_verts.empty() && !(k == g_key)) {
      g_why[0] += k.t0 != g_key.t0;
      g_why[1] += k.t1 != g_key.t1 || k.second != g_key.second;
      g_why[2] += k.blend != g_key.blend;
      g_why[3] += k.depthCompare != g_key.depthCompare || k.depthWrite != g_key.depthWrite;
      g_why[4] += k.fog != g_key.fog || k.fogColor != g_key.fogColor;
      g_why[5] += k.alpha != g_key.alpha;
      g_why[6] += k.normal != g_key.normal || k.dynOn != g_key.dynOn;
   }
   if (!g_verts.empty() && (!(k == g_key) || g_verts.size() + size_t(count) > 60000))
      flush();
   else if (!g_verts.empty())
      ++g_merged;
   g_key = k;
   g_verts.insert(g_verts.end(), v, v + count);
}
} // namespace batch

void clear_depth()
{
   batch::flush();
   glDepthMask(GL_TRUE);
   glClear(GL_DEPTH_BUFFER_BIT);
   glDepthMask(g_depthWrite ? GL_TRUE : GL_FALSE);
}

void write_u16(FILE *file, uint16_t value)
{
   unsigned char bytes[] = {static_cast<unsigned char>(value), static_cast<unsigned char>(value >> 8)};
   fwrite(bytes, sizeof(bytes), 1, file);
}

void write_u32(FILE *file, uint32_t value)
{
   unsigned char bytes[] = {static_cast<unsigned char>(value), static_cast<unsigned char>(value >> 8),
      static_cast<unsigned char>(value >> 16), static_cast<unsigned char>(value >> 24)};
   fwrite(bytes, sizeof(bytes), 1, file);
}

bool capture_frame(const char *path)
{
   batch::flush();
   int captureWidth = g_clientWidth, captureHeight = g_clientHeight;
   SDL_GL_GetDrawableSize(g_window, &captureWidth, &captureHeight);
#define g_clientWidth captureWidth
#define g_clientHeight captureHeight
   const int rowBytes = (g_clientWidth * 3 + 3) & ~3;
   std::vector<unsigned char> rgba(static_cast<size_t>(g_clientWidth) * g_clientHeight * 4);
   std::vector<unsigned char> row(rowBytes);
   FILE *file = fopen(path, "wb");
   if (!file) return false;
   glReadPixels(0, 0, g_clientWidth, g_clientHeight, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
   write_u16(file, 0x4d42); write_u32(file, 54 + rowBytes * g_clientHeight);
   write_u16(file, 0); write_u16(file, 0); write_u32(file, 54); write_u32(file, 40);
   write_u32(file, g_clientWidth); write_u32(file, g_clientHeight); write_u16(file, 1); write_u16(file, 24);
   write_u32(file, 0); write_u32(file, rowBytes * g_clientHeight);
   write_u32(file, 0); write_u32(file, 0); write_u32(file, 0); write_u32(file, 0);
   for (int y = 0; y < g_clientHeight; ++y) {
      const unsigned char *source = rgba.data() + static_cast<size_t>(y) * g_clientWidth * 4;
      for (int x = 0; x < g_clientWidth; ++x) {
         row[x*3] = source[x*4+2]; row[x*3+1] = source[x*4+1]; row[x*3+2] = source[x*4];
      }
      fwrite(row.data(), row.size(), 1, file);
   }
   fclose(file);
   return true;
#undef g_clientWidth
#undef g_clientHeight
}
}

// (a test run's window: the size it asked for, testdriver.h)
static void test_window_size()
{
   int w, h;
   if (g_window && testdriver::Windowed(w, h)) {
      SDL_SetWindowSize(g_window, w, h);
      SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
   }
}

bool DarkRenderOpen(int width, int height, const char *title)
{
   g_PlatformLoadProgressHook = load_progress;   // (the loading bar, below)
   set_load_thread();
   if (g_context || g_rt) {
      // A logical mode change can replace the display device and its backing
      // pixel vector during an application frame. Do not retain a pointer to
      // the preceding mode's canvas.
      g_deferredPixels = nullptr;
      g_lastPixels = nullptr;
      g_width = width; g_height = height;
      DarkRenderSetTitle(title);
      SDL_GetWindowSize(g_window, &g_clientWidth, &g_clientHeight);
      update_relative_mouse();
      return true;
   }
   // WSLg exposes OpenGL through Mesa's D3D12 Gallium driver.  Its automatic
   // probe can try Zink first and fall back to llvmpipe despite /dev/dxg.
   if (getenv("WSL2_GUI_APPS_ENABLED")) {
      SDL_setenv("GALLIUM_DRIVER", "d3d12", 0);
      SDL_setenv("EGL_LOG_LEVEL", "fatal", 0);
   }
   // Prefer the compositor-native backend when Wayland is available. SDL 2
   // otherwise commonly chooses XWayland, which gives absolute coordinates in
   // a different desktop space under WSLg and some scaled desktops.
   if (getenv("WAYLAND_DISPLAY") && !getenv("SDL_VIDEODRIVER"))
      SDL_setenv("SDL_VIDEODRIVER", "wayland", 0);
   // WSLg's XWayland relative-pointer implementation can continue to draw
   // and move the host pointer even after accepting SDL relative mode. Force
   // SDL's warp implementation there, and explicitly forbid the relative
   // cursor on every backend.
   SDL_SetHint("SDL_MOUSE_RELATIVE_CURSOR_VISIBLE", "0");
   {
      // a test run (testdriver.h): a window its size, that doesn't come to
      // the front and take the keyboard from whoever is at the computer
      int testW, testH;
      if (testdriver::Windowed(testW, testH)) {
         SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
         SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
      }
   }
   SDL_SetHint("SDL_MOUSE_RELATIVE_SCALING", "0");
   g_wslPointerWorkaround = getenv("WSL_DISTRO_NAME") || getenv("WSL_INTEROP");
   if (g_wslPointerWorkaround) {
      SDL_SetHint("SDL_MOUSE_RELATIVE_MODE_WARP", "1");
      // X11 cursor deltas passing through WSLg are substantially smaller
      // than raw device counts. Preserve the normal in-game sensitivity
      // range by compensating at SDL's relative-input boundary. An explicit
      // SDL hint supplied by the user still wins.
      if (!SDL_GetHint("SDL_MOUSE_RELATIVE_SPEED_SCALE"))
         SDL_SetHint("SDL_MOUSE_RELATIVE_SPEED_SCALE", "2.0");
   }
   if (SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
      fprintf(stderr, "SDL video initialization failed: %s\n", SDL_GetError());
      return false;
   }
#ifdef DARK_OPENGL_ES
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
#else
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#ifdef __APPLE__
   SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
#endif
   SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
   SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
#ifdef DARK_RT
   if (darkrt::Wanted()) {
      g_window = SDL_CreateWindow(title ? title : "Dark Engine",
         SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height,
#ifdef __APPLE__
         SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
#else
         SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);   // (RTGL1 makes its Vulkan surface)
#endif
      test_window_size();
      if (g_window && darkrt::Open(g_window)) {
         g_rt = true;
         set_window_icon();
      } else if (g_window) {
         SDL_DestroyWindow(g_window);
         g_window = nullptr;
      }
   }
   if (g_rt) {
      const Uint8 blank[8] = {};
      g_invisibleCursor = SDL_CreateCursor(blank, blank, 8, 8, 0, 0);
      if (g_invisibleCursor) SDL_SetCursor(g_invisibleCursor);
      SDL_ShowCursor(SDL_DISABLE);
      fprintf(stderr, "Video backend: SDL/%s, RTGL1 path tracer\n",
         SDL_GetCurrentVideoDriver());
      g_width = g_clientWidth = width; g_height = g_clientHeight = height;
      SDL_GetWindowSize(g_window, &g_clientWidth, &g_clientHeight);
      g_quit = false; g_resizePending = false;
      g_focused = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
      update_relative_mouse();
      return true;
   }
#endif
   g_window = SDL_CreateWindow(title ? title : "Dark Engine",
      SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height,
      SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
   test_window_size();
   if (g_window) set_window_icon();
   if (g_window) g_context = SDL_GL_CreateContext(g_window);
   if (!g_window || !g_context) {
      fprintf(stderr, "OpenGL: no %s: %s\n", g_window ? "context" : "window", SDL_GetError());
      DarkRenderClose(); return false;
   }
   SDL_GL_MakeCurrent(g_window, g_context);
#if defined(__MINGW32__)
   if (!dark_gl_load()) {
      fprintf(stderr, "OpenGL: the driver lacks OpenGL 3.3\n");
      DarkRenderClose(); return false;
   }
#endif
   // Loading panels force a present for small progress-dial updates.  Do not
   // serialize hundreds of those updates to WSLg's compositor refresh.  The
   // hardware scene enables vsync when gameplay begins.
   set_swap_interval(0);
   const Uint8 blankCursor[8] = {};
   g_invisibleCursor = SDL_CreateCursor(blankCursor, blankCursor, 8, 8, 0, 0);
   if (g_invisibleCursor)
      SDL_SetCursor(g_invisibleCursor);
   SDL_ShowCursor(SDL_DISABLE);
#ifdef __APPLE__
   fprintf(stderr, "macOS video backend: SDL/%s, %s\n", SDL_GetCurrentVideoDriver(),
      reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
#else
   fprintf(stderr, "Video backend: SDL/%s, %s\n", SDL_GetCurrentVideoDriver(),
      reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
#endif
   g_width = g_clientWidth = width; g_height = g_clientHeight = height;
   g_quit = false; g_resizePending = false;
   g_focused = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
   update_relative_mouse();
   if (!create_scene_pipeline()) { DarkRenderClose(); return false; }
   glGenTextures(1, &g_overlayTexture);
   glDisable(GL_CULL_FACE);
   const char *tracePath = getenv("DARK_RENDER_TRACE");
   if (!g_trace && tracePath && *tracePath) g_trace = fopen(tracePath, "w");
   return true;
}

void DarkRenderClose(void)
{
   if (g_context) {
      SDL_GL_MakeCurrent(g_window, g_context);
      if (g_overlayTexture) glDeleteTextures(1, &g_overlayTexture);
      destroy_scene_pipeline();
   }
   if (g_context) SDL_GL_DeleteContext(g_context);
#ifdef DARK_RT
   if (g_rt) darkrt::Close();
   g_rt = false;
#endif
   if (g_window) SDL_DestroyWindow(g_window);
   if (g_invisibleCursor) {
      SDL_SetCursor(SDL_GetDefaultCursor());
      SDL_FreeCursor(g_invisibleCursor);
   }
   g_window = nullptr; g_context = nullptr; g_overlayTexture = 0;
   g_invisibleCursor = nullptr;
   g_overlayWidth = g_overlayHeight = g_overlayStorage = 0;
   g_relativeActive = false;
   g_wslPointerWorkaround = false;
   g_pointerWarpWarningPrinted = false;
   g_swapInterval = -1;
   g_swapIntervalApplied = false;
   g_unsupportedSwapIntervals = 0;
   g_applicationFrameDepth = 0;
   g_presentPending = false;
   g_resizePending = false;
   g_deferredPixels = nullptr;
   g_lastPixels = nullptr;
   g_PlatformLoadProgressHook = nullptr;
   load_finish();
   SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
   if (g_trace) { fclose(g_trace); g_trace = nullptr; }
}

bool DarkRenderSetFullscreen(bool enabled)
{
   if (!g_window) return false;
   int testW, testH;
   if (testdriver::Windowed(testW, testH))
      enabled = false;   // (a test run: its window, as it was asked for)
   const bool current = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN) != 0;
   if (current != enabled) {
      const Uint32 flags = enabled ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0;
      if (SDL_SetWindowFullscreen(g_window, flags) != 0) {
         fprintf(stderr, "SDL fullscreen change failed: %s\n", SDL_GetError());
         return false;
      }
   }
   SDL_GetWindowSize(g_window, &g_clientWidth, &g_clientHeight);
   RenderBackendTrace("sdl-window requested-fullscreen=%d actual-fullscreen=%d client=%dx%d",
      enabled, !!(SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN),
      g_clientWidth, g_clientHeight);
   return true;
}

bool DarkRenderPumpEvents(void)
{
   if (!g_window) return false;
   testdriver::Tick(g_window);
   SDL_Event event;
   bool haveMotion = false;
   int motionX = 0, motionY = 0;
   int relativeX = 0, relativeY = 0;
   const auto flushMotion = [&]() {
      if (!haveMotion)
         return;
      logical_point(motionX, motionY);
      DarkInputMouse(static_cast<short>(motionX), static_cast<short>(motionY),
         MOUSE_MOTION, g_buttons, 0);
      haveMotion = false;
      motionX = motionY = 0;
   };
   while (SDL_PollEvent(&event)) {
      // (the Remastered menus, when up, take the input first)
      if (g_uiEventHook && event.type != SDL_QUIT && event.type != SDL_WINDOWEVENT && g_uiEventHook(&event))
         continue;
      if (event.type == SDL_MOUSEMOTION) {
         if (g_relativeActive) {
            relativeX += event.motion.xrel;
            relativeY += event.motion.yrel;
         } else {
            haveMotion = true;
            motionX = event.motion.x;
            motionY = event.motion.y;
         }
         continue;
      }
      flushMotion();
      if (event.type == SDL_QUIT) g_quit = true;
      else if (event.type == SDL_WINDOWEVENT) {
         if (event.window.event == SDL_WINDOWEVENT_CLOSE) g_quit = true;
         else if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
            g_clientWidth = event.window.data1; g_clientHeight = event.window.data2;
            g_resizePending = true;
         } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
            g_focused = true; update_relative_mouse();
            if (g_focusHook) g_focusHook(true);
            fprintf(stderr, "SDL: window focus gained (%.1f s)\n", SDL_GetTicks() / 1000.0);
         } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            g_focused = false; update_relative_mouse();
            if (g_focusHook) g_focusHook(false);
            fprintf(stderr, "SDL: window focus lost (%.1f s)\n", SDL_GetTicks() / 1000.0);
         }
      } else if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
#if defined(DARK_RT)
         if (g_rt && darkrt::HandleKey(event.key.keysym.scancode, event.key.keysym.mod,
                                       event.type == SDL_KEYDOWN, event.key.repeat != 0))
            continue;
#endif
         if (!g_rt && glpanel::key(event.key.keysym.scancode, event.key.keysym.mod,
                                   event.type == SDL_KEYDOWN, event.key.repeat != 0))
            continue;
         uchar scan = key_scan(event.key.keysym.scancode);
         if (scan != KBC_NONE && !event.key.repeat) {
            DarkInputKey(scan, event.type == SDL_KEYDOWN);
            if (event.key.keysym.scancode < SDL_NUM_SCANCODES)
               g_keysDown[event.key.keysym.scancode] = event.type == SDL_KEYDOWN;
         }
      } else if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
         int logical = event.button.button == SDL_BUTTON_LEFT ? 0 :
            event.button.button == SDL_BUTTON_RIGHT ? 1 :
            event.button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
         if (logical >= 0) {
            const bool down = event.type == SDL_MOUSEBUTTONDOWN;
            const uchar bit = static_cast<uchar>(1 << logical);
            if (down) g_buttons |= bit; else g_buttons &= ~bit;
            const uchar type = static_cast<uchar>(1 << (1 + 2 * logical + !down));
            int x = g_relativeActive ? g_width / 2 : event.button.x;
            int y = g_relativeActive ? g_height / 2 : event.button.y;
            if (!g_relativeActive) logical_point(x, y);
            DarkInputMouse(static_cast<short>(x), static_cast<short>(y), type, g_buttons, 0);
         }
      } else if (event.type == SDL_MOUSEWHEEL) {
         int x = g_width / 2, y = g_height / 2;
         if (!g_relativeActive) {
            SDL_GetMouseState(&x, &y); logical_point(x, y);
         }
         int direction = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1;
         int wheel = std::clamp(event.wheel.y * direction, -127, 127);
         if (wheel)
            DarkInputMouse(static_cast<short>(x), static_cast<short>(y),
               MOUSE_WHEEL, g_buttons, static_cast<char>(wheel));
      }
   }
   flushMotion();
   // A key the game still holds down that is up: its release never reached
   // the game (lost in a stall, or to the window losing focus) -- the
   // character walked on by itself and the keys seemed not to answer.
   if (const Uint8 *state = SDL_GetKeyboardState(nullptr))
      for (int sc = 0; sc < SDL_NUM_SCANCODES; ++sc)
         if (g_keysDown[sc] && !state[sc]) {
            g_keysDown[sc] = false;
            const uchar scan = key_scan(static_cast<SDL_Scancode>(sc));
            if (scan != KBC_NONE)
               DarkInputKey(scan, 0);
            fprintf(stderr, "SDL: key %s held by the game but up: released (%.1f s)\n",
                    SDL_GetScancodeName(static_cast<SDL_Scancode>(sc)), SDL_GetTicks() / 1000.0);
         }
   if (g_relativeActive && (relativeX || relativeY)) {
      DarkInputMouseRelative(relativeX, relativeY, g_buttons);
   }
   // Compositors may revoke relative mode while a menu or focus transition is
   // in progress. Reconcile the requested gameplay mode with SDL's actual
   // state after all pending window events have been handled.
   update_relative_mouse();
   if (g_relativeActive && g_wslPointerWorkaround) {
      int mouseX, mouseY, windowX, windowY;
      SDL_GetGlobalMouseState(&mouseX, &mouseY);
      SDL_GetWindowPosition(g_window, &windowX, &windowY);
      const int edge = 8;
      if (mouseX <= windowX + edge || mouseY <= windowY + edge ||
          mouseX >= windowX + g_clientWidth - edge ||
          mouseY >= windowY + g_clientHeight - edge) {
         if (SDL_WarpMouseGlobal(windowX + g_clientWidth / 2,
                                 windowY + g_clientHeight / 2) != 0 &&
             !g_pointerWarpWarningPrinted) {
            fprintf(stderr, "SDL WSL pointer recenter unavailable: %s\n",
               SDL_GetError());
            g_pointerWarpWarningPrinted = true;
         }
      }
   }
   return g_quit;
}

bool DarkRenderTakeResize(int *width, int *height)
{
   if (!g_resizePending)
      return false;
   if (width)
      *width = g_clientWidth;
   if (height)
      *height = g_clientHeight;
   g_resizePending = false;
   return true;
}

bool DarkRenderPumpMovieEvents(void)
{
   if (!g_window)
      return true;
   testdriver::Tick(g_window);
   SDL_Event event;
   bool stop = false;
   while (SDL_PollEvent(&event)) {
      if (event.type == SDL_QUIT) {
         g_quit = true;
         stop = true;
      } else if (event.type == SDL_KEYDOWN ||
                 event.type == SDL_MOUSEBUTTONDOWN ||
                 event.type == SDL_CONTROLLERBUTTONDOWN) {
         stop = true;
      } else if (event.type == SDL_WINDOWEVENT) {
         if (event.window.event == SDL_WINDOWEVENT_CLOSE) {
            g_quit = true;
            stop = true;
         } else if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
            g_clientWidth = event.window.data1;
            g_clientHeight = event.window.data2;
         } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
            g_focused = true;
            if (g_focusHook) g_focusHook(true);
         } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            g_focused = false;
            if (g_focusHook) g_focusHook(false);
         }
      }
   }
   return stop;
}

void DarkRenderBeginApplicationFrame(void)
{
   // Cursor save-under drawing can request several legacy FlushRect calls
   // while input is being pumped. Keep those updates in the back buffer and
   // expose only the completed engine frame.
   if (g_applicationFrameDepth == 0 && g_presentPending)
      swap_presented_frame();
   ++g_applicationFrameDepth;
}

void DarkRenderEndApplicationFrame(void)
{
   if (g_applicationFrameDepth > 0)
      --g_applicationFrameDepth;
   if (g_applicationFrameDepth == 0 && g_deferredPixels) {
      const void *pixels = g_deferredPixels;
      const uint8_t *palette = g_deferredPalette;
      const int width = g_deferredWidth;
      const int height = g_deferredHeight;
      const int rowBytes = g_deferredRowBytes;
      const int depth = g_deferredDepth;
      g_deferredPixels = nullptr;
      present_legacy_frame(pixels, width, height, rowBytes, depth, palette);
   }
   if (g_applicationFrameDepth == 0)
      swap_presented_frame();
}

void DarkRenderSetTitle(const char *title) { if (g_window) SDL_SetWindowTitle(g_window, title ? title : "Dark Engine"); }
void DarkRenderShowCursor(bool) { SDL_ShowCursor(SDL_DISABLE); }

void DarkRenderSetMousePosition(int x, int y)
{
   if (!g_window || g_width <= 0 || g_height <= 0 || g_relativeActive) return;
   int vx, vy, vw, vh; viewport(vx, vy, vw, vh);
   const int targetX = vx + x * vw / g_width;
   const int targetY = vy + y * vh / g_height;
   SDL_WarpMouseInWindow(g_window, targetX, targetY);
}

void DarkRenderSetRelativeMouse(bool enabled)
{
   g_relativeMouse = enabled;
   update_relative_mouse();
}

static void present_legacy_frame(const void *pixels, int width, int height,
   int rowBytes, int depth, const uint8_t *palette)
{
   batch::flush();
   if (g_uiFrame && !g_scene) {
      // the Remastered menus' picture, not the classic canvas under it
      if (pixels) {
         g_lastPixels = pixels; g_lastPalette = palette; g_lastWidth = width;
         g_lastHeight = height; g_lastRowBytes = rowBytes; g_lastDepth = depth;
      }
      DarkRenderPresentMovieFrame(g_uiFrame, g_uiFrameW, g_uiFrameH, g_uiFrameW * 4);
      g_presentPending = false;
      return;
   }
   if (pixels) {
      g_lastPixels = pixels; g_lastPalette = palette; g_lastWidth = width;
      g_lastHeight = height; g_lastRowBytes = rowBytes; g_lastDepth = depth;
   }
#ifdef DARK_RT
   if (g_rt) {
      if (!pixels) return;
      darkrt::SetCanvas(pixels, width, height, rowBytes, depth, palette, g_scene,
         rt_viewport_rect());
      if (g_scene && g_presentedGeneration != g_sceneGeneration) {
         g_presentedGeneration = g_sceneGeneration; ++g_hardwareFrameCount;
         load_finish();   // (the world is up: no bar over it from late reads)
      }
      g_presentPending = true;
      return;
   }
#endif
   if (!g_context || !pixels) return; SDL_GL_MakeCurrent(g_window, g_context);
   if (g_scene)
      perf::present_begin();
   scene_fbo_end();   // (the 3D view up onto the screen, under the canvas)
   int vx, vy, vw, vh; viewport(vx, vy, vw, vh);
   if (!g_scene) {
      // Logical mode changes may alter the aspect-fitted viewport. Clear the
      // whole output so the previously presented menu cannot remain visible
      // in newly exposed bars around the rebuilt canvas.
      set_gl_viewport(0, 0, g_clientWidth, g_clientHeight);
      glClearColor(0, 0, 0, 1);
      glClear(GL_COLOR_BUFFER_BIT);
   }
   set_gl_viewport(vx, vy, vw, vh);
   glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, g_overlayTexture);
   glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, 0);
   glActiveTexture(GL_TEXTURE0);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   if (depth == 16) {
      // The legacy canvas is already tightly packed RGB565. Upload it in its
      // native format and let the fragment shader apply Dark's index-zero
      // gameplay transparency key. Expanding a native-resolution Android
      // canvas to RGBA on the CPU consumed most of an entire core.
      glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
      glPixelStorei(GL_UNPACK_ROW_LENGTH, rowBytes / 2);
      if (width != g_overlayWidth || height != g_overlayHeight ||
          g_overlayStorage != 16) {
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB565, width, height, 0,
            GL_RGB, GL_UNSIGNED_SHORT_5_6_5, pixels);
         g_overlayWidth = width; g_overlayHeight = height;
         g_overlayStorage = 16;
      } else {
         glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height,
            GL_RGB, GL_UNSIGNED_SHORT_5_6_5, pixels);
      }
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   } else {
      g_overlay.resize(static_cast<size_t>(width) * height);
      for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
         uint8_t r, g, b; uint32_t raw;
         if (depth == 8) { raw = static_cast<const uint8_t *>(pixels)[y * rowBytes + x]; r = palette[raw*3]; g = palette[raw*3+1]; b = palette[raw*3+2]; }
         else { raw = reinterpret_cast<const uint16_t *>(static_cast<const uint8_t *>(pixels) + y * rowBytes)[x];
            r = ((raw >> 10) & 31) * 255 / 31; g = ((raw >> 5) & 31) * 255 / 31; b = (raw & 31) * 255 / 31; }
         uint8_t a = g_scene && raw == 0 ? 0 : 255; g_overlay[static_cast<size_t>(y)*width+x] = r | (g<<8) | (b<<16) | (a<<24);
      }
      if (width != g_overlayWidth || height != g_overlayHeight ||
          g_overlayStorage != 32) {
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
            GL_RGBA, GL_UNSIGNED_BYTE, g_overlay.data());
         g_overlayWidth = width; g_overlayHeight = height;
         g_overlayStorage = 32;
      } else {
         glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height,
            GL_RGBA, GL_UNSIGNED_BYTE, g_overlay.data());
      }
   }
   glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE);
   glEnable(GL_BLEND);
   glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
      GL_ONE_MINUS_SRC_ALPHA);
   const float w = static_cast<float>(width), h = static_cast<float>(height);
   const sRenderBackendVertex quad[] = {
      {0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0},
      {w, 0, 0, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0},
      {w, h, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0},
      {0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0},
      {w, h, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0},
      {0, h, 0, 1, 1, 1, 1, 1, 1, 0, 1, 0, 0}};
   draw_vertices(GL_TRIANGLES, quad, 6, false, width, height, false, 0,
      false, g_scene && depth == 16);
   if (g_scene && g_presentedGeneration != g_sceneGeneration) {
      g_presentedGeneration = g_sceneGeneration; ++g_hardwareFrameCount;
      // The world is up: the load is over. Images read in the first seconds
      // of play (objects' textures met late) used to carry it on, and the
      // bar was put up again over the last loading-screen canvas: a flicker.
      load_finish();
      const char *path = getenv("DARK_RENDER_CAPTURE");
      const char *frameText = getenv("DARK_RENDER_CAPTURE_FRAME");
      int frame = frameText ? std::max(atoi(frameText), 1) : 1;
      // DARK_RENDER_CAPTURE_COUNT=n: n frames in a row from that one, each to
      // the path with -1, -2 ... before its extension (catching a flicker)
      const char *countText = getenv("DARK_RENDER_CAPTURE_COUNT");
      const int count = countText ? std::max(atoi(countText), 1) : 1;
      if (!g_captureComplete && path && *path && g_hardwareFrameCount >= static_cast<unsigned>(frame)) {
         if (count <= 1) {
            char where[128];
            g_captureComplete = capture_frame(path);
            PlayerDescribeCamera(where, sizeof(where));
            fprintf(stderr, "OpenGL: picture taken (%s)\n", where);
         }
         else {
            static int taken = 0;
            std::string one(path);
            const size_t dot = one.rfind('.');
            const std::string tag = "-" + std::to_string(++taken);
            one.insert(dot == std::string::npos ? one.size() : dot, tag);
            capture_frame(one.c_str());
            {
               char where[128];
               PlayerDescribeCamera(where, sizeof(where));
               fprintf(stderr, "OpenGL: picture %d (%s)\n", taken, where);
            }
            if (taken >= count)
               g_captureComplete = 1;
         }
         // DARK_RENDER_CAPTURE_QUIT=1: the game closes once its pictures are
         // taken (a test script's runs one after another)
         const char *quit = getenv("DARK_RENDER_CAPTURE_QUIT");
         if (g_captureComplete && quit && atoi(quit) != 0) {
            fprintf(stderr, "OpenGL: pictures taken; closing (DARK_RENDER_CAPTURE_QUIT)\n");
            fflush(nullptr);
            _exit(0);
         }
      }
   }
   g_presentPending = true;
}

// ---- the loading bar -------------------------------------------------------
// While a mission or a saved game loads, the engine runs for seconds without
// presenting (its screen updates wait for the end of the application frame
// the load runs in): the window looked frozen and macOS called it not
// responding. PlatformLoadProgress, called through the load, pumps the
// window's events and, a few times a second, puts the last screen up again
// with a bar along its foot. The bar moves with the time the last load took
// (remembered between runs), easing toward the end, so it never stops.
namespace {
using LoadClock = std::chrono::steady_clock;
LoadClock::time_point g_loadStart, g_loadLast, g_loadDrawn;
bool g_loadActive = false;
std::thread::id g_loadThread;   // the window's (set when it opens)
double g_loadExpected = 0;   // seconds; 0 not read yet
std::vector<uint8_t> g_loadCanvas;

std::string load_time_path()
{
   const char *home = getenv("HOME");
   if (!home || !*home)
      return "load_time.txt";
#if defined(__APPLE__)
   return std::string(home) + "/Library/Application Support/Dark Engine Restored/load_time.txt";
#else
   return std::string(home) + "/.config/dark-engine-restored/load_time.txt";
#endif
}

void load_finish()
{
   if (!g_loadActive)
      return;
   g_loadActive = false;
   const double took = std::chrono::duration<double>(g_loadLast - g_loadStart).count();
   if (took < 1.0)
      return;
   // a running average: one slow first load (caches cold) does not stick
   g_loadExpected = g_loadExpected > 0 ? 0.5 * g_loadExpected + 0.5 * took : took;
   if (FILE *f = fopen(load_time_path().c_str(), "w")) {
      fprintf(f, "%.2f\n", g_loadExpected);
      fclose(f);
   }
}

uint8_t nearest_index(const uint8_t *pal, int r, int g, int b)
{
   int best = 0, bestD = 1 << 30;
   for (int i = 1; i < 256; ++i) {
      const int dr = pal[i * 3] - r, dg = pal[i * 3 + 1] - g, db = pal[i * 3 + 2] - b;
      const int d = dr * dr + dg * dg + db * db;
      if (d < bestD) { bestD = d; best = i; }
   }
   return uint8_t(best);
}

void draw_load_bar(float fraction)
{
   if (g_uiFrame) {
      // The Remastered menus' own loading page (its percentage) -- no bar.
      // (The path tracer shows that picture itself: a Present after it put
      // back the empty, grey world it has before a mission is up.)
      const bool scene = g_scene;
      g_scene = false;
      // (it swaps itself: a second swap here put up the buffer before it --
      // the loading page and the menu's last picture by turns, the frame
      // counter drawn over the stale one: flickering through the load)
      if (DarkRenderPresentMovieFrame(g_uiFrame, g_uiFrameW, g_uiFrameH, g_uiFrameW * 4))
         g_presentPending = false;
      g_scene = scene;
      return;
   }
   scene_fbo_end();
   const bool deferred = g_deferredPixels != nullptr;
   const void *src = deferred ? g_deferredPixels : g_lastPixels;
   if (!src)
      return;
   const int w = deferred ? g_deferredWidth : g_lastWidth;
   const int h = deferred ? g_deferredHeight : g_lastHeight;
   const int rowBytes = deferred ? g_deferredRowBytes : g_lastRowBytes;
   const int depth = deferred ? g_deferredDepth : g_lastDepth;
   const uint8_t *pal = deferred ? g_deferredPalette : g_lastPalette;
   if (w <= 0 || h <= 0 || rowBytes <= 0 || (depth != 8 && depth != 16) || (depth == 8 && !pal))
      return;
   g_loadCanvas.assign(static_cast<const uint8_t *>(src),
                       static_cast<const uint8_t *>(src) + size_t(rowBytes) * h);
   // along the foot of the screen: a dark track, a warm fill, a lighter edge
   static const int kRgb[3][3] = {{24, 22, 18}, {196, 160, 96}, {120, 104, 76}};
   uint16_t c16[3];
   uint8_t c8[3] = {};
   for (int k = 0; k < 3; ++k) {
      c16[k] = uint16_t(((kRgb[k][0] >> 3) << 11) | ((kRgb[k][1] >> 2) << 5) | (kRgb[k][2] >> 3));
      if (depth == 8)
         c8[k] = nearest_index(pal, kRgb[k][0], kRgb[k][1], kRgb[k][2]);
   }
   const int x0 = w / 8, x1 = w - w / 8, bh = std::max(4, h / 90);
   const int y0 = h - h / 14 - bh, y1 = y0 + bh;
   const int fill = x0 + int(float(x1 - x0) * std::clamp(fraction, 0.0f, 1.0f));
   for (int y = y0 - 1; y <= y1; ++y) {
      if (y < 0 || y >= h)
         continue;
      uint8_t *row = g_loadCanvas.data() + size_t(y) * rowBytes;
      for (int x = x0 - 1; x <= x1; ++x) {
         if (x < 0 || x >= w)
            continue;
         const bool edge = y == y0 - 1 || y == y1 || x == x0 - 1 || x == x1;
         const int kind = edge ? 2 : (x < fill ? 1 : 0);
         if (depth == 8)
            row[x] = c8[kind];
         else
            reinterpret_cast<uint16_t *>(row)[x] = c16[kind];
      }
   }
   const bool scene = g_scene;
   g_scene = false;   // (the canvas alone: no scene behind it is traced yet)
   present_legacy_frame(g_loadCanvas.data(), w, h, rowBytes, depth, pal);
   g_presentPending = true;
   swap_presented_frame();
   g_scene = scene;
   // (the bar's copy is not the engine's canvas: not kept as the last one)
   g_lastPixels = src;
}

void set_load_thread() { g_loadThread = std::this_thread::get_id(); }

void load_progress(const char *stage)
{
   // (images are read on other threads too: the window is the main thread's)
   if (std::this_thread::get_id() != g_loadThread)
      return;
   const auto now = LoadClock::now();
   // A load is begun by the engine's load messages ("+..." stages); the rest
   // (world cells, images read, the path tracer's textures) only carry one
   // on -- the same reads happen in play too.
   const bool begins = stage && stage[0] == '+';
   if (g_loadActive && now - g_loadLast > std::chrono::seconds(4))
      load_finish();
   if (!g_loadActive) {
      if (!begins)
         return;
      g_loadActive = true;
      g_loadStart = now;
      g_loadDrawn = now;
      if (g_loadExpected <= 0) {
         g_loadExpected = 12.0;
         if (FILE *f = fopen(load_time_path().c_str(), "r")) {
            double v = 0;
            if (fscanf(f, "%lf", &v) == 1 && v > 0.5 && v < 600)
               g_loadExpected = v;
            fclose(f);
         }
      }
   }
   g_loadLast = now;
   if (now - g_loadDrawn < std::chrono::milliseconds(66))
      return;
   g_loadDrawn = now;
   testdriver::Tick(g_window);
   SDL_PumpEvents();   // the window answers (no spinning beach ball)
   const double t = std::chrono::duration<double>(now - g_loadStart).count();
   if (t < 0.4)
      return;   // a quick one: no bar flashed up
#ifdef DARK_RT
   if (g_rt && darkrt::FrameInProgress())
      return;   // (the path tracer's own frame is being built: events only)
#endif
   // ~85% at the time the last load took, then on toward the end
   const double fraction = 1.0 - std::exp(-t / std::max(0.5, g_loadExpected / 1.9));
   draw_load_bar(float(fraction));
}
} // namespace

void DarkRenderPresent(const void *pixels, int width, int height, int rowBytes,
                       int depth, const uint8_t *palette)
{
   batch::flush();
   if (g_applicationFrameDepth > 0) {
      // Cursor save-under and the end-of-frame page flip can both flush the
      // same stable display canvas. Retain only its final state; uploading
      // every intermediate request doubled native-resolution Android work.
      g_deferredPixels = pixels;
      g_deferredPalette = palette;
      g_deferredWidth = width;
      g_deferredHeight = height;
      g_deferredRowBytes = rowBytes;
      g_deferredDepth = depth;
      return;
   }
   present_legacy_frame(pixels, width, height, rowBytes, depth, palette);
   swap_presented_frame();
}

int DarkRenderOptionRows(void)
{
#ifdef DARK_RT
   if (g_rt) return darkrt::PanelRowCount();
#endif
   return glpanel::kRows;
}

const char *DarkRenderOptionLabel(int row)
{
#ifdef DARK_RT
   if (g_rt) return darkrt::PanelRowLabel(row);
#endif
   return row >= 0 && row < glpanel::kRows ? glpanel::label(row) : "";
}

const char *DarkRenderOptionValue(int row)
{
#ifdef DARK_RT
   if (g_rt) return darkrt::PanelRowValue(row);
#endif
   static std::string text;
   text = row >= 0 && row < glpanel::kRows ? glpanel::value(row) : std::string();
   return text.c_str();
}

void DarkRenderOptionChange(int row, int dir)
{
#ifdef DARK_RT
   if (g_rt) { darkrt::PanelRowChange(row, dir); return; }
#endif
   if (row >= 0 && row < glpanel::kRows)
      glpanel::change(row, dir);
}

const char *DarkRenderOptionsTitle(void)
{
#ifdef DARK_RT
   if (g_rt) return "Path tracer";
#endif
   return "OpenGL";
}

void DarkRenderSetUIFrame(const void *rgba, int width, int height)
{
   g_uiFrame = rgba;
   g_uiFrameW = width;
   g_uiFrameH = height;
}

void DarkRenderSetHudLayer(int slot, const void *rgba, int pw, int ph, float x, float y, float w, float h,
                           unsigned serial)
{
#ifdef DARK_RT
   if (g_rt) {
      darkrt::SetHudLayer(slot, rgba, pw, ph, x, y, w, h, serial);
      return;
   }
#endif
   if (slot < 0 || slot >= 4)
      return;
   glpanel::Hud &l = glpanel::g_hud[slot];
   if (!rgba || pw <= 0 || ph <= 0) {
      l.touched = 0;
      return;
   }
   l.x = x, l.y = y, l.w = w, l.h = h;
   l.touched = SDL_GetPerformanceCounter();
   if (serial == l.serial && l.pw == pw && l.ph == ph)
      return;
   l.serial = serial, l.pw = pw, l.ph = ph;
   l.px.assign(static_cast<const uint8_t *>(rgba), static_cast<const uint8_t *>(rgba) + size_t(pw) * ph * 4);
   l.dirty = true;
}

void DarkRenderSetFocusHook(void (*hook)(bool focused))
{
   g_focusHook = hook;
}

void DarkRenderSetTestPageQuery(const char *(*topPage)(void))
{
   testdriver::SetPageQuery(topPage);
}

void DarkRenderSetTestFinder(bool (*find)(const char *what, float *fx, float *fy))
{
   testdriver::SetFinder(find);
}

void DarkRenderSetUIEventHook(bool (*hook)(const void *sdlEvent))
{
   g_uiEventHook = hook;
}

void DarkRenderGetDrawableSize(int *width, int *height)
{
   int w = 0, h = 0;
   window_drawable_size(w, h);
   if (width) *width = w;
   if (height) *height = h;
}

void DarkRenderGetWindowSize(int *width, int *height)
{
   if (width) *width = g_clientWidth;
   if (height) *height = g_clientHeight;
}

bool DarkRenderPresentMovieFrame(const void *rgba, int width, int height,
                                 int rowBytes)
{
   batch::flush();
#ifdef DARK_RT
   if (g_rt) {
      if (!rgba || width <= 0 || height <= 0 || rowBytes < width * 4)
         return false;
      g_scene = false;
      int dw, dh; window_drawable_size(dw, dh);
      // letterbox the movie at its own aspect
      float vw = float(dw), vh = float(dh);
      const float aspect = float(width) / float(height);
      if (vw / vh > aspect) vw = vh * aspect; else vh = vw / aspect;
      const darkrt::Rect vp{(dw - vw) * 0.5f, (dh - vh) * 0.5f, vw, vh};
      return darkrt::MovieFrame(rgba, width, height, rowBytes, vp, dw, dh);
   }
#endif
   if (g_context)
      scene_fbo_end();
   if (!g_context || !rgba || width <= 0 || height <= 0 ||
       rowBytes < width * 4)
      return false;
   SDL_GL_MakeCurrent(g_window, g_context);
   set_swap_interval(1);
   g_scene = false;

   int viewportWidth = g_clientWidth;
   int viewportHeight = g_clientHeight;
   const double sourceAspect = (double)width / height;
   const double targetAspect = viewportHeight > 0
      ? (double)viewportWidth / viewportHeight : sourceAspect;
   int viewportX = 0;
   int viewportY = 0;
   if (targetAspect > sourceAspect) {
      viewportWidth = (int)(viewportHeight * sourceAspect + 0.5);
      viewportX = (g_clientWidth - viewportWidth) / 2;
   } else {
      viewportHeight = (int)(viewportWidth / sourceAspect + 0.5);
      viewportY = (g_clientHeight - viewportHeight) / 2;
   }

   set_gl_viewport(0, 0, g_clientWidth, g_clientHeight);
   glClearColor(0, 0, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT);
   set_gl_viewport(viewportX, viewportY, viewportWidth, viewportHeight);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, g_overlayTexture);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

   const void *pixels = rgba;
   if (rowBytes != width * 4) {
      g_overlay.resize((size_t)width * height);
      for (int y = 0; y < height; ++y)
         memcpy(g_overlay.data() + (size_t)y * width,
                (const uint8_t *)rgba + (size_t)y * rowBytes,
                (size_t)width * 4);
      pixels = g_overlay.data();
   }
   if (width != g_overlayWidth || height != g_overlayHeight ||
       g_overlayStorage != 32) {
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
                   GL_RGBA, GL_UNSIGNED_BYTE, pixels);
      g_overlayWidth = width;
      g_overlayHeight = height;
      g_overlayStorage = 32;
   } else {
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height,
                      GL_RGBA, GL_UNSIGNED_BYTE, pixels);
   }

   glDisable(GL_DEPTH_TEST);
   glDepthMask(GL_FALSE);
   glDisable(GL_BLEND);
   const float w = (float)width;
   const float h = (float)height;
   const sRenderBackendVertex quad[] = {
      {0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0},
      {w, 0, 0, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0},
      {w, h, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0},
      {0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0},
      {w, h, 0, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0},
      {0, h, 0, 1, 1, 1, 1, 1, 1, 0, 1, 0, 0}
   };
   draw_vertices(GL_TRIANGLES, quad, 6, false, width, height, false, 0,
      false);
   SDL_GL_SwapWindow(g_window);
   return true;
}

extern "C" {
int RenderBackendAvailable(void) { return g_context != nullptr || g_rt; }
void RenderBackendSetScaleToWindow(int enabled) { g_scale = enabled != 0; }
void RenderBackendSetFitToViewport(int enabled) { g_fit = enabled != 0; }
void RenderBackendSetInteractiveResize(int) {}
void RenderBackendSetPreserveCanvas(int enabled) { g_preserve = enabled != 0; }
int RenderBackendPreserveCanvas(void) { return g_preserve; }
void RenderBackendSetWindowedClientSizeHint(int, int) {}
int RenderBackendGetSettledClientSize(int *width, int *height)
{
   if (!width || !height || !(g_context || g_rt) ||
       g_clientWidth <= 0 || g_clientHeight <= 0)
      return 0;
   *width = g_clientWidth;
   *height = g_clientHeight;
   return 1;
}
int RenderBackendClientToLogicalPoint(int *x, int *y) { if (!x || !y || !(g_context || g_rt)) return 0; logical_point(*x, *y); return 1; }
int RenderBackendLogicalToClientPoint(int *x, int *y) { int vx,vy,vw,vh; if (!x || !y || !(g_context || g_rt)) return 0; viewport(vx,vy,vw,vh); *x=vx+*x*vw/g_width; *y=vy+*y*vh/g_height; return 1; }
int RenderBackendBeginFrame(void)
{
#ifdef DARK_RT
   if (g_rt) { set_swap_interval(1); g_scene=true; ++g_sceneGeneration; darkrt::BeginSceneFrame(); return 1; }
#endif
   if (!g_context) return 0; SDL_GL_MakeCurrent(g_window, g_context);
   set_swap_interval(scene_interval());
   scene_fbo_begin();
   int x,y,w,h; viewport(x,y,w,h); set_gl_viewport(x,y,w,h); glClearColor(0,0,0,1);
   glDepthMask(GL_TRUE); glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
   apply_depth_state(); apply_blend_state();
   perf::frame_begin();
   g_scene=true;++g_sceneGeneration;return 1;
}
void RenderBackendEndFrame(void) { if (!g_rt) { batch::flush(); glFlush(); } }
void RenderBackendDeactivateScene(void) { if (!g_rt) { batch::flush(); scene_fbo_end(); } g_scene=false;set_swap_interval(0); }
void RenderBackendClearDepth(void)
{
   if (g_context) clear_depth();
}
void RenderBackendSetDepth(int compare, int write)
{
   g_depthCompare=compare!=0;g_depthWrite=write!=0;
   // (OpenGL's set with the draws: batch::flush; the batching off, now)
   if(!g_rt && batch::g_off)apply_depth_state();
}
void RenderBackendSetBlend(int mode)
{
   g_blendMode=mode;
#ifdef DARK_RT
   if (g_rt) { darkrt::SetBlend(mode); return; }
#endif
   if (batch::g_off) apply_blend_state();
}
int RenderBackendGetBlend(void) { return g_blendMode; }
int RenderBackendGetAlphaTest(void) { return g_alphaTest; }
void RenderBackendSetAlphaTest(int enabled)
{
   g_alphaTest=enabled;
#ifdef DARK_RT
   if (g_rt) darkrt::SetAlphaTest(enabled);
#endif
}
void RenderBackendSetSampler(int level, int wrap, int smooth)
{
   if (level < 0 || level >= 2) return;
   if (g_rt) return;
   if (g_samplerWrap[level] != (wrap != 0) || g_samplerSmooth[level] != (smooth != 0))
      batch::flush();
   g_samplerWrap[level]=wrap!=0;g_samplerSmooth[level]=smooth!=0;
   Texture *texture=static_cast<Texture*>(g_textures[level]);if(texture)bind_texture(level,texture);
}
void RenderBackendSetFog(int enabled, uint32_t rgb) { g_fog=enabled;g_fogColor=rgb; }
void *RenderBackendCreateTexture(int width,int height,const void *rgba,int rowBytes)
{
#ifdef DARK_RT
   if (g_rt) return darkrt::CreateTexture(width,height,rgba,rowBytes);
#endif
   if(width<=0||height<=0||!rgba||rowBytes<width*4)return nullptr;
   batch::flush();
   std::vector<uint8_t> storage;
   const void *pixels=tight_texture_pixels(width,height,rgba,rowBytes,storage);
   Texture *t=new Texture; glGenTextures(1,&t->name); t->width=width;t->height=height; glBindTexture(GL_TEXTURE_2D,t->name);
   glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
   glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
   glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
   dyn::texture_made(t, rgba, width, height, rowBytes);
   return t;
}
int RenderBackendUpdateTexture(void *handle,int width,int height,const void *rgba,int rowBytes)
{
#ifdef DARK_RT
   if (g_rt) return darkrt::UpdateTexture(handle,width,height,rgba,rowBytes);
#endif
   Texture *texture = static_cast<Texture *>(handle);
   if (!g_context || !texture || width <= 0 || height <= 0 || !rgba ||
       rowBytes < width * 4)
      return 0;
   batch::flush();
   // (new pixels: its bump map made again, for a picture of its own)
   if (texture->mat || texture->normal)
      dyn::texture_gone(texture);
   dyn::texture_made(texture, rgba, width, height, rowBytes);

   std::vector<uint8_t> storage;
   const void *pixels = tight_texture_pixels(width, height, rgba, rowBytes,
      storage);

   // Lightmap atlases are updated while the legacy renderer is logically on
   // texture stage one, but OpenGL's active unit is independent of that
   // state.  Do the upload on a known unit and restore all state that affects
   // client-memory texture transfers.  In particular, never claim that an
   // animated-light reload succeeded when the GLES driver rejected it.
   GLint previousActive = GL_TEXTURE0;
   GLint previousBinding = 0;
   GLint previousAlignment = 4;
   GLint previousRowLength = 0;
   glGetIntegerv(GL_ACTIVE_TEXTURE, &previousActive);
   glActiveTexture(GL_TEXTURE0);
   glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousBinding);
   glGetIntegerv(GL_UNPACK_ALIGNMENT, &previousAlignment);
   glGetIntegerv(GL_UNPACK_ROW_LENGTH, &previousRowLength);

   glBindTexture(GL_TEXTURE_2D, texture->name);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   while (glGetError() != GL_NO_ERROR) {}

   if (texture->width == width && texture->height == height)
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA,
         GL_UNSIGNED_BYTE, pixels);
   else
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
         GL_UNSIGNED_BYTE, pixels);

   GLenum error = glGetError();
   if (error != GL_NO_ERROR && texture->width == width &&
       texture->height == height) {
      // Some GLES drivers can lose mutable texture storage across a context
      // transition.  Reallocate the same texture object so existing Dark
      // texture IDs and bindings remain valid.
      while (glGetError() != GL_NO_ERROR) {}
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
         GL_UNSIGNED_BYTE, pixels);
      error = glGetError();
   }

   glPixelStorei(GL_UNPACK_ROW_LENGTH, previousRowLength);
   glPixelStorei(GL_UNPACK_ALIGNMENT, previousAlignment);
   glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousBinding));
   glActiveTexture(static_cast<GLenum>(previousActive));

   if (error == GL_NO_ERROR && texture->mipped) {
      glBindTexture(GL_TEXTURE_2D, texture->name);
      glGenerateMipmap(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousBinding));
   }
   if (error != GL_NO_ERROR)
      return 0;
   texture->width = width;
   texture->height = height;
   return 1;
}
void RenderBackendDestroyTexture(void *handle) {
#ifdef DARK_RT
   if (g_rt) { darkrt::DestroyTexture(handle); return; }
#endif
   Texture*t=static_cast<Texture*>(handle);if(!t)return;batch::flush();for(void*&bound:g_textures)if(bound==t)bound=nullptr;
   dyn::texture_gone(t);
   glDeleteTextures(1,&t->name);delete t; }
void RenderBackendBindTexture(int level,void *texture) {
#ifdef DARK_RT
   if (g_rt) { if(level>=0&&level<2) g_textures[level]=texture; darkrt::BindTexture(level,texture); return; }
#endif
   if(level>=0&&level<2){g_textures[level]=texture;bind_texture(level,static_cast<Texture*>(texture));} }
int RenderBackendDraw(int primitive,const sRenderBackendVertex *vertices,int count,int second)
{
#ifdef DARK_RT
   if(g_rt) return darkrt::Draw(primitive,vertices,count,g_width,g_height,rt_viewport_rect());
#endif
   if(!g_context||!vertices||count<=0)return 0;
   GLenum p=primitive==kRenderBackendLines?GL_LINES:primitive==kRenderBackendPoints?GL_POINTS:GL_TRIANGLES;
   // (capturing: a model's draws kept, not drawn; anything else -- the
   // particles queued before, an elemental's flames -- drawn as ever)
   if (dyn::g_collect && dyn::g_curObj) { dyn::collect(vertices,count,second!=0,primitive); return 1; }
   if (p == GL_TRIANGLES && count % 3 == 0 && !batch::g_off) {
      batch::Key k;
      k.t0 = g_textures[0];
      k.second = second != 0;
      k.t1 = second ? g_textures[1] : nullptr;
      k.fog = g_fog != 0;
      k.fogColor = k.fog ? g_fogColor : 0;
      k.alpha = g_alphaTest != 0;
      k.dynOn = dyn::uNormal >= 0 && dyn::g_active;
      k.normal = k.dynOn && second ? g_textures[0] : nullptr;
      k.blend = g_blendMode;
      k.depthCompare = g_depthCompare;
      k.depthWrite = g_depthWrite;
      batch::add(k, vertices, count);
      return 1;
   }
   batch::flush();
   apply_blend_state();
   apply_depth_state();
   bind_texture(0,static_cast<Texture*>(g_textures[0]));
   bind_texture(1,second?static_cast<Texture*>(g_textures[1]):nullptr);
   glActiveTexture(GL_TEXTURE0);
   if (dyn::uNormal >= 0 && dyn::g_active) dyn::bind_normal(second ? static_cast<Texture*>(g_textures[0]) : nullptr);
   ++perf::g_draws;
   return draw_vertices(p,vertices,count,second!=0,g_width,g_height,g_fog,
      g_fogColor,g_alphaTest);
}
void RenderBackendTraceReset(void) { if(g_trace){fclose(g_trace);g_trace=nullptr;} const char*p=getenv("DARK_RENDER_TRACE");if(p&&*p)g_trace=fopen(p,"w"); }
void RenderBackendTrace(const char *format,...) { if(!g_trace)return;va_list args;va_start(args,format);vfprintf(g_trace,format,args);va_end(args);fputc('\n',g_trace);fflush(g_trace); }
int RenderBackendCaptureComplete(void) { return g_captureComplete; }
}

// ---- the OpenGL renderer's real-time lights (render_backend.h) -------------
extern "C" int g_RenderGLWorldPositions = 0;
int RenderBackendDynamicLightsWanted(void)
{
   const bool on = g_context && dyn::wanted();
   g_RenderGLWorldPositions = on ? 1 : 0;
   return on ? dyn::g_max : 0;
}
void RenderBackendSetWorldShadowMesh(const float *xyz, int triangles, const int *cellFirst,
                                     const float *cellSphere, int cells)
{
   if (g_context && !g_rt && xyz && cellFirst && cellSphere && cells > 0) {
      dyn::mesh(xyz, triangles, cellFirst, cellSphere, cells);
#ifdef DARK_RT
      darkrt::GlEffectsReset();   // (a new world: its objects numbered anew)
#endif
   }
}
// ---- the world drawn from buffers (portglw.c) -------------------------------
//
// The game drew its walls and floors a polygon at a time, clipped to what
// each portal showed and projected on the CPU: 4 ms of a frame in The
// Tarnished Mirror's harbour. Here they are in a vertex buffer once a
// mission, their light maps in atlas pages, and a frame draws the cells in
// view with a few draws a texture, the depth test sorting them out.
extern "C" int g_MdUpload = 0;
// What is nearer than the depth's near end (a foot) drawn all the same, at
// that end, as lgd3d's own polygons are (setz's clamp): clipped there, a wall
// within a foot of the eye was a hole to what is behind it, a straight-edged
// one, and a door or a torch lost its near side.
#ifndef GL_DEPTH_CLAMP
#define GL_DEPTH_CLAMP 0x864F
#endif

namespace worldbuf {
struct Vertex { float x, y, z, u0, v0, u1, v1; };
std::vector<Vertex> g_verts;                 // (kept: a new context's copy)
std::vector<std::vector<uint8_t>> g_pageRgba;
std::vector<GLuint> g_pages;
int g_pageSize = 0;
GLuint g_vao = 0, g_vbo = 0;
SDL_GLContext g_madeFor = nullptr;
bool g_uploaded = false;
GLint uWorldMode = -1, uWorldToClip = -1, uUvScale0 = -1;
bool g_in = false;
float g_aniso = 0.0f;
int g_lastPage = -1, g_lastBlend = -1, g_lastAlpha = -1;
float g_lastScale[2] = {-1.0f, -1.0f};

void make()
{
   if (g_madeFor == g_context && g_vao)
      return;
   g_madeFor = g_context;
   glGenVertexArrays(1, &g_vao);
   glGenBuffers(1, &g_vbo);
   glBindVertexArray(g_vao);
   glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
   const GLsizei stride = sizeof(Vertex);
   glEnableVertexAttribArray(0);
   glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(Vertex, x)));
   glEnableVertexAttribArray(3);
   glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(Vertex, u0)));
   glEnableVertexAttribArray(4);
   glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(Vertex, u1)));
   glEnableVertexAttribArray(5);
   glVertexAttribPointer(5, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(offsetof(Vertex, x)));
   glDisableVertexAttribArray(1);
   glDisableVertexAttribArray(2);
   glBindVertexArray(g_sceneVertexArray);
   uWorldMode = glGetUniformLocation(g_sceneProgram, "worldMode");
   uWorldToClip = glGetUniformLocation(g_sceneProgram, "worldToClip");
   uUvScale0 = glGetUniformLocation(g_sceneProgram, "uvScale0");
#ifdef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
   if (SDL_GL_ExtensionSupported("GL_EXT_texture_filter_anisotropic")) {
      GLfloat most = 0.0f;
      glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &most);
      g_aniso = std::min(8.0f, most);
   }
#endif
   g_pages.clear();
   g_uploaded = false;
}

void upload()
{
   if (g_uploaded)
      return;
   g_uploaded = true;
   glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
   glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(g_verts.size() * sizeof(Vertex)),
                g_verts.empty() ? nullptr : g_verts.data(), GL_STATIC_DRAW);
   for (GLuint t : g_pages)
      glDeleteTextures(1, &t);
   g_pages.assign(g_pageRgba.size(), 0);
   for (size_t i = 0; i < g_pageRgba.size(); ++i) {
      glGenTextures(1, &g_pages[i]);
      glBindTexture(GL_TEXTURE_2D, g_pages[i]);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_pageSize, g_pageSize, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                   g_pageRgba[i].data());
   }
   glBindTexture(GL_TEXTURE_2D, 0);
}
} // namespace worldbuf

int RenderBackendWorldSetVertices(const float *xyzuvuv, int count)
{
   if (!g_context || g_rt || !g_sceneProgram || count < 0)
      return 0;
   worldbuf::g_verts.assign(reinterpret_cast<const worldbuf::Vertex *>(xyzuvuv),
                            reinterpret_cast<const worldbuf::Vertex *>(xyzuvuv) + count);
   worldbuf::g_uploaded = false;
   return 1;
}

int RenderBackendWorldSetPages(int pages, int pageSize)
{
   if (!g_context || g_rt || pages < 0 || pageSize <= 0)
      return 0;
   worldbuf::g_pageSize = pageSize;
   worldbuf::g_pageRgba.assign(pages, std::vector<uint8_t>(static_cast<size_t>(pageSize) * pageSize * 4, 255));
   worldbuf::g_uploaded = false;
   return 1;
}

void RenderBackendWorldPutLightmap(int page, int x, int y, int w, int h, const void *rgba)
{
   using namespace worldbuf;
   if (page < 0 || page >= int(g_pageRgba.size()) || w <= 0 || h <= 0 || x < 0 || y < 0 ||
       x + w > g_pageSize || y + h > g_pageSize || !rgba)
      return;
   const uint8_t *src = static_cast<const uint8_t *>(rgba);
   for (int r = 0; r < h; ++r)
      memcpy(&g_pageRgba[page][(static_cast<size_t>(y + r) * g_pageSize + x) * 4], src + static_cast<size_t>(r) * w * 4,
             static_cast<size_t>(w) * 4);
   if (g_uploaded && page < int(g_pages.size()) && g_madeFor == g_context && g_context) {
      batch::flush();
      GLint was = 0;
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &was);
      glBindTexture(GL_TEXTURE_2D, g_pages[page]);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
      glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(was));
   }
}

void RenderBackendWorldBegin(const float *cam, const float *prj, int frontCCW)
{
   using namespace worldbuf;
   g_in = false;
   if (!g_context || g_rt || !g_sceneProgram || !cam || !prj || g_width <= 0 || g_height <= 0)
      return;
   // clip = (sx * 2 / w - 1) z, (1 - sy * 2 / h) z, (2 depth - 1) z, z: as the
   // scene's shader has the game's own screen points (q = z)
   float worldToClip[16];
   {
      const float A = prj[0], B = prj[1], C = prj[2], D = prj[3], z1 = prj[4], z2 = prj[5];
      const float sw = 2.0f / float(g_width), sh = 2.0f / float(g_height);
      for (int col = 0; col < 4; ++col) {
         const float rx = cam[col], ry = cam[4 + col], rz = cam[8 + col];
         worldToClip[col * 4 + 0] = sw * (A * rx + B * rz) - rz;
         worldToClip[col * 4 + 1] = rz - sh * (C * ry + D * rz);
         worldToClip[col * 4 + 2] = (2.0f * z1 - 1.0f) * rz - (col == 3 ? 2.0f * z2 : 0.0f);
         worldToClip[col * 4 + 3] = rz;
      }
   }
   batch::flush();
   make();
   upload();
   glUseProgram(g_sceneProgram);
   modelbuf_uniforms_changed();
   glUniform1f(uWorldMode, 1.0f);
   glUniformMatrix4fv(uWorldToClip, 1, GL_FALSE, worldToClip);
   glUniform2f(g_viewportUniform, static_cast<float>(g_width), static_cast<float>(g_height));
   glUniform1f(g_useTexture1Uniform, 1.0f);
   glUniform1f(g_minLightUniform, g_minLight);
   glUniform1f(g_fogEnabledUniform, 0.0f);
   glUniform1f(g_transparentBlackUniform, 0.0f);
   if (dyn::uEnabled >= 0)
      glUniform1f(dyn::uEnabled, dyn::g_active ? 1.0f : 0.0f);
   glBindVertexArray(g_vao);
   glVertexAttrib4f(1, 1.0f, 1.0f, 1.0f, 1.0f);
   glVertexAttrib1f(2, 1.0f);
   glEnable(GL_DEPTH_TEST);
   glDepthFunc(GL_LEQUAL);
   glDepthMask(GL_TRUE);
   g_lastPage = -1;
   g_lastBlend = -1;
   g_lastAlpha = -1;
   g_lastScale[0] = g_lastScale[1] = -1.0f;
   if (dyn::uNormal >= 0 && !g_dynBumpSetting)
      glUniform1f(dyn::uNormal, 0.0f);
   static const bool s_noCull = getenv("DARK_GL_WORLD_NOCULL") != nullptr;
   if (s_noCull)
      glDisable(GL_CULL_FACE);
   else
      glEnable(GL_CULL_FACE);
   glCullFace(GL_BACK);
   glFrontFace(frontCCW ? GL_CCW : GL_CW);
   glEnable(GL_DEPTH_CLAMP);
   g_in = true;
}

void RenderBackendWorldDraw(int page, float uScale, float vScale, const int *firsts, const int *counts, int runs)
{
   using namespace worldbuf;
   if (!g_in || runs <= 0 || page < 0 || page >= int(g_pages.size()))
      return;
   // (the texture bound already, on unit 0: lgd3d_world_texture's setup)
   Texture *t = static_cast<Texture *>(g_textures[0]);
   if (t) {
      if (!t->mipped) {
         glGenerateMipmap(GL_TEXTURE_2D);
         t->mipped = true;
         t->mipFilter = false;
#ifdef GL_TEXTURE_MAX_ANISOTROPY_EXT
         if (g_aniso > 1.0f)
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, g_aniso);
#endif
      }
      if (!t->mipFilter && t->smooth) {
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
         t->mipFilter = true;
      }
   }
   if (page != g_lastPage) {
      g_lastPage = page;
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, g_pages[page]);
      glActiveTexture(GL_TEXTURE0);
   }
   if (dyn::uNormal >= 0 && dyn::g_active && g_dynBumpSetting)
      dyn::bind_normal(t);
   if (g_blendMode != g_lastBlend) {
      g_lastBlend = g_blendMode;
      apply_blend_state();
   }
   if (int(g_alphaTest) != g_lastAlpha) {
      g_lastAlpha = g_alphaTest;
      glUniform1f(g_alphaTestUniform, g_alphaTest ? 1.0f : 0.0f);
   }
   if (uScale != g_lastScale[0] || vScale != g_lastScale[1]) {
      g_lastScale[0] = uScale;
      g_lastScale[1] = vScale;
      glUniform2f(uUvScale0, uScale, vScale);
   }
   static_assert(sizeof(GLint) == sizeof(int), "GLint");
   glMultiDrawArrays(GL_TRIANGLES, reinterpret_cast<const GLint *>(firsts), reinterpret_cast<const GLsizei *>(counts),
                     runs);
   ++perf::g_draws;
}

void RenderBackendWorldEnd(void)
{
   using namespace worldbuf;
   if (!g_in)
      return;
   g_in = false;
   glUseProgram(g_sceneProgram);
   glUniform1f(uWorldMode, 0.0f);
   glDisable(GL_CULL_FACE);
   glDisable(GL_DEPTH_CLAMP);
   glBindVertexArray(g_sceneVertexArray);
   apply_depth_state();
   apply_blend_state();
   bind_texture(1, static_cast<Texture *>(g_textures[1]));
   bind_texture(0, static_cast<Texture *>(g_textures[0]));
}

// ---- models drawn from buffers (mdgl.cpp) ------------------------------------
//
// A model's triangles in a buffer once; a draw sends only its points as the
// view has them, its lights' values and its faces' tests (a few kilobytes),
// and the GPU projects and colours them as lgd3d did each polygon.
namespace modelbuf {
struct Model { GLuint vao = 0, vbo = 0; int count = 0; SDL_GLContext ctx = nullptr; std::vector<float> corners; };
struct Cur { const Model *m = nullptr; const float *points = nullptr, *lights = nullptr, *norms = nullptr, *prj = nullptr;
             int npoints = 0, nlights = 0, nnorms = 0, lighting = 0; float alpha = 1.0f; } g_cur;
std::vector<sRenderBackendVertex> g_out; int g_outCount = 0;
// a frame's models' points, lights and normals, one after another (texels:
// 4 floats each), in a buffer written through and started again when full
constexpr int kTexels = 1 << 20;   // (16 MB)
std::vector<GLuint> g_poolB, g_poolT; std::vector<char> g_poolSet; int g_poolAt = 0;
GLuint g_tbo = 0, g_tex = 0;
int g_at = kTexels;
SDL_GLContext g_madeFor = nullptr;
GLint uMode = -1, uPrj = -1, uDepth = -1, uAlpha = -1, uScale = -1, uBase = -1;
bool g_in = false;
int g_lastBlend = -1, g_lastAlpha = -1;
float g_lastScale[2] = {-1.0f, -1.0f};
std::vector<float> g_pack;

bool make()
{
   if (g_madeFor == g_context && g_tbo)
      return true;
   g_madeFor = g_context;
   glGenBuffers(1, &g_tbo);
   glGenTextures(1, &g_tex);
   glBindBuffer(GL_TEXTURE_BUFFER, g_tbo);
   glBufferData(GL_TEXTURE_BUFFER, GLsizeiptr(kTexels) * 16, nullptr, GL_STREAM_DRAW);
   glActiveTexture(GL_TEXTURE8);
   glBindTexture(GL_TEXTURE_BUFFER, g_tex);
   glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, g_tbo);
   glActiveTexture(GL_TEXTURE0);
   g_at = 0;
   glUseProgram(g_sceneProgram);
   glUniform1i(glGetUniformLocation(g_sceneProgram, "mdData"), 8);
   uMode = glGetUniformLocation(g_sceneProgram, "modelMode");
   uPrj = glGetUniformLocation(g_sceneProgram, "mdPrj");
   uDepth = glGetUniformLocation(g_sceneProgram, "mdDepth");
   uAlpha = glGetUniformLocation(g_sceneProgram, "mdAlpha");
   uScale = glGetUniformLocation(g_sceneProgram, "uvScale0");
   uBase = glGetUniformLocation(g_sceneProgram, "mdBase");
   return uMode >= 0;
}
} // namespace modelbuf

void *RenderBackendModelCreate(const float *corners, int count)
{
   if (!g_context || g_rt || !g_sceneProgram || !corners || count <= 0)
      return nullptr;
   batch::flush();
   auto *m = new modelbuf::Model;
   m->ctx = g_context;
   m->count = count;
   m->corners.assign(corners, corners + size_t(count) * 7);
   glGenVertexArrays(1, &m->vao);
   glGenBuffers(1, &m->vbo);
   glBindVertexArray(m->vao);
   glBindBuffer(GL_ARRAY_BUFFER, m->vbo);
   glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(count) * 7 * GLsizeiptr(sizeof(float)), corners, GL_STATIC_DRAW);
   glEnableVertexAttribArray(0);
   glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 7 * sizeof(float), nullptr);
   glEnableVertexAttribArray(3);
   glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, 7 * sizeof(float), reinterpret_cast<const void *>(4 * sizeof(float)));
   // (a solid polygon's colour, 0xRRGGBB; -1 textured)
   glEnableVertexAttribArray(2);
   glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, 7 * sizeof(float), reinterpret_cast<const void *>(6 * sizeof(float)));
   for (GLuint a : {1u, 4u, 5u})
      glDisableVertexAttribArray(a);
   glBindVertexArray(g_sceneVertexArray);
   return m;
}

void RenderBackendModelDestroy(void *model)
{
   auto *m = static_cast<modelbuf::Model *>(model);
   if (!m)
      return;
   if (g_context && m->ctx == g_context) {
      batch::flush();
      glDeleteVertexArrays(1, &m->vao);
      glDeleteBuffers(1, &m->vbo);
   }
   delete m;
}

int RenderBackendModelBegin(void *model, const float *points, int npoints, const float *lights, int nlights,
                            const float *norms, int nnorms, const float *prj, int lighting, float alpha)
{
   using namespace modelbuf;
   g_in = false;
   auto *m = static_cast<Model *>(model);
   if (!m || m->ctx != g_context || !g_context || g_rt || !g_sceneProgram || g_width <= 0 || g_height <= 0)
      return 0;
   batch::flush();
   if (!make())
      return 0;
   const bool cpu = g_MdUpload == 5;
   if (cpu)
      g_cur = {m, points, lights, norms, prj, npoints, nlights, nnorms, lighting, alpha};
   // its data, after the last model's (the buffer started again when full)
   const int texels = npoints + std::max(nlights, 1) + std::max(nnorms, 1);
   if (texels > kTexels)
      return 0;
   g_pack.resize(size_t(texels) * 4);
   float *o = g_pack.data();
   memcpy(o, points, size_t(npoints) * 4 * sizeof(float));
   o += npoints * 4;
   if (nlights > 0)
      memcpy(o, lights, size_t(nlights) * 4 * sizeof(float));
   o += std::max(nlights, 1) * 4;
   for (int i = 0; i < nnorms; ++i)
      o[i * 4] = norms[i];
   if (cpu) {
   } else if (g_MdUpload == 4) {
      if (g_poolB.empty()) {
         g_poolB.resize(2048); g_poolT.resize(2048);
         glGenBuffers(2048, g_poolB.data()); glGenTextures(2048, g_poolT.data());
         g_poolSet.assign(2048, 0);
      }
      g_poolAt = (g_poolAt + 1) % 2048;
      glBindBuffer(GL_TEXTURE_BUFFER, g_poolB[g_poolAt]);
      glBufferData(GL_TEXTURE_BUFFER, GLsizeiptr(texels) * 16, g_pack.data(), GL_STREAM_DRAW);
      glActiveTexture(GL_TEXTURE8);
      glBindTexture(GL_TEXTURE_BUFFER, g_poolT[g_poolAt]);
      glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, g_poolB[g_poolAt]);
      glActiveTexture(GL_TEXTURE0);
      g_at = 0;
   } else {
   glBindBuffer(GL_TEXTURE_BUFFER, g_tbo);
   glActiveTexture(GL_TEXTURE8);
   glBindTexture(GL_TEXTURE_BUFFER, g_tex);
   glActiveTexture(GL_TEXTURE0);
   if (g_at + texels > kTexels) {
      glBufferData(GL_TEXTURE_BUFFER, GLsizeiptr(kTexels) * 16, nullptr, GL_STREAM_DRAW);
      if (g_MdUpload == 3) {
         glActiveTexture(GL_TEXTURE8);
         glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, g_tbo);
         glActiveTexture(GL_TEXTURE0);
      }
      g_at = 0;
   }
   const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT |
                            (g_MdUpload == 0 ? GL_MAP_INVALIDATE_RANGE_BIT : 0);
   void *dst = g_MdUpload == 2 ? nullptr
             : glMapBufferRange(GL_TEXTURE_BUFFER, GLintptr(g_at) * 16, GLsizeiptr(texels) * 16, flags);
   if (dst) {
      memcpy(dst, g_pack.data(), size_t(texels) * 16);
      if (!glUnmapBuffer(GL_TEXTURE_BUFFER)) fprintf(stderr, "UNMAP false\n");
   } else
      glBufferSubData(GL_TEXTURE_BUFFER, GLintptr(g_at) * 16, GLsizeiptr(texels) * 16, g_pack.data());
   }
   static int s_most = 0;
   if (texels > s_most) { s_most = texels; GLint mx = 0; glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &mx); fprintf(stderr, "MDUP most texels %d (points %d) max tbo %d\n", texels, npoints, mx); }
   glBindBuffer(GL_TEXTURE_BUFFER, 0);
   glUseProgram(g_sceneProgram);
   glUniform1f(uMode, cpu ? 2.0f : 1.0f);
   glUniform3i(uBase, g_at, g_at + npoints, g_at + npoints + std::max(nlights, 1));
   g_at += texels;
   glUniform4f(uPrj, prj[0], prj[1], prj[2], prj[3]);
   glUniform3f(uDepth, prj[4], prj[5], float(lighting));
   glUniform1f(uAlpha, alpha);
   if (!g_modelbufUniformsSet) {
      g_modelbufUniformsSet = true;
      glUniform2f(g_viewportUniform, static_cast<float>(g_width), static_cast<float>(g_height));
      glUniform1f(g_useTexture1Uniform, 0.0f);
      glUniform1f(g_minLightUniform, g_minLight);
      glUniform1f(g_fogEnabledUniform, 0.0f);
      glUniform1f(g_transparentBlackUniform, 0.0f);
      if (dyn::uEnabled >= 0)
         glUniform1f(dyn::uEnabled, 0.0f);
      if (dyn::uNormal >= 0)
         glUniform1f(dyn::uNormal, 0.0f);
      g_lastBlend = g_lastAlpha = -1;
      g_lastScale[0] = g_lastScale[1] = -1.0f;
   }
   glBindVertexArray(cpu ? g_sceneVertexArray : m->vao);
   apply_depth_state();
   glEnable(GL_DEPTH_CLAMP);
   g_in = true;
   return 1;
}

void RenderBackendModelDraw(int first, int count, float uvScaleU, float uvScaleV)
{
   using namespace modelbuf;
   if (!g_in || count <= 0)
      return;
   if (g_MdUpload == 5) {
      const Cur &c = g_cur;
      const float sw = 2.0f / float(g_width), sh = 2.0f / float(g_height);
      const float A = sw * c.prj[0], B = sw * c.prj[1] - 1.0f, C = -sh * c.prj[2], D = 1.0f - sh * c.prj[3];
      const float Z = 2.0f * c.prj[4] - 1.0f, W = -2.0f * c.prj[5];
      g_out.resize(size_t(count));
      sRenderBackendVertex *o = g_out.data();
      const float *q = c.m->corners.data() + size_t(first) * 7;
      static int s_told = 0;
      for (int i = 0; i + 2 < count; i += 3, q += 21) {
         const int n = int(q[2]);
         if (n >= c.nnorms) { if (s_told++ < 40) fprintf(stderr, "MD5 norm %d of %d\n", n, c.nnorms); continue; }
         if (c.norms[n] + q[3] <= 0.0f)
            continue;
         const int solid = int(q[6]);
         float base[3] = {255.0f, 255.0f, 255.0f};
         if (solid >= 0) {
            base[0] = float((solid >> 16) & 255);
            base[1] = float((solid >> 8) & 255);
            base[2] = float(solid & 255);
         }
         for (int k = 0; k < 3; ++k, ++o) {
            const float *v = q + k * 7;
            const int pi = int(v[0]), li = int(v[1]);
            if (pi >= c.npoints || li > c.nlights) { if (s_told++ < 40) fprintf(stderr, "MD5 point %d of %d light %d of %d\n", pi, c.npoints, li, c.nlights); }
            const float *p = c.points + size_t(pi) * 4;
            o->x = A * p[0] + B * p[2];
            o->y = C * p[1] + D * p[2];
            o->z = Z * p[2] + W;
            o->rhw = p[2];
            float l[3] = {base[0], base[1], base[2]};
            if (c.lighting && li > 0) {
               const float *lv = c.lights + size_t(li - 1) * 4;
               for (int e = 0; e < 3; ++e) {
                  const float x = base[e] * (c.lighting > 1 ? lv[e] : std::min(lv[0], 1.0f));
                  l[e] = float(int(std::clamp(x, 0.0f, 255.0f)));
               }
            }
            o->r = l[0] * (1.0f / 255.0f);
            o->g = l[1] * (1.0f / 255.0f);
            o->b = l[2] * (1.0f / 255.0f);
            o->a = c.alpha;
            o->fog = 1.0f;
            o->u0 = v[4];
            o->v0 = v[5];
            o->u1 = o->v1 = 0.0f;
            o->wx = o->wy = o->wz = o->wvalid = 0.0f;
         }
      }
      g_outCount = int(o - g_out.data());
      if (g_outCount == 0)
         return;
   }
   // (the texture bound already, on unit 0: lgd3d_world_texture's setup)
   Texture *t = static_cast<Texture *>(g_textures[0]);
   if (t) {
      if (!t->mipped) {
         glGenerateMipmap(GL_TEXTURE_2D);
         t->mipped = true;
         t->mipFilter = false;
#ifdef GL_TEXTURE_MAX_ANISOTROPY_EXT
         if (worldbuf::g_aniso > 1.0f)
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, worldbuf::g_aniso);
#endif
      }
      if (!t->mipFilter && t->smooth) {
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
         t->mipFilter = true;
      }
   }
   if (g_blendMode != g_lastBlend) {
      g_lastBlend = g_blendMode;
      apply_blend_state();
   }
   if (int(g_alphaTest) != g_lastAlpha) {
      g_lastAlpha = g_alphaTest;
      glUniform1f(g_alphaTestUniform, g_alphaTest ? 1.0f : 0.0f);
   }
   // (the uniform, uScale, had this function's own uScale in its place: the
   // scale went nowhere, and models kept the last wall's)
   if (uvScaleU != g_lastScale[0] || uvScaleV != g_lastScale[1]) {
      g_lastScale[0] = uvScaleU;
      g_lastScale[1] = uvScaleV;
      glUniform2f(uScale, uvScaleU, uvScaleV);
   }
   if (g_MdUpload == 5) {
      glBindBuffer(GL_ARRAY_BUFFER, g_sceneBuffer);
      glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(g_outCount) * GLsizeiptr(sizeof(sRenderBackendVertex)), g_out.data(), GL_STREAM_DRAW);
      glDrawArrays(GL_TRIANGLES, 0, g_outCount);
   } else
      glDrawArrays(GL_TRIANGLES, first, count);
   ++perf::g_draws;
}

void RenderBackendModelEnd(void)
{
   using namespace modelbuf;
   if (!g_in)
      return;
   g_in = false;
   glUniform1f(uMode, 0.0f);
   glDisable(GL_DEPTH_CLAMP);
   glBindVertexArray(g_sceneVertexArray);
}

int RenderBackendCapturingObjects(void) { return dyn::g_collect ? 1 : 0; }


namespace { std::vector<float> g_lavaLights; }   // x, y, z, area (feet)
void RenderBackendSetLavaLights(const float *xyza, int count)
{
   g_lavaLights.assign(xyza, xyza + (xyza && count > 0 ? count * 4 : 0));
}
void RenderBackendSetDynamicLights(const sRenderBackendLight *lights, int count, const float camera[3])
{
   if (!g_context || g_rt)
      return;
   batch::flush();
   if (camera)
      dyn::camera(camera);
#ifdef DARK_RT
   // The effects' lights, as the path tracer has them (fx_lights): a fire
   // elemental's and a fireball's flames, crystals, talismans, the Eye, a
   // flash bomb or a mine going off, a fireball's burst where it hits. The
   // game gives most of these no light (or a lightmap's); first in the list,
   // the nearest few, before the lamps.
   if (camera && dyn::wanted()) {
      static std::vector<sRenderBackendLight> s_all;
      darkrt::GlEffectLight fx[10];
      int n = darkrt::GlEffectLights(camera, fx, 5);
      // the lava's, the nearest three: orange, slowly swelling (as the path
      // tracer's, 120 a square metre of it, at most 1600)
      // (the three kept a while: one only a little nearer takes no place --
      // the lights changing hands lit and unlit the walls as you walked)
      {
         static std::vector<int> s_lavaNear;
         std::pair<float, int> near[3] = {{1e30f, -1}, {1e30f, -1}, {1e30f, -1}};
         for (size_t i = 0; i + 3 < g_lavaLights.size(); i += 4) {
            const float dx = g_lavaLights[i] - camera[0], dy = g_lavaLights[i + 1] - camera[1],
                        dz = g_lavaLights[i + 2] - camera[2];
            float d = dx * dx + dy * dy + dz * dz;
            if (std::find(s_lavaNear.begin(), s_lavaNear.end(), int(i)) != s_lavaNear.end())
               d *= 0.6f;
            if (d > 70.0f * 70.0f || d >= near[2].first)
               continue;
            near[2] = {d, int(i)};
            std::sort(near, near + 3);
         }
         s_lavaNear.clear();
         for (const auto &e : near)
            if (e.second >= 0)
               s_lavaNear.push_back(e.second);
         const double t = std::fmod(std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count(), 3600.0);
         for (const auto &e : near) {
            if (e.second < 0)
               continue;
            darkrt::GlEffectLight &L = fx[n++];
            L = {};
            const int i = e.second;
            L.id = 0x05000000 + i / 4;
            for (int k = 0; k < 3; ++k)
               L.pos[k] = g_lavaLights[size_t(i + k)];
            const float strength = std::min(120.0f * 0.0929f * g_lavaLights[size_t(i + 3)], 1600.0f) *
                                   (1.0f + 0.12f * float(std::sin(t * 0.9 + i * 0.37)) *
                                               float(std::sin(t * 0.31 + i * 0.11)));
            L.rgb[0] = 1.0f * strength;
            L.rgb[1] = 0.42f * strength;
            L.rgb[2] = 0.10f * strength;
            L.lava = true;
         }
      }
      // Each eased: in from nothing over half a second when it first comes,
      // and its flicker smoothed (an elemental's, three times a second at
      // full and down to 0.4, lit the cave in flashes); a burst as it is.
      static std::unordered_map<int, float> s_ease;
      static auto s_easeAt = std::chrono::steady_clock::now();
      const auto easeNow = std::chrono::steady_clock::now();
      const float easeDt = std::clamp(std::chrono::duration<float>(easeNow - s_easeAt).count(), 0.0f, 0.1f);
      s_easeAt = easeNow;
      {
         std::unordered_map<int, float> next;
         for (int i = 0; i < n; ++i) {
            darkrt::GlEffectLight &e = fx[i];
            if (!e.lava && e.obj == 0)
               continue;
            const float target = std::max({e.rgb[0], e.rgb[1], e.rgb[2]});
            if (target <= 0.0f)
               continue;
            const auto it = s_ease.find(e.id);
            const float was = it != s_ease.end() ? it->second : 0.0f;
            const float now = it != s_ease.end()
                                 ? was + (target - was) * std::min(1.0f, easeDt * 4.0f)
                                 : 0.0f;
            const float in = std::min(now, was + target * easeDt * 2.0f);   // (coming in)
            const float v = it != s_ease.end() ? std::max(0.0f, in) : 0.0f;
            next[e.id] = v;
            for (float &c : e.rgb)
               c *= v / target;
         }
         s_ease.swap(next);
      }
      if (n > 0) {
         // (after the lamps, as many as there is room for: a lamp left out --
         // its light already out of the lightmaps -- left its corner dark)
         s_all.clear();
         if (lights)
            s_all.insert(s_all.end(), lights, lights + count);
         for (int i = 0; i < n && int(s_all.size()) < dyn::kMaxLights; ++i) {
            const darkrt::GlEffectLight &e = fx[i];
            const float strength = std::max({e.rgb[0], e.rgb[1], e.rgb[2]});
            if (strength <= 0.5f)
               continue;
            sRenderBackendLight L{};
            for (int k = 0; k < 3; ++k) {
               L.pos[k] = e.pos[k];
               L.color[k] = e.rgb[k] / strength;
            }
            // (the path tracer's strengths fall off with the square of the
            // distance; the game's lights, these among them, as the distance:
            // a fireball's 700 as a lamp's 80 or so, a flash's as far brighter)
            // (the lava's a broad glow, lit already round it in the lightmaps:
            // gentler, reaching less far; a burst -- a fireball hitting, a
            // flash bomb -- a moment's, near it, not the whole cave white)
            // (gentler again: an elemental's took the walls round it to white)
            const bool burst = !e.lava && e.obj == 0;
            const float br = (e.lava ? 2.0f : burst ? 1.0f : 2.0f) * std::sqrt(strength);
            L.bright = 8.0f * br;
            L.radius = e.lava ? std::clamp(1.4f * std::sqrt(strength), 10.0f, 40.0f)
                     : burst  ? std::clamp(0.3f * std::sqrt(strength), 8.0f, 20.0f)
                              : std::clamp(1.5f * std::sqrt(strength), 10.0f, 45.0f);
            // its size, its shadows' softness (feet): the lava's broad
            L.size = e.lava ? 3.0f : std::clamp(e.size * 3.28f, 0.2f, 3.0f);
            L.inner_radius = 0.0f;
            L.dir[2] = -1.0f;
            L.spot_inner = L.spot_outer = -2.0f;
            L.kind = 1;
            L.id = e.id;
            L.moving = e.moving ? 1 : 0;
            L.owner = e.obj;
            L.flicker = 0;
            s_all.push_back(L);
         }
         lights = s_all.data();
         count = int(s_all.size());
      }
   }
#endif
   const auto t0 = perf::clk::now();
   perf::gpu(perf::kGpuShadow);
   dyn::lights(lights, lights ? count : 0);
   if (perf::on())
      perf::g_shadowPending += perf::ms(t0, perf::clk::now());
   if (perf::g_inFrame)
      perf::gpu(perf::kGpuScene);   // (else: the shadows' time until the frame begins)
}
void RenderBackendDynamicViewEnd(void)
{
   if (g_context && !g_rt) {
      batch::flush();
      dyn::view_end();
   }
}
void RenderBackendCaptureObjects(int on)
{
   if (g_context && !g_rt)
      batch::flush();
   dyn::g_collect = on && g_context && !g_rt && dyn::g_active && dyn::g_shadows;
   if (!dyn::g_collect)
      dyn::g_curObj = 0;
}
void RenderBackendObjectBegin(uint32_t obj, const float pose[6])
{
   if (dyn::g_collect && obj && pose)
      dyn::object_begin(obj, pose);
}
void RenderBackendObjectEnd(void)
{
   if (dyn::g_collect)
      dyn::object_end();
}
int RenderBackendObjectCached(uint32_t obj, const float pose[6])
{
   // (nothing wanted: as good as kept)
   if (!dyn::g_collect)
      return 1;
   return pose && dyn::object_cached(obj, pose) ? 1 : 0;
}
