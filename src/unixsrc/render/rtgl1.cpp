// The RTGL1 path tracer as a Dark Engine renderer (macOS: Metal; Windows: Vulkan).
//
// RTGL1 -- the Metal build from the Doom 64 RT / Raze RT Mac ports, or its
// Vulkan build on Windows -- is loaded at run time from <rt folder>/bin/
// libRTGL1.dylib (RTGL1.dll). The rt folder is $THIEF_RT_DIR, else "rt" next
// to the app bundle (the .exe), else "rt" in the working directory.
//
// What is drawn, per frame:
//   * the world representation: every cell polygon of the mission, with its
//     texture, handed over by the portal renderer (render_rt.h);
//   * objects, AI, effects: the triangles lgd3d draws for the main view, with
//     world positions recovered from r3d's camera transform;
//   * the object-light table as sphere and spot lights;
//   * lgd3d's 2D draws after the main view, then the legacy 2D canvas (HUD,
//     menus, text), composited over the path-traced image.
//
// Settings: Cmd+, (or F10) in game opens the ray tracing settings panel;
// changes apply at once and are saved to
// ~/Library/Application Support/Dark Engine Restored/rt_settings.txt.
// Environment variables, when set, override the saved values at start:
//   THIEF_RT=1            use the ray tracer (run.sh sets it)
//   THIEF_RT_UPSCALE      0 off (render scale), 1 quality, 2 balanced,
//                         3 performance (default), 4 ultra performance,
//                         5 custom render scale  (MetalFX; on Windows DLSS or FSR 2)
//   THIEF_RT_UPSCALER     Windows: 0 NVIDIA DLSS, 1 AMD FSR 2
//   THIEF_RT_RR           Windows: 1 DLSS Ray Reconstruction
//   THIEF_RT_SCALE        render scale for modes 0 and 5 (0.25 .. 1)
//   THIEF_RT_LIGHT        light brightness multiplier (default 1)
//   THIEF_RT_SKY          sky brightness (default 1)
//   THIEF_RT_FPS=1        frame rate counter
//   THIEF_RT_FLIP=1       mirror the camera's right vector (diagnostic)
//   THIEF_RT_DEBUG=1      RTGL1 info messages, per-second statistics

#pragma pack(push, 8)
#if defined(__MINGW32__)
// Windows: RTGL1.h's Windows half wants <windows.h>, which can't sit beside
// the engine's headers; its POSIX half loads the DLL as well (dlopen: MSYS2's
// dlfcn). The window's handle comes from win_host.h's SDL helper.
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#pragma push_macro("_WIN32")
#undef _WIN32
#include <RTGL1/RTGL1.h>
#pragma pop_macro("_WIN32")
#include <win_host.h>
// (RTGL1.h's RgWin32SurfaceCreateInfo, without <windows.h>'s types)
struct RgWin32SurfaceCreateInfo { void *hinstance; void *hwnd; };
#else
#define RG_USE_SURFACE_METAL
#include <RTGL1/RTGL1.h>
#endif

#include <SDL2/SDL.h>
#include <SDL2/SDL_metal.h>

#include "../../libsrc/namedres/respanelpic.h"

#include <algorithm>
#include <array>
#include <functional>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <tuple>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <set>
#include <dlfcn.h>
#include <cerrno>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
extern "C" int GetSkyMode(void);              // render.cpp: 0 textures, 1 stars
extern "C" int SkyRendererUseEnhanced(void);  // skyrend.cpp: the clouds-and-moon sky
extern "C" int SkyRendererGetCelestialDir(float dir[3]);   // and where its moon is
#ifdef __APPLE__
// (the Objective-C runtime, declared here: its headers' BOOL is not the engine's)
extern "C" void *objc_getClass(const char *name);
extern "C" void *sel_registerName(const char *name);
extern "C" void objc_msgSend(void);
#endif
#include <limits.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include <resimginfo.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
// SDK headers end with "#pragma pack()", which restores the engine's packing
#pragma pack(8)

#include <render_rt.h>
#include <acoustics.h>
#include "rt_backend_internal.h"
#include "rt_font.h"
extern "C" void PlatformLoadProgress(const char *stage);   // (platform_services.h)
extern "C" float portal_rt_cell_walk(int cell);
extern "C" int portal_rt_light_seen(int light);   // portal.c: the light shines on a cell on screen   // portal.c: feet walked, 0 on screen, < 0 out of reach

extern "C" const char *DarkContentFMPath(void);
extern "C" const char *DarkContentBasePath(void);
extern "C" int g_RenderRTCaptureVertices = 0;
extern "C" int g_RenderRTEmissiveSprite = 0;
extern "C" int g_RenderRTCaptureCalls = 0, g_RenderRTCaptureDropped = 0;
extern "C" int g_RenderRTShadowOnly = 0;
extern "C" int g_RenderRTMaterialFlow;   // (lgd3d/render.c: the texture's material moves layers of it)
extern "C" int g_mdDebugObj, g_mdDebugLeft;   // (md render.c: an inspected object's faces logged)

namespace {

// Dark units are feet.
constexpr float kMetersPerUnit = 0.3048f;

RgInterface rt{};
RgLibraryHandle g_lib = nullptr;
bool g_active = false;
SDL_MetalView g_metalView = nullptr;
SDL_Window *g_sdlWindow = nullptr;
std::string g_rtDir;

struct Settings {
   int upscale = 3;
   float light = 1.0f;
   float sky = 1.0f;
   float skySeen = 20.0f;     // the mission's own sky (the enhanced one) as seen, apart from its light
   float glow = 1.0f;         // light fixtures
   float lavaGlow = 1.0f;     // lava's glow (0 off: lit as the rock is)
   bool effects = true;       // effects' lights: fire elementals, fireballs, flashes, crystals... (fx_lights)
   float fixtureLight = 2.0f; // the light of lamps and torches (lights at a glowing fixture or a flame)
   float smallLamps = 2.0f;   // small lamps (a short reach): this much more, so the light the
                              // game reckons they give -- the light gem's -- shows round them
   float spriteGlow = 1.0f;   // flame sprites' glow (their emission maps)
   float gemMatch = 10.0f;    // feet from a light (of the level's strength) past which the light
                              // gem follows the traced light's 1/distance^2, not the game's 1/distance
   float gemScale = 1.0f;     // the light gem's (and the guards') reading of the traced light, times this
   float gemEase = 0.2f;      // seconds the light gem takes to follow a change of light (0 at once)
   bool materials = true;     // material maps made from the textures (rt_materials.h)
   float bump = 1.0f;         // their bumps' strength
   float parallax = 0.03f;    // parallax depth, in texture widths (0 off)
   bool polish = true;        // polished surfaces mirror the room
   float crevice = 0.6f;      // joints and cracks darkened in the textures' colour
   int texDetail = 1;         // textures' (and their bump maps') sharpness: 0 sharpest, 1 balanced, 2 steady
   int water = 0;             // 0 translucent (as the game), 1 RTGL1 water, 2 opaque
   int gi = 0;                // bounce light: 0 two bounces at half rate,
                              // 1 one bounce, 2 two bounces, 3 one bounce at half rate
   bool volumetric = true;    // haze lit by every light (the High preset's)
   bool thinSeeThrough = true;   // see-through models' faces thinned for the rays (thin_see_through)
   // the mission's sun's (moon's) shadow rays: 0 at every pixel; 1 a pixel of each 2x2
   // block a frame, in a pass of their own, smoothed (RTGL1 0033, ThiefSunShadow); 2 every
   // other frame in tiles (cheaper:
                              // 1-2 fps at Reflections in Red's pond, and it flickered)
   int sunShadows = 1;
   bool moonShafts = false;   // god rays: the haze lit by the moon alone (cheap), when volumetric is off
   float shafts = 1.0f;       // god rays' strength (the haze's light, times this)
   float moon = 0.0f;         // moonlight through the sky's openings, times its base (0 off: its
                              // light bounced off moonlit streets was the noisiest light outdoors)
   int moonAzimuth = -1;      // where the moon is, degrees round from the map's +x (-1: the sky's moon)
   int moonHeight = 50;       // and how high, degrees over the horizon
   float sun = 1.0f;          // a Thief 2 mission's sunlight (its render parameters), times this (0 off)
   bool mfxDenoise = false;   // MetalFX's denoising upscaler in place of the path tracer's denoiser
   int upscaler = 0;          // Windows: the upscaler for upscale 1..5: 0 NVIDIA DLSS, 1 AMD FSR 2
   bool logDetail = false;    // the renderer's running notes in the log (lights coming and going, models, ...); THIEF_RT_LOG_DETAIL=1
   bool rayRecon = false;     // Windows: DLSS Ray Reconstruction in place of the path tracer's denoiser
   int fog = 2;               // the mission's fog: 0 off, 1 light, 2 as the mission, 3 thick
   int dynres = 60;           // dynamic resolution's target fps, 0 off
   int outputHeight = 1800;   // the frame's height in pixels, 0 = the screen's own (Retina);
                              // a screen with fewer: its own
   bool perfLog = false;      // logs/perf.log: where each frame's time goes, every 2 s
   int frameCap = 60;         // the most frames a second (the game's own pacing: 60)
   bool frameGen = false;     // MetalFX frame interpolation: a frame made between each two (macOS 26)
   int reach = 30;            // lights fade out with their walking distance (metres); 0: nearest maxLights
   int maxLights = 64;        // lights given to the path tracer, nearest first; 0 all
   int flicker = 0;           // flickering lights: 0 smoothed, 1 as the game, 2 nearly steady
   bool smoothModels = true;  // models shaded smooth (their normals blended across edges to 60 degrees)
   float ambient = 1.0f;      // the level's ambient light, as a faint glow of every surface
   float ambientFollow = 0.6f; // how far that glow follows the game's own light (0..1): dimmer where the light gem says dark
   float shadowCool = 0.5f;   // how cool and grey the glow is where the game has it dark (0..1)
   float windowLight = 1.0f; // lit windows' own light (0 off)
   int candidates = 12;       // lights tried per pixel and per bounce (RTGL1: no rays, ALU only)
   int neighbours = 5;        // the lamps chosen by this many pixels round each one weighed again (ReSTIR's spatial reuse)
   int evMin = 3;             // eye adaptation's darkest exposure (EV; RTGL1's own 0)
   int darkAdapt = 2;         // the eyes getting used to the dark: up to this many stops brighter (0 off)
   float contrast = 0.1f;     // the tonemapper's contrast (RTGL1's 0.1): more for a display whose blacks are grey (an LCD)
   int response = 0;          // how fast lighting changes show: 0 smooth, 1 quick, 2 instant
   bool rtDetection = true;   // the light gem and the guards go by the ray-traced light
   bool bloom = true;         // the glow around bright light (~0.8 ms at 4K output)
   bool lightFade = true;     // lights entering or leaving the traced set fade
   bool torchShadows = true;
   bool wallOffset = true;    // flat things flush on walls moved off them a little (no speckle)
   float heatHaze = 1.0f;     // the air over torches and fires shimmers (0 off)
   float smoke = 1.0f;        // smoke and steam particles as volumetric smoke, at this density (0: flat sprites)
   int playerBody = 1;        // Garrett's own model: his shadow, and him in mirrors and water (unseen by the camera)
   bool playerLegs = false;   // ...him seen too: his legs and feet looking down, and him in mirrors and
                              // water (off: his shadow only -- the player's call, Nov 2026)
   int shadowAlert = 0;       // the guards notice his shadow (g_PlayerShadowAlert, objlight.c)
   int testMirror = 0;        // inspecting a wall makes its texture a mirror (to see Garrett whole)
   bool fogLit = true;        // the mission's fog lit by the lamps in it, or flat as the game's (smooth, no glow)
   int fogQuality = 1;        // the lit fog's light samples a frame: 1 normal (3), 2 high (5), 3 highest (7)
   float lightSoft = 1.0f;    // a strong lamp's light is a bigger source: no white spot on the wall next to it (0 off)  // a torch's body casts shadows (only its cup lets the flame's light out)
   bool endsAway = true;      // captured models made ready by other threads (EndPool)
   bool steadyFaces = true;   // models' faces seen or shadow-only by a fixed rule, not by the view
   bool reuseModels = true;   // a model unchanged a while: the game does not draw it again (RenderRTObjectReuse)
   bool lightFix = true;      // lights moved out of the walls they sit in
   bool fixturesPass = true;  // a torch or small lamp lets its own light out
   bool lightCull = true;     // skip lights the level's lighting has on no cell near or in view
   float minRoughness = 0.7f; // no surface glossier than this (1: no glossy highlights)
   int debugView = 0;         // 0 off, 1 shadow visibility, 2 direct diffuse, 3 specular, 4 bounce
   float waterAlpha = 0.55f;
   float underwaterClarity = 1.0f;   // how far one sees under water (x 14-22 m to 5%)
   float underwaterHaze = 1.0f;      // the water's own teal glow in the distance (0 off: black)
   float underwaterLift = 1.5f;      // under water, the eyes open up this many stops more (for play)
   float scale = 0.5f;      // render scale for upscale modes 0 and 5
   bool fps = false;
   bool vsync = true;
   float lightSize = 0.25f;
   bool flip = false;
   bool debug = false;
} g_cfg;

float env_float(const char *name, float fallback)
{
   const char *v = getenv(name);
   return v && *v ? (float)atof(v) : fallback;
}

const Settings kDefaults;
// the build as shipped (the launcher's launch.sh: THIEF_RT_SHIPPING=1): the frame counter
// shows the frame rate alone, and the performance log (where a frame's time goes) is out
bool g_shipping = false;

std::string settings_path()
{
#if defined(__MINGW32__)
   if (const char *appData = getenv("APPDATA"); appData && *appData) {
      std::string dir = appData;
      for (char &c : dir)
         if (c == '\\')
            c = '/';
      return dir + "/Dark Engine Restored/rt_settings.txt";
   }
#endif
   const char *home = getenv("HOME");
   if (!home || !*home)
      return "rt_settings.txt";
#if defined(__APPLE__)
   return std::string(home) + "/Library/Application Support/Dark Engine Restored/rt_settings.txt";
#else
   return std::string(home) + "/.config/dark-engine-restored/rt_settings.txt";
#endif
}

// ---- quality presets --------------------------------------------------------
// The settings that cost frame time, set together: Low, Medium, High (the
// defaults: as the game was tuned on an M-series MacBook Pro), Ultra. Every
// other setting (brightness, the look of things) is the player's and no preset
// changes it. The panel's "Quality preset" shows the preset the settings match,
// or Custom; the launcher sets one with THIEF_RT_PRESET (low, medium, high,
// ultra) and reads the one in use from rt_settings.txt (quality_preset).
struct Preset {
   const char *name;
   int upscale, outputHeight, dynres, gi;
   int volumetric;   // 0 off, 1 moonlight's god rays only, 2 every light's
   int reach, maxLights, candidates, neighbours, fogQuality;
   bool fogLit;
   float smoke, parallax;
   bool polish;
   int sunShadows;
};
const Preset kPresets[] = {
   //  name      upscale out   dynres gi vol reach lights cand nbr fogQ fogLit smoke parallax polish sun
   {"Low",       3,  1080, 60, 3, 0, 20, 32,  8,  3, 1, false, 0.0f, 0.0f,  false, 2},
   {"Medium",    3,  1440, 60, 3, 1, 30, 48,  8,  5, 1, true,  1.0f, 0.03f, true,  1},
   {"High",      3,  1800, 60, 0, 2, 30, 64,  12, 5, 1, true,  1.0f, 0.03f, true,  1},
   {"Ultra",     2,  0,    60, 2, 2, 40, 96,  16, 8, 2, true,  1.0f, 0.03f, true,  0},
};
constexpr int kPresetCount = int(sizeof(kPresets) / sizeof(kPresets[0]));
constexpr int kPresetHigh = 2;

void apply_preset(int i)
{
   const Preset &p = kPresets[std::clamp(i, 0, kPresetCount - 1)];
   g_cfg.upscale = p.upscale;
   g_cfg.outputHeight = p.outputHeight;
   g_cfg.dynres = p.dynres;
   g_cfg.gi = p.gi;
   g_cfg.volumetric = p.volumetric == 2;
   g_cfg.moonShafts = p.volumetric == 1;
   g_cfg.reach = p.reach;
   g_cfg.maxLights = p.maxLights;
   g_cfg.candidates = p.candidates;
   g_cfg.neighbours = p.neighbours;
   g_cfg.fogQuality = p.fogQuality;
   g_cfg.fogLit = p.fogLit;
   g_cfg.smoke = p.smoke;
   g_cfg.parallax = p.parallax;
   g_cfg.polish = p.polish;
   g_cfg.sunShadows = p.sunShadows;
}

// what of the settings differs from preset i (empty: they match it)
std::string preset_differences(int i)
{
   const Preset &p = kPresets[i];
   std::string d;
   auto add = [&](bool differs, const char *what) {
      if (differs)
         d += d.empty() ? what : std::string(", ") + what;
   };
   const int vol = g_cfg.volumetric ? 2 : g_cfg.moonShafts ? 1 : 0;
   add(g_cfg.upscale != p.upscale, "upscale");
   add(g_cfg.outputHeight != p.outputHeight, "output_height");
   add(g_cfg.dynres != p.dynres, "dynres");
   add(g_cfg.gi != p.gi, "gi");
   add(vol != p.volumetric, "volumetric");
   add(g_cfg.reach != p.reach, "reach");
   add(g_cfg.maxLights != p.maxLights, "max_lights");
   add(g_cfg.candidates != p.candidates, "light_candidates");
   add(g_cfg.neighbours != p.neighbours, "light_neighbours");
   add(g_cfg.fogQuality != p.fogQuality, "fog_quality");
   add(g_cfg.fogLit != p.fogLit, "fog_lamps");
   add(std::fabs(g_cfg.smoke - p.smoke) > 0.01f, "volumetric_smoke");
   add(std::fabs(g_cfg.parallax - p.parallax) > 0.001f, "parallax");
   add(g_cfg.polish != p.polish, "polish");
   add(g_cfg.sunShadows != p.sunShadows, "sun_shadows");
   return d;
}

// the preset the settings match: 0 Low .. 3 Ultra; -1 none (Custom)
int current_preset()
{
   for (int i = 0; i < kPresetCount; ++i)
      if (preset_differences(i).empty())
         return i;
   return -1;
}

int preset_by_name(const char *name)
{
   for (int i = 0; i < kPresetCount; ++i)
      if (name && !strcasecmp(name, kPresets[i].name))
         return i;
   return -1;
}

constexpr float kDefaultsSpriteGlow = 1.0f;
extern "C" int g_PlayerShadowAlert;   // (src/render/objlight.c: the guards noticing his shadow)

void read_settings(FILE *f, int &version);

void load_settings()
{
   FILE *f = fopen(settings_path().c_str(), "r");
   if (!f)
      return;
   int version = 1;
   read_settings(f, version);
   fclose(f);
   // settings saved before version 2: the flame glow was unused (0.35)
   if (version < 2)
      g_cfg.spriteGlow = kDefaultsSpriteGlow;
   // (in the log, so a value changed in the panel can be found again)
   fprintf(stderr, "RT: settings at start: upscale %d, output height %d, dynamic resolution %d fps, light %.3f, "
                   "ambient %.2fx, sky %.3f, light size %.3f, glow %.3f, flame glow %.3f, bounces %d, volumetric %d, "
                   "bloom %d, materials %d, bump %.2f, crevice %.2f, parallax %.3f, polish %d, water %d, reach %d, "
                   "lights tried %d, frame cap %d\n",
           g_cfg.upscale, g_cfg.outputHeight, g_cfg.dynres, g_cfg.light, g_cfg.ambient, g_cfg.sky, g_cfg.lightSize,
           g_cfg.glow, g_cfg.spriteGlow, g_cfg.gi, int(g_cfg.volumetric), int(g_cfg.bloom), int(g_cfg.materials),
           g_cfg.bump, g_cfg.crevice, g_cfg.parallax, int(g_cfg.polish), g_cfg.water, g_cfg.reach, g_cfg.candidates,
           g_cfg.frameCap);
}

// (each "key = value" of a settings file, or a test script's: RenderRTTestSet)
void read_settings(FILE *f, int &version)
{
   char key[64];
   float value;
   while (fscanf(f, " %63[a-z_] = %f", key, &value) == 2) {
      const std::string k = key;
      if (k == "upscale") g_cfg.upscale = std::clamp(int(value), 0, 5);
      else if (k == "upscaler") g_cfg.upscaler = std::clamp(int(value), 0, 1);
      else if (k == "ray_reconstruction") g_cfg.rayRecon = value != 0;
      else if (k == "log_detail") g_cfg.logDetail = value != 0;
      else if (k == "scale") g_cfg.scale = std::clamp(value, 0.25f, 1.0f);
      else if (k == "fps") g_cfg.fps = value != 0;
      else if (k == "vsync") g_cfg.vsync = value != 0;
      else if (k == "light") g_cfg.light = std::clamp(value, 0.05f, 20.0f);
      else if (k == "sky") g_cfg.sky = std::clamp(value, 0.0f, 20.0f);
      else if (k == "sky_seen") g_cfg.skySeen = std::clamp(value, 0.25f, 100.0f);
      else if (k == "light_size") g_cfg.lightSize = std::clamp(value, 0.02f, 2.0f);
      else if (k == "glow") g_cfg.glow = std::clamp(value, 0.0f, 10.0f);
      else if (k == "lava_glow") g_cfg.lavaGlow = std::clamp(value, 0.0f, 4.0f);
      else if (k == "effects") g_cfg.effects = value != 0.0f;
      else if (k == "water") g_cfg.water = std::clamp(int(value), 0, 2);
      else if (k == "fixture_light") g_cfg.fixtureLight = std::clamp(value, 0.25f, 6.0f);
      else if (k == "small_lamps") g_cfg.smallLamps = std::clamp(value, 1.0f, 6.0f);
      else if (k == "gem_match_ft") g_cfg.gemMatch = std::clamp(value, 0.0f, 100.0f);
      else if (k == "gem_scale") g_cfg.gemScale = std::clamp(value, 0.1f, 10.0f);
      else if (k == "gem_ease_s") g_cfg.gemEase = std::clamp(value, 0.0f, 2.0f);
      else if (k == "sprite_glow") g_cfg.spriteGlow = std::clamp(value, 0.0f, 10.0f);
      else if (k == "gi") g_cfg.gi = std::clamp(int(value), 0, 3);
      else if (k == "volumetric") g_cfg.volumetric = value != 0;
      else if (k == "moon_shafts") g_cfg.moonShafts = value != 0;
      else if (k == "sun_shadows") g_cfg.sunShadows = std::clamp(int(value), 0, 2);
      else if (k == "thin_see_through") g_cfg.thinSeeThrough = value != 0;
      else if (k == "god_ray_strength") g_cfg.shafts = std::clamp(value, 0.1f, 8.0f);
      else if (k == "moon") g_cfg.moon = std::clamp(value, 0.0f, 8.0f);
      else if (k == "moon_azimuth") g_cfg.moonAzimuth = value < 0 ? -1 : int(value) % 360;
      else if (k == "moon_height") g_cfg.moonHeight = std::clamp(int(value), 10, 90);
      else if (k == "sun") g_cfg.sun = std::clamp(value, 0.0f, 4.0f);
      else if (k == "metalfx_denoiser") g_cfg.mfxDenoise = value != 0;
      else if (k == "fog") g_cfg.fog = std::clamp(int(value), 0, 3);
      else if (k == "fog_lamps") g_cfg.fogLit = value != 0;
      else if (k == "fog_quality") g_cfg.fogQuality = std::clamp(int(value), 1, 3);
      else if (k == "materials") g_cfg.materials = value != 0;
      else if (k == "bump") g_cfg.bump = std::clamp(value, 0.0f, 4.0f);
      else if (k == "parallax") g_cfg.parallax = std::clamp(value, 0.0f, 0.1f);
      else if (k == "polish") g_cfg.polish = value != 0;
      else if (k == "crevice") g_cfg.crevice = std::clamp(value, 0.0f, 1.0f);
      else if (k == "texture_detail") g_cfg.texDetail = std::clamp(int(value), 0, 2);
      else if (k == "settings_version") version = int(value);
      else if (k == "dynres") g_cfg.dynres = std::clamp(int(value), 0, 240);
      else if (k == "reach") g_cfg.reach = std::clamp(int(value), 0, 90);
      else if (k == "max_lights") g_cfg.maxLights = std::clamp(int(value), 0, 4096);
      else if (k == "flicker") g_cfg.flicker = std::clamp(int(value), 0, 2);
      else if (k == "smooth_models") g_cfg.smoothModels = value != 0;
      else if (k == "light_candidates") g_cfg.candidates = std::clamp(int(value), 4, 32);
      else if (k == "light_neighbours") g_cfg.neighbours = std::clamp(int(value), 0, 8);
      else if (k == "window_light") g_cfg.windowLight = std::clamp(float(value), 0.0f, 4.0f);
      else if (k == "ev_min") g_cfg.evMin = std::clamp(int(value), 0, 7);
      else if (k == "dark_adapt") g_cfg.darkAdapt = std::clamp(int(value), 0, 3);
      else if (k == "contrast") g_cfg.contrast = std::clamp(value, 0.0f, 1.0f);
      else if (k == "light_response") g_cfg.response = std::clamp(int(value), 0, 2);
      else if (k == "rt_detection") g_cfg.rtDetection = value != 0;
      else if (k == "bloom") g_cfg.bloom = value != 0;
      else if (k == "light_fade") g_cfg.lightFade = value != 0;
      else if (k == "models_away") g_cfg.endsAway = value != 0;
      else if (k == "steady_faces") g_cfg.steadyFaces = value != 0;
      else if (k == "reuse_models") g_cfg.reuseModels = value != 0;
      else if (k == "torch_shadows") g_cfg.torchShadows = value != 0;
      else if (k == "wall_offset") g_cfg.wallOffset = value != 0;
      else if (k == "underwater_clarity") g_cfg.underwaterClarity = std::clamp(value, 0.2f, 5.0f);
      else if (k == "underwater_haze") g_cfg.underwaterHaze = std::clamp(value, 0.0f, 4.0f);
      else if (k == "underwater_brighter") g_cfg.underwaterLift = std::clamp(value, 0.0f, 3.0f);
      else if (k == "heat_haze") g_cfg.heatHaze = std::clamp(value, 0.0f, 3.0f);
      else if (k == "volumetric_smoke") g_cfg.smoke = std::clamp(value, 0.0f, 4.0f);
      // (the test, the double shown ahead of you, is never kept: on)
      else if (k == "player_body") g_cfg.playerBody = std::clamp(int(value), 0, 2);   // (2: the test, never saved)
      else if (k == "player_seen") g_cfg.playerLegs = value != 0;   // (player_legs, on by default before, read no more)
      else if (k == "shadow_alert") g_cfg.shadowAlert = std::clamp(int(value), 0, 1);
      else if (k == "light_soft") g_cfg.lightSoft = std::clamp(value, 0.0f, 4.0f);
      else if (k == "light_fix") g_cfg.lightFix = value != 0;
      else if (k == "fixtures_pass") g_cfg.fixturesPass = value != 0;
      else if (k == "ambient") g_cfg.ambient = std::clamp(value, 0.0f, 20.0f);
      else if (k == "ambient_follows_light") g_cfg.ambientFollow = std::clamp(value, 0.0f, 1.0f);
      else if (k == "shadow_cool") g_cfg.shadowCool = std::clamp(value, 0.0f, 1.0f);
      else if (k == "light_cull") g_cfg.lightCull = value != 0;
      else if (k == "min_roughness") g_cfg.minRoughness = std::clamp(value, 0.0f, 1.0f);
      else if (k == "output_height") g_cfg.outputHeight = std::clamp(int(value), 0, 4320);
      else if (k == "perf_log") g_cfg.perfLog = value != 0;
      else if (k == "frame_cap") g_cfg.frameCap = std::clamp(int(value), 30, 240);
      else if (k == "frame_generation") g_cfg.frameGen = value != 0;
   }
}

void save_settings()
{
   const std::string path = settings_path();
   // the folder normally exists already (the game path is remembered there)
   const std::string dir = path.substr(0, path.rfind('/'));
   mkdir(dir.c_str(), 0755);
   FILE *f = fopen(path.c_str(), "w");
   if (!f)
      return;
   fprintf(f, "upscale = %d\nscale = %.2f\nfps = %d\nvsync = %d\nlight = %.3f\nsky = %.3f\n"
              "light_size = %.3f\nglow = %.3f\nwater = %d\nsprite_glow = %.3f\ngi = %d\n"
              "volumetric = %d\ndynres = %d\nmax_lights = %d\nmin_roughness = %.2f\nlight_cull = %d\nflicker = %d\nambient = %.3f\nsmooth_models = %d\nfixtures_pass = %d\nlight_fix = %d\nlight_response = %d\nev_min = %d\nlight_candidates = %d\nsteady_faces = %d\nlight_fade = %d\nbloom = %d\nrt_detection = %d\nreach = %d\noutput_height = %d\nperf_log = %d\nframe_cap = %d\nfog = %d\nmaterials = %d\nbump = %.2f\nparallax = %.3f\npolish = %d\ncrevice = %.2f\nfixture_light = %.2f\nsettings_version = 2\n",
           g_cfg.upscale, g_cfg.scale, int(g_cfg.fps), int(g_cfg.vsync), g_cfg.light, g_cfg.sky,
           g_cfg.lightSize, g_cfg.glow, g_cfg.water, g_cfg.spriteGlow, g_cfg.gi,
           int(g_cfg.volumetric), g_cfg.dynres, g_cfg.maxLights, g_cfg.minRoughness,
           int(g_cfg.lightCull), g_cfg.flicker, g_cfg.ambient, int(g_cfg.smoothModels),
           int(g_cfg.fixturesPass), int(g_cfg.lightFix), g_cfg.response, g_cfg.evMin,
           g_cfg.candidates, int(g_cfg.steadyFaces), int(g_cfg.lightFade), int(g_cfg.bloom), int(g_cfg.rtDetection), g_cfg.reach, g_cfg.outputHeight, int(g_cfg.perfLog), g_cfg.frameCap, g_cfg.fog, int(g_cfg.materials), g_cfg.bump, g_cfg.parallax, int(g_cfg.polish), g_cfg.crevice, g_cfg.fixtureLight);
   fprintf(f, "upscaler = %d\nray_reconstruction = %d\nlog_detail = %d\n", g_cfg.upscaler, int(g_cfg.rayRecon), int(g_cfg.logDetail));
   fprintf(f, "window_light = %.2f\n", g_cfg.windowLight);
   fprintf(f, "ambient_follows_light = %.2f\n", g_cfg.ambientFollow);
   fprintf(f, "shadow_cool = %.2f\n", g_cfg.shadowCool);
   fprintf(f, "small_lamps = %.2f\n", g_cfg.smallLamps);
   fprintf(f, "gem_match_ft = %.1f\n", g_cfg.gemMatch);
   fprintf(f, "gem_scale = %.3f\n", g_cfg.gemScale);
   fprintf(f, "sky_seen = %.2f\n", g_cfg.skySeen);
   fprintf(f, "texture_detail = %d\n", g_cfg.texDetail);
   fprintf(f, "dark_adapt = %d\n", g_cfg.darkAdapt);
   fprintf(f, "contrast = %.2f\n", g_cfg.contrast);
   fprintf(f, "sun = %.2f\n", g_cfg.sun);
   fprintf(f, "sun_shadows = %d\n", g_cfg.sunShadows);
   fprintf(f, "thin_see_through = %d\n", int(g_cfg.thinSeeThrough));
   fprintf(f, "underwater_brighter = %.1f\n", g_cfg.underwaterLift);
   fprintf(f, "frame_generation = %d\n", int(g_cfg.frameGen));
   fprintf(f, "moon_shafts = %d\ngod_ray_strength = %.2f\nmoon = %.2f\nmoon_azimuth = %d\nmoon_height = %d\nmetalfx_denoiser = %d\n",
           int(g_cfg.moonShafts), g_cfg.shafts, g_cfg.moon, g_cfg.moonAzimuth, g_cfg.moonHeight, int(g_cfg.mfxDenoise));
   fprintf(f, "gem_ease_s = %.2f\n", g_cfg.gemEase);
   fprintf(f, "volumetric_smoke = %.2f\n", g_cfg.smoke);
   fprintf(f, "player_body = %d\n", g_cfg.playerBody == 2 ? 1 : g_cfg.playerBody);
   fprintf(f, "player_seen = %d\n", int(g_cfg.playerLegs));
   fprintf(f, "shadow_alert = %d\n", g_cfg.shadowAlert);
   fprintf(f, "fog_lamps = %d\n", int(g_cfg.fogLit));
   fprintf(f, "fog_quality = %d\n", g_cfg.fogQuality);
   fprintf(f, "light_neighbours = %d\n", g_cfg.neighbours);
   fprintf(f, "reuse_models = %d\n", int(g_cfg.reuseModels));
   fprintf(f, "lava_glow = %.2f\neffects = %d\n", g_cfg.lavaGlow, int(g_cfg.effects));
   // (for the launcher: the preset these settings are, 1 Low .. 4 Ultra, 0 Custom; not read back)
   fprintf(f, "quality_preset = %d\n", current_preset() + 1);
   fclose(f);
}

// the settings panel and frame counter
struct Ui {
   bool open = false;
   int row = 0;
   bool fontProvided = false;
   double hintUntil = -1;     // the "Cmd+, settings" hint, after the first scene
   double windowStart = 0, lastPresent = 0;
   int windowFrames = 0;
   double fps = 0, frameMs = 0, worstMs = 0, windowWorst = 0;
   // where a frame's time goes, averaged over the same window: the game's own
   // work, waiting in rgStartFrame for the GPU, submitting in rgDrawFrame
   double waitSum = 0, drawSum = 0, waitMs = 0, drawMs = 0, captureSum = 0, captureMs = 0;
   double prepSum = 0, prepMs = 0;   // the game's preparations for the ray tracer
   std::string status;        // a line shown in the panel for a while
   double statusUntil = 0;
   int scroll = 0;            // first row shown, when the rows do not all fit
} g_ui;

// ---- textures ----------------------------------------------------------

namespace rtmat { struct Class; }

struct MatJob;

struct RtTexture {
   uint32_t serial = 0;
   char name[160] = {};
   // the image it was made from (resimginfo.h): its path and material file
   std::string source;
   float illumStrength = 0.0f;
   std::string illumMap;
   // what its material maps make it (rt_materials.h)
   bool polished = false, glows = false, mapsNone = false;
   const rtmat::Class *cls = nullptr;   // its material class (rt_materials.h)
   float glow = 0.0f;
   int width = 0, height = 0;
   std::vector<uint8_t> rgba;
   bool dirty = true;      // pixels changed since RTGL1 got them
   // to be given again for a changed setting (crevices): a few a frame, as
   // it was until then (all at once froze the game for a second or more)
   bool restyle = false;
   bool provided = false;  // RTGL1 has a texture of this name
   bool hasAlpha = false;  // any texel not fully opaque
   bool cutout = false;    // any texel see-through (alpha < 50%)
   bool soft = false;      // its alpha a soft gradient, not a cut-out (a soot mark, a stain)
   bool solidSoft = false; // soft, but a coloured shape, mostly over half opaque (the HD Mod's moss:
                           // 80% opaque throughout): cut out at half, and lit, not a stain drawn unlit
   bool white = false;     // the 1x1 white "no texture" texture
   // its material maps being made (off the main thread), until they are done
   // it is given to RTGL1 as it is, under its plain name
   std::shared_ptr<MatJob> job;
   // a hash of its pixels, for flame_texture (made once, not every frame)
   uint32_t pixelHash = 0;
   bool pixelHashValid = false;
   // its colour on average where it is not see-through (a flame picture's
   // orange), with pixelHash
   float mean[3] = {1, 1, 1};
   // a lit window's: how much of it is lit pane, and the pane's colour (0..1)
   float paneFrac = -1.0f;
   float paneRgb[3] = {1, 1, 1};
};

void settle_job(RtTexture &t, bool keepPixels = true);

uint32_t g_textureSerial = 0;
std::deque<RtTexture> g_textures;   // never freed: world groups refer to them
std::vector<RtTexture *> g_freeTextures;
RtTexture *g_bound[2] = {};
int g_blend = kRenderBackendBlendOpaque;
bool g_alphaTest = false;

// The colour under a see-through texel is never meant to be seen, but the
// path tracer's filtering blends it into the edge of what is: an 8-bit
// texture's see-through colour 0 is often magenta (Black Parade's lily
// pads: a violet rim round every leaf), a PNG's often white or black. Each
// see-through texel takes the colour of the solid ones next to it, spread
// outward a few texels (for the smaller mip levels), the rest the solid
// part's average. (Only texels wholly see-through: a pane's half see-through
// colour is seen.)
void bleed_edges(std::vector<uint8_t> &rgba, int w, int h)
{
   const size_t n = size_t(w) * h;
   std::vector<uint8_t> done(n);   // 1: has a colour to give; 2: queued
   double sum[3] = {0, 0, 0};
   size_t solid = 0;
   for (size_t i = 0; i < n; ++i)
      if (rgba[i * 4 + 3] > 0) {   // (half see-through: its colour is seen, kept)
         done[i] = 1;
         for (int k = 0; k < 3; ++k)
            sum[k] += rgba[i * 4 + k];
         ++solid;
      }
   if (solid == 0 || solid == n)
      return;
   // the see-through texels next to a solid one, then next to those...
   auto queue_around = [&](size_t i, std::vector<size_t> &q) {
      const int x = int(i % size_t(w)), y = int(i / size_t(w));
      for (int dy = -1; dy <= 1; ++dy)
         for (int dx = -1; dx <= 1; ++dx) {
            const int xx = x + dx, yy = y + dy;
            if (xx < 0 || yy < 0 || xx >= w || yy >= h)
               continue;
            const size_t j = size_t(yy) * w + xx;
            if (done[j] == 0) {
               done[j] = 2;
               q.push_back(j);
            }
         }
   };
   std::vector<size_t> front, next;
   for (size_t i = 0; i < n; ++i)
      if (done[i] == 1) {
         const int x = int(i % size_t(w)), y = int(i / size_t(w));
         bool rim = false;
         for (int dy = -1; dy <= 1 && !rim; ++dy)
            for (int dx = -1; dx <= 1 && !rim; ++dx) {
               const int xx = x + dx, yy = y + dy;
               rim = xx >= 0 && yy >= 0 && xx < w && yy < h && done[size_t(yy) * w + xx] == 0;
            }
         if (rim)
            queue_around(i, front);
      }
   for (int pass = 0; pass < 8 && !front.empty(); ++pass) {
      for (size_t i : front) {
         const int x = int(i % size_t(w)), y = int(i / size_t(w));
         int c[3] = {0, 0, 0}, m = 0;
         for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
               const int xx = x + dx, yy = y + dy;
               if ((dx | dy) == 0 || xx < 0 || yy < 0 || xx >= w || yy >= h)
                  continue;
               const size_t j = size_t(yy) * w + xx;
               if (done[j] != 1)
                  continue;
               for (int k = 0; k < 3; ++k)
                  c[k] += rgba[j * 4 + k];
               ++m;
            }
         if (m)
            for (int k = 0; k < 3; ++k)
               rgba[i * 4 + k] = uint8_t(c[k] / m);
      }
      next.clear();
      for (size_t i : front)
         done[i] = 1;   // filled: a colour to give the next ring
      for (size_t i : front)
         queue_around(i, next);
      front.swap(next);
   }
   for (size_t i : front)
      done[i] = 0;
   for (size_t i = 0; i < n; ++i)
      if (!done[i])
         for (int k = 0; k < 3; ++k)
            rgba[i * 4 + k] = uint8_t(sum[k] / double(solid));
}

void copy_pixels(RtTexture &t, int width, int height, const void *rgba, int rowBytes)
{
   settle_job(t, false);   // (a job reads the pixels: given them, if it is being made)
   t.pixelHashValid = false;
   t.width = width;
   t.height = height;
   t.rgba.resize(size_t(width) * height * 4);
   bool alpha = false, cutout = false;
   for (int y = 0; y < height; ++y) {
      const uint8_t *src = static_cast<const uint8_t *>(rgba) + size_t(y) * rowBytes;
      uint8_t *dst = t.rgba.data() + size_t(y) * width * 4;
      memcpy(dst, src, size_t(width) * 4);
      if (!cutout)
         for (int x = 0; x < width; ++x) {
            const uint8_t a = dst[x * 4 + 3];
            if (a != 255) alpha = true;
            if (a < 128) { cutout = true; break; }
         }
   }
   t.hasAlpha = alpha;
   t.cutout = cutout;
   // soft: most of what is not clear is partly see-through -- a smudge of
   // soot behind a torch (Reflections in Red's scorch2: two thirds), not
   // leaves or a grate (opaque, with a thin soft edge at most)
   t.soft = false;
   if (cutout) {
      size_t some = 0, part = 0;
      for (size_t i = 3; i < t.rgba.size(); i += 4) {
         const uint8_t a = t.rgba[i];
         if (a >= 16) {
            ++some;
            if (a < 224)
               ++part;
         }
      }
      t.soft = some > 0 && part * 2 > some;
   }
   t.solidSoft = false;
   if (t.soft) {
      size_t some = 0, half = 0;
      double c[3] = {0, 0, 0};
      for (size_t i = 0; i + 3 < t.rgba.size(); i += 4) {
         const uint8_t a = t.rgba[i + 3];
         if (a < 16)
            continue;
         ++some;
         if (a >= 128) {
            ++half;
            for (int k = 0; k < 3; ++k)
               c[k] += t.rgba[i + k];
         }
      }
      if (some > 0 && half * 10 >= some * 8) {
         const double hi = std::max({c[0], c[1], c[2]}), lo = std::min({c[0], c[1], c[2]});
         t.solidSoft = hi > 0 && hi - lo > 0.35 * hi;   // (a soot mark is grey: still a stain)
      }
   }
   if (alpha)
      bleed_edges(t.rgba, width, height);
   t.white = width == 1 && height == 1 && t.rgba[0] == 255 && t.rgba[1] == 255 &&
             t.rgba[2] == 255 && t.rgba[3] == 255;
   t.dirty = true;
}

#include "rt_materials.h"

// RTGL1 names in use, and by how many textures: the same picture (named by
// its file and pixels) loaded twice shares one, and is taken back from RTGL1
// when the last of them goes
std::unordered_map<std::string, int> g_nameRefs;

void release_name(const char *name)
{
   auto it = g_nameRefs.find(name);
   if (it == g_nameRefs.end())
      return;
   if (--it->second <= 0) {
      if (g_active)
         rt.rgMarkOriginalTextureAsDeleted(name);
      g_nameRefs.erase(it);
   }
}

std::string g_matDir;

extern "C" int DarkImageResourceRGBA(const char *path, unsigned char **rgba, int *w, int *h);   // (drkitempic.cpp)

// a NewDark illum_map, by its resource path: in the fan mission, then the game
std::vector<uint8_t> *illum_image(const std::string &path, int &w, int &h)
{
   static std::unordered_map<std::string, std::pair<std::vector<uint8_t>, std::pair<int, int>>> s_cache;
   auto it = s_cache.find(path);
   if (it == s_cache.end()) {
      std::vector<uint8_t> px;
      int iw = 0, ih = 0;
      const char *roots[] = {DarkContentFMPath(), DarkContentBasePath()};
      bool ok = false;
      for (const char *root : roots) {
         if (!root || !*root)
            continue;
         ok = rtmat::read_png(std::string(root) + "/" + path + ".png", px, iw, ih);
         if (ok)
            break;
      }
      if (!ok) {
         // (Nightdive's are DDS files -- the Tarnished Mirror's lit windows:
         // found as the game finds its textures)
         unsigned char *rgba = nullptr;
         if (DarkImageResourceRGBA(path.c_str(), &rgba, &iw, &ih) && rgba) {
            px.assign(rgba, rgba + size_t(iw) * ih * 4);
            free(rgba);
            ok = true;
         }
      }
      if (!ok)
         fprintf(stderr, "RT: material glow map %s not found\n", path.c_str());
      it = s_cache.emplace(path, std::make_pair(std::move(px), std::make_pair(iw, ih))).first;
   }
   w = it->second.second.first;
   h = it->second.second.second;
   return it->second.first.empty() ? nullptr : &it->second.first;
}

// ---- material maps, made off the main thread --------------------------------
//
// Making a texture's maps takes a while (an HD pack's 2048 texture: a second or
// so), and a mission has hundreds of textures: made as the first frame drew
// them, the game stood still for minutes. So each is made by a pool of
// threads; the texture is shown as it is meanwhile, and with its maps and its
// crevices from the frame after they are done. A small texture whose maps
// are made already is done at once (no frame without its bumps).

// this frame's texture work on the main thread (perf.log's slow frames)
double g_frameTexSeconds = 0;
int g_frameRestyles = 0;   // textures given again this frame for a changed setting
int g_frameTexGiven = 0, g_frameMapsInline = 0;
std::string g_frameTexNames;   // the first of them

constexpr int kAlbedoMax = 1024;

struct MatJob {
   // what it is made from: the texture's pixels stay as they are while the job
   // lives (settle_job before they change)
   const uint8_t *rgba = nullptr;
   int w = 0, h = 0;
   const rtmat::Class *cls = nullptr;
   std::string source, illumMap;
   const std::vector<uint8_t> *glowMap = nullptr;
   int gw = 0, gh = 0;
   float illumStrength = 0.0f, crevice = 0.0f;
   // a window's glass mask (<rt>/glass/<texture>.png): only its white part
   // mirrors, the frame and the wall around it do not
   std::vector<uint8_t> glass;
   int glw = 0, glh = 0;
   // what it makes
   char name[160] = {};
   rtmat::Result result;
   std::vector<uint8_t> creviced;   // its picture as given to RTGL1 (empty: the texture's own)
   std::vector<uint8_t> upscaled;   // stained glass: its picture made 4x as large (rt_materials.h scale2x)
   int cw = 0, ch = 0;
   // for the OpenGL renderer (GlMaterialStart): its normal map read back
   bool glNormal = false;
   std::vector<uint8_t> normal;
   int nw = 0, nh = 0;
   // 0 waiting, 1 being made, 2 done, 3 given up
   std::atomic<int> state{0};
   // the pixels it is made from, when their texture let go of them while it
   // was being made (settle_job): kept until it is done
   std::vector<uint8_t> keep;
};

// a texture of a model's (obj/..., mesh/...), not the world's (fam/...)
bool model_texture(const std::string &source)
{
   auto starts = [&source](const char *p) {
      const size_t n = strlen(p);
      return source.size() > n && strncasecmp(source.c_str(), p, n) == 0;
   };
   return starts("obj/") || starts("obj\\") || starts("mesh/") || starts("mesh\\");
}

// the job's RTGL1 name (its file, a hash of its pixels and class)
void job_name(MatJob &j)
{
   uint32_t h = rtmat::fnv(j.rgba, size_t(j.w) * j.h * 4);
   h = rtmat::fnv(&j.w, sizeof(j.w), h);
   h ^= j.cls->hash * 0x9e3779b1u;
   h ^= rtmat::kMapsVersion * 0x85ebca6bu;
   if (j.cls->polish > 0)
      h ^= 0x5bd1e995u;   // (polished: smoother bumps since maps version 4)
   if (std::min(j.w, j.h) < 384)
      h ^= 0x27d4eb2fu;   // (small textures: sharper bumps since maps version 4)
   h ^= uint32_t(j.crevice * 20.0f + 0.5f) * 0xc2b2ae35u;
   if (j.illumStrength > 0)
      h = rtmat::fnv(j.illumMap.data(), j.illumMap.size(), h ^ uint32_t(j.illumStrength * 1000.0f));
   if (j.glowMap)
      h ^= 0x1f3d5b79u;   // (its glow map read: a DDS one was missed, its glow guessed)
   if (j.cls->stained && std::max(j.w, j.h) < 256)
      h ^= 0x5c41e2b7u;   // (its maps made from its picture 4x as large)
   if (!j.glass.empty())
      h = rtmat::fnv(j.glass.data(), j.glass.size(), h ^ 0x9a55u);
   if (model_texture(j.source))
      h ^= 0x3c6ef372u;   // (a model's: its height map level since maps version 4)
   // (no dots: RTGL1 takes what follows the last dot for an extension and
   // drops it, and then finds none of the maps)
   snprintf(j.name, sizeof(j.name), "m_%s_%08x", rtmat::file_safe(j.source).c_str(), h);
}

// The path tracer's own texture made by the thread that made the maps (its
// library's patch 0036: the maps decoded, the uploads queued), so that giving
// it on the main thread is only a name put in a table: 3 to 10 ms each there
// before, hundreds of them in a mission's first seconds. Not while the path
// tracer closes (g_prepareLock).
std::shared_mutex g_prepareLock;
bool g_prepareOpen = false;

void prepare_ahead(const char *name, const uint8_t *pixels, int w, int h)
{
   std::shared_lock<std::shared_mutex> open(g_prepareLock);
   if (!g_prepareOpen || !g_lib || !pixels || w <= 0 || h <= 0)
      return;
   using Fn = void (*)(const RgOriginalTextureInfo *);
   static const Fn fn = reinterpret_cast<Fn>(dlsym(g_lib, "rgThiefPrepareTexture"));
   if (!fn)
      return;
   auto details = RgOriginalTextureDetailsEXT{
      .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_DETAILS_EXT,
      .pNext = nullptr,
      .flags = 0,
      .format = RG_FORMAT_R8G8B8A8_SRGB,
   };
   auto info = RgOriginalTextureInfo{
      .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_INFO,
      .pNext = &details,
      .pTextureName = name,
      .pPixels = pixels,
      .size = {uint32_t(w), uint32_t(h)},
      .filter = RG_SAMPLER_FILTER_AUTO,
      .addressModeU = RG_SAMPLER_ADDRESS_MODE_REPEAT,
      .addressModeV = RG_SAMPLER_ADDRESS_MODE_REPEAT,
   };
   fn(&info);
}

void make_maps(MatJob &j);

void run_job(MatJob &j)
{
   make_maps(j);
   if (!j.glNormal) {
      if (j.creviced.empty())
         prepare_ahead(j.name, j.rgba, j.w, j.h);
      else
         prepare_ahead(j.name, j.creviced.data(), j.cw, j.ch);
   }
}

void make_maps(MatJob &j)
{
   if (!j.name[0])
      job_name(j);
   // Stained glass, a small picture across a big window (64 x 128 for a
   // window two metres high): its panes and lead smeared into each other.
   // Made 4x as large first, its edges kept sharp (Scale2x twice), and its
   // maps -- its glow above all -- made from that.
   if (j.cls->stained && std::max(j.w, j.h) < 256 && j.w >= 4 && j.h >= 4) {
      std::vector<uint8_t> twice = rtmat::scale2x(j.rgba, j.w, j.h);
      j.upscaled = rtmat::scale2x(twice.data(), j.w * 2, j.h * 2);
      j.cw = j.w * 4;
      j.ch = j.h * 4;
      j.result = rtmat::prepare(g_matDir, j.name, *j.cls, j.upscaled.data(), j.cw, j.ch,
                                j.glowMap, j.gw, j.gh, j.illumStrength, nullptr, 0, 0);
      j.creviced = std::move(j.upscaled);
      return;
   }
   j.result = rtmat::prepare(g_matDir, j.name, *j.cls, j.rgba, j.w, j.h,
                             j.glowMap, j.gw, j.gh, j.illumStrength,
                             j.glass.empty() ? nullptr : &j.glass, j.glw, j.glh,
                             model_texture(j.source));
   if (j.glNormal) {
      // (the OpenGL renderer wants only the normal map)
      if (j.result.none || !rtmat::read_png(g_matDir + "/" + j.name + "_n.png", j.normal, j.nw, j.nh))
         j.normal.clear();
      return;
   }
   // crevices darkened in its colour (rt_materials.h)
   if (j.crevice > 0.0f && !j.result.none && j.cls->bump > 0) {
      j.creviced.assign(j.rgba, j.rgba + size_t(j.w) * j.h * 4);
      rtmat::crevice_albedo(j.creviced, j.w, j.h, *j.cls, j.crevice);
   }
   j.cw = j.w;
   j.ch = j.h;
   // at most kAlbedoMax across: the path tracer traces some 1000 pixels
   // across, and an HD pack's 2048 textures cost their upload (a hitch) and
   // 16 MB each for detail it never shows
   if (std::max(j.w, j.h) > kAlbedoMax) {
      std::vector<uint8_t> small;
      const uint8_t *src = j.creviced.empty() ? j.rgba : j.creviced.data();
      const uint8_t *out = rtmat::shrink(src, j.w, j.h, kAlbedoMax, small, j.cw, j.ch);
      j.creviced.assign(out, out + size_t(j.cw) * j.ch * 4);
   }
}

struct MatPool {
   std::mutex m;
   std::condition_variable cv;
   std::deque<std::shared_ptr<MatJob>> queue;
   unsigned threads = 0;

   void push(std::shared_ptr<MatJob> job)
   {
      {
         std::lock_guard<std::mutex> lock(m);
         queue.push_back(std::move(job));
      }
      if (!threads) {
         // (left running to the end: the pool is never freed)
         const unsigned cores = std::thread::hardware_concurrency();
         threads = std::clamp(cores > 2 ? cores - 2 : 1u, 1u, 8u);
         for (unsigned i = 0; i < threads; ++i)
            std::thread([this] { work(); }).detach();
      }
      cv.notify_one();
   }

   void work()
   {
      for (;;) {
         std::shared_ptr<MatJob> job;
         {
            std::unique_lock<std::mutex> lock(m);
            cv.wait(lock, [this] { return !queue.empty(); });
            job = std::move(queue.front());
            queue.pop_front();
         }
         int waiting = 0;
         if (!job->state.compare_exchange_strong(waiting, 1))
            continue;   // given up
         run_job(*job);
         job->state.store(2);
      }
   }

   size_t waiting()
   {
      std::lock_guard<std::mutex> lock(m);
      return queue.size();
   }
};

MatPool &mat_pool()
{
   static MatPool *s_pool = new MatPool;   // (never freed: its threads run on)
   return *s_pool;
}

// The texture's job given up (or waited for, when it is being made): its
// pixels are about to change or go.
// A job being made keeps going on its own: it is given the pixels (the
// texture's are about to change or go), and its result is not taken. Waiting
// for it instead, a mission's textures let go of together (Escape to the
// menu: every texture freed) waited for each one being made in turn while
// the threads took up the next: the whole queue, 25 seconds of a frozen game.
void settle_job(RtTexture &t, bool keepPixels)
{
   if (!t.job)
      return;
   int waiting = 0;
   if (!t.job->state.compare_exchange_strong(waiting, 3)) {
      if (keepPixels) {
         while (t.job->state.load() == 1)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } else if (t.job->state.load() == 1 && t.job->rgba == t.rgba.data()) {
         // (the vector's buffer moves with it: the job's pointer stays good)
         t.job->keep = std::move(t.rgba);
         t.rgba.clear();
      } else {
         while (t.job->state.load() == 1)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
   }
   t.job.reset();
}

// A model's animated texture -- its frames grass_, grass_1 ... grass_98 (NewDark's,
// from the image's name), in an object's or a mesh's folder: the frames' one
// name (the path without the frame's number), else false. The Thief II HD Mod's
// grass and leaves sway through 50 to 98 such frames of 1024 or 2048 pixels.
// (Only models': a world texture named wall_2 is a texture of its own.)
bool anim_family(const std::string &source, std::string *family)
{
   std::string s = source;
   for (char &ch : s)
      ch = ch == '\\' ? '/' : char(tolower((unsigned char)ch));
   if (s.find("obj/") == std::string::npos && s.find("mesh/") == std::string::npos)
      return false;
   const size_t slash = s.rfind('/');
   size_t dot = s.rfind('.');
   if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
      dot = s.size();
   size_t e = dot;
   while (e > 0 && isdigit((unsigned char)s[e - 1]))
      --e;
   if (e == 0 || s[e - 1] != '_' || (slash != std::string::npos && e - 1 <= slash + 1))
      return false;
   if (family)
      *family = s.substr(0, e) + s.substr(dot);
   return true;
}

// the texture's material class, when it gets maps
const rtmat::Class *material_class(const RtTexture *t)
{
   if (!g_cfg.materials || t->source.empty() || g_rtDir.empty())
      return nullptr;
   // (not a model's animated texture's frames: maps for each of a hundred
   // frames of the grass kept the threads busy for minutes, each frame given
   // twice -- plain, then with maps -- and a model made anew each time)
   if (anim_family(t->source, nullptr))
      return nullptr;
   if (g_matDir.empty()) {
      g_matDir = g_rtDir + "/mat_dev";
      mkdir(g_matDir.c_str(), 0755);
   }
   rtmat::load_table(g_rtDir);
   return rtmat::class_of(t->source);
}

// gives RTGL1 the picture under this name (or shares the one it has)
bool provide_texture(RtTexture *t, const char *name, const uint8_t *pixels, int w, int h)
{
   snprintf(t->name, sizeof(t->name), "%s", name);
   struct Timer {
      std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
      ~Timer() { g_frameTexSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
   } timer;
   auto ref = g_nameRefs.find(t->name);
   if (ref != g_nameRefs.end()) {
      ++ref->second;   // the same picture, already given to RTGL1
      return t->provided = true;
   }
   auto details = RgOriginalTextureDetailsEXT{
      .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_DETAILS_EXT,
      .pNext = nullptr,
      .flags = 0,
      .format = RG_FORMAT_R8G8B8A8_SRGB,
   };
   auto info = RgOriginalTextureInfo{
      .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_INFO,
      .pNext = &details,
      .pTextureName = t->name,
      .pPixels = pixels,
      .size = {uint32_t(w), uint32_t(h)},
      .filter = RG_SAMPLER_FILTER_AUTO,
      .addressModeU = RG_SAMPLER_ADDRESS_MODE_REPEAT,
      .addressModeV = RG_SAMPLER_ADDRESS_MODE_REPEAT,
   };
   t->provided = rt.rgProvideOriginalTexture(&info) == RG_RESULT_SUCCESS;
   ++g_frameTexGiven;
   if (g_cfg.perfLog && g_frameTexNames.size() < 400)   // (for a slow frame's line)
      g_frameTexNames += " " + std::string(t->name) + "<" + t->source + ">";
   if (t->provided)
      g_nameRefs[t->name] = 1;
   return t->provided;
}

// a finished job's texture, with its maps
void adopt_job(RtTexture *t)
{
   std::shared_ptr<MatJob> j = std::move(t->job);
   if (t->provided)
      release_name(t->name);
   t->provided = false;
   t->cls = j->cls;
   t->polished = j->result.polished;
   t->glows = j->result.glows;
   t->glow = j->result.glow;
   t->mapsNone = j->result.none;
   if (j->creviced.empty())
      provide_texture(t, j->name, t->rgba.data(), t->width, t->height);
   else
      provide_texture(t, j->name, j->creviced.data(), j->cw, j->ch);
}

bool g_preloading = false;
bool g_texturePass = false;   // (RenderRTTexturePass)
const char *texture_name(RtTexture *t);

// Lava: a lava texture -- Thief's lava is water with one (waterhw/l3in, l3out,
// l4in, l4out: the Lost City's and the Maw's), or one named lava
bool is_lava(const RtTexture *t)
{
   if (!t)
      return false;
   std::string id = std::string(t->name) + " " + t->source;
   for (char &ch : id)
      ch = ch == '\\' ? '/' : char(tolower((unsigned char)ch));
   return id.find("lava") != std::string::npos || id.find("waterhw/l3") != std::string::npos ||
          id.find("waterhw/l4") != std::string::npos;
}

// Lava by the world texture's number: its name from the game (a water
// texture's picture is remade by the game -- its colour -- and has no file
// name of its own: the Lost City's l3out was drawn as water, a dark and
// noisy patch fighting the lava over it). 0 not lava, 1 lava's top, 2 lava's
// face from inside it ("out": in the lava's own cell, under the top).
extern "C" int RenderRTGameTextureName(int i, char *out, int n);
std::unordered_map<int, int> g_lavaById;   // (forgotten with a new world: fx_reset)
int lava_kind(int id)
{
   auto it = g_lavaById.find(id);
   if (it != g_lavaById.end())
      return it->second;
   char buf[256];
   int kind = 0;
   if (RenderRTGameTextureName(id, buf, sizeof(buf))) {
      std::string n(buf);
      for (char &ch : n)
         ch = ch == '\\' ? '/' : char(tolower((unsigned char)ch));
      if (n.find("lava") != std::string::npos || n.find("waterhw/l3") != std::string::npos ||
          n.find("waterhw/l4") != std::string::npos)
         kind = (n.size() > 3 && n.compare(n.size() - 3, 3, "out") == 0) ? 2 : 1;
   }
   g_lavaById[id] = kind;
   return kind;
}

// Textures the game let go of, kept with RTGL1 a while under their names:
// a menu, the book or a letter frees all of the mission's textures and
// makes the same ones again on the way back, and giving them all to the
// path tracer again (each with its maps read anew) was a half-second hitch
// on returning to the game. The same picture made again takes its old name
// back. Keyed by its pixels, its file and what names it (materials, crevices).
struct Retired {
   std::string name;
   const rtmat::Class *cls = nullptr;
   bool polished = false, glows = false, mapsNone = false;
   float glow = 0.0f;
};
std::unordered_map<uint64_t, Retired> g_retired;
std::deque<uint64_t> g_retiredOrder;
constexpr size_t kRetiredMax = 1500;

uint64_t texture_key(const RtTexture &t)
{
   uint64_t h = 1469598103934665603ull ^ (uint64_t(uint32_t(t.width)) << 32 | uint32_t(t.height));
   const size_t words = t.rgba.size() / 8;
   const uint8_t *p = t.rgba.data();
   for (size_t i = 0; i < words; ++i) {
      uint64_t w;
      memcpy(&w, p + i * 8, 8);
      h = (h ^ w) * 0x9E3779B97F4A7C15ull;
      h ^= h >> 29;
   }
   for (size_t i = words * 8; i < t.rgba.size(); ++i)
      h = (h ^ p[i]) * 1099511628211ull;
   for (unsigned char ch : t.source)
      h = (h ^ ch) * 1099511628211ull;
   h ^= (uint64_t(g_cfg.materials ? 1 : 0) << 7) ^ (uint64_t(std::lround(g_cfg.crevice * 100.0f)) << 9);
   return h;
}

void retire_oldest()
{
   while (!g_retiredOrder.empty()) {
      const uint64_t k = g_retiredOrder.front();
      g_retiredOrder.pop_front();
      auto it = g_retired.find(k);
      if (it == g_retired.end())
         continue;   // (taken back already)
      release_name(it->second.name.c_str());
      g_retired.erase(it);
      return;
   }
}

// all of them let go (a new mission's textures are in)
void retire_clear()
{
   for (auto &e : g_retired)
      release_name(e.second.name.c_str());
   g_retired.clear();
   g_retiredOrder.clear();
}

// the same picture as one let go of: its old name back, and nothing given again
bool revive_texture(RtTexture *t)
{
   if (g_retired.empty() || !g_active)
      return false;
   auto it = g_retired.find(texture_key(*t));
   if (it == g_retired.end())
      return false;
   snprintf(t->name, sizeof(t->name), "%s", it->second.name.c_str());
   t->provided = true;   // (the retired one's hold on the name is now its)
   t->cls = it->second.cls;
   t->polished = it->second.polished;
   t->glows = it->second.glows;
   t->glow = it->second.glow;
   t->mapsNone = it->second.mapsNone;
   g_retired.erase(it);
   return true;
}

// A mission's textures, all of them, mapped by the threads before its first
// frame (all cores; the frame waits): the walls are bump-mapped from the
// start instead of turning from flat to bumped in the first seconds, and
// none of them is mapped on the main thread during play.
void preload_textures()
{
   if (!g_cfg.materials || g_rtDir.empty())
      return;
   const auto t0 = std::chrono::steady_clock::now();
   std::vector<RtTexture *> started;
   g_preloading = true;
   for (RtTexture &t : g_textures)
      if (t.dirty && !t.white && !t.rgba.empty() && !t.source.empty()) {
         texture_name(&t);
         if (t.job)
            started.push_back(&t);
      }
   g_preloading = false;
   // what the last mission let go of and this one did not take back
   retire_clear();
   if (started.empty())
      return;
   size_t made = 0;
   for (RtTexture *t : started) {
      while (t->job && t->job->state.load() < 2) {
         PlatformLoadProgress("textures");   // (the window answers meanwhile)
         std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      ++made;
   }
   const auto t1 = std::chrono::steady_clock::now();
   // given to RTGL1 now, each with its maps (texture_name adopts the jobs)
   for (RtTexture *t : started)
      texture_name(t);
   fprintf(stderr, "RT: material maps for %zu textures ready in %.1f s (%u threads), given to the path tracer in %.1f s\n", made,
           std::chrono::duration<double>(t1 - t0).count(), mat_pool().threads,
           std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count());
}

// The RTGL1 name for a texture, uploading its pixels first if they changed:
// its material name (its file, its pixels, its class) when it came from an
// image file and its maps are made; else dark.t<n>.
const char *texture_name(RtTexture *t)
{
   if (!t || t->white || t->rgba.empty())
      return nullptr;
   // (a changed setting: redone while this frame's texture work is under
   // 3 ms, else next frame -- as it was meanwhile)
   if (t->restyle && !t->dirty && g_frameTexSeconds < 0.003 && g_frameRestyles < 16) {
      t->restyle = false;
      t->dirty = true;
      ++g_frameRestyles;
   }
   if (t->dirty) {
      settle_job(*t);
      if (t->provided)
         release_name(t->name);
      t->provided = false;
      t->polished = t->glows = t->mapsNone = false;
      t->glow = 0.0f;
      t->cls = nullptr;
      t->dirty = false;
      if (revive_texture(t))
         return t->name;
      if (const rtmat::Class *c = material_class(t)) {
         auto j = std::make_shared<MatJob>();
         j->rgba = t->rgba.data();
         j->w = t->width;
         j->h = t->height;
         j->cls = c;
         j->source = t->source;
         j->illumMap = t->illumMap;
         j->illumStrength = t->illumStrength;
         j->crevice = g_cfg.crevice;
         if (c->window && c->polish > 0) {
            std::vector<uint8_t> rgba;
            int mw = 0, mh = 0;
            if (rtmat::read_png(g_rtDir + "/glass/" + rtmat::file_safe(t->source) + ".png", rgba, mw, mh) &&
                mw > 0 && mh > 0) {
               j->glass.resize(size_t(mw) * mh);
               for (size_t i = 0; i < j->glass.size(); ++i)
                  j->glass[i] = rgba[i * 4];
               j->glw = mw;
               j->glh = mh;
            }
         }
         if (t->illumStrength > 0 && !t->illumMap.empty())
            j->glowMap = illum_image(t->illumMap, j->gw, j->gh);   // (main thread: its cache)
         t->job = j;
         if (g_preloading) {
            // a mission loading (preload_textures): made by the threads, all
            // at once, and given to the path tracer when they all are
            mat_pool().push(j);
            return nullptr;
         }
         if (size_t(t->width) * t->height <= 256 * 256) {
            // small and its maps made already (on disk): at once, so it is
            // never seen flat. Making new maps waits for the threads (each
            // took ~30 ms here: the hitches as new textures came into view)
            const auto t0 = std::chrono::steady_clock::now();
            job_name(*j);
            // (a few a frame: a crowd of them come into view at once is the threads')
            if (g_frameTexSeconds < 0.004 && rtmat::maps_made(g_matDir, j->name, *c)) {
               j->state.store(1);
               run_job(*j);
               j->state.store(2);
               g_frameTexSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
               ++g_frameMapsInline;
               adopt_job(t);
               return t->provided ? t->name : nullptr;
            }
            g_frameTexSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
         }
         mat_pool().push(j);
      }
      char plain[32];
      snprintf(plain, sizeof(plain), "dark.t%u", t->serial);
      if (t->job && std::max(t->width, t->height) > (model_texture(t->source) ? 256 : 1024)) {
         // a quick stand-in (every few texels) until its maps are made: a
         // big texture in full costs a hitch, and is soon given again.
         // (Only over 1024: at 256, a 512 texture's stand-in was half its
         // size -- an animated wall's frames, each new one shown blurred,
         // one of them for as long as the threads were busy elsewhere.
         // A model's from 256: those are given in crowds, 2 to 5 ms each in
         // full, and its animated ones get no maps and never come here.)
         int sw = t->width, sh = t->height, step = 1;
         while (std::max(sw, sh) > 256) {
            sw = std::max(1, sw / 2);
            sh = std::max(1, sh / 2);
            step *= 2;
         }
         std::vector<uint8_t> small(size_t(sw) * sh * 4);
         for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x)
               memcpy(&small[(size_t(y) * sw + x) * 4],
                      &t->rgba[(size_t(std::min(y * step, t->height - 1)) * t->width +
                                std::min(x * step, t->width - 1)) * 4], 4);
         provide_texture(t, plain, small.data(), sw, sh);
      } else {
         provide_texture(t, plain, t->rgba.data(), t->width, t->height);
      }
   }
   if (t->job && t->job->state.load() == 2)
      adopt_job(t);
   return t->provided ? t->name : nullptr;
}

// a texture's mean colour where it is not see-through (made once a picture)
void texture_mean(RtTexture &t)
{
   if (!t.pixelHashValid) {
      t.pixelHash = rtmat::fnv(t.rgba.data(), t.rgba.size());
      t.pixelHashValid = true;
      double sum[3] = {0, 0, 0}, w = 0;
      for (size_t i = 0; i + 3 < t.rgba.size(); i += 4) {
         const double a = t.rgba[i + 3] / 255.0;
         for (int k = 0; k < 3; ++k)
            sum[k] += t.rgba[i + k] / 255.0 * a;
         w += a;
      }
      // brought to full brightness: a colour, not how bright
      double hi = 0;
      for (int k = 0; k < 3; ++k)
         hi = std::max(hi, w > 0 ? sum[k] / w : 1.0);
      for (int k = 0; k < 3; ++k)
         t.mean[k] = hi > 0.02 ? float(sum[k] / w / hi) : 1.0f;
   }
}

// A flame sprite: its alpha texture again under a name of its own, with an
// emission map of its colour within its soft shape (glowing as a whole, the
// sprite's square showed). Kept for the session.
const char *flame_texture(RtTexture *base, float r, float g, float b)
{
   const char *baseName = texture_name(base);
   if (!baseName || g_rtDir.empty() || !g_cfg.materials || g_cfg.spriteGlow <= 0.0f)
      return nullptr;
   const float k = std::clamp(g_cfg.spriteGlow, 0.0f, 1.0f);
   const int qr = int(std::clamp(r * k, 0.0f, 1.0f) * 15.0f + 0.5f);
   const int qg = int(std::clamp(g * k, 0.0f, 1.0f) * 15.0f + 0.5f);
   const int qb = int(std::clamp(b * k, 0.0f, 1.0f) * 15.0f + 0.5f);
   char name[200];
   texture_mean(*base);
   snprintf(name, sizeof(name), "flame3_%08x_%x%x%x", base->pixelHash, qr, qg, qb);
   static std::unordered_set<std::string> s_made;
   if (!s_made.count(name)) {
      if (g_matDir.empty()) {
         g_matDir = g_rtDir + "/mat_dev";
         mkdir(g_matDir.c_str(), 0755);
      }
      // a flame picture drawn added over the scene, on black, with no
      // see-through of its own: see-through where it is dark, or its black
      // square showed (RTGL1 blends by alpha)
      std::vector<uint8_t> pixels = base->rgba;
      if (!base->hasAlpha)
         for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
            const int hi = std::max({pixels[i], pixels[i + 1], pixels[i + 2]});
            pixels[i + 3] = uint8_t(std::min(255, hi * 3 / 2));
         }
      std::vector<uint8_t> tinted = pixels;
      // (warmed: a flame's yellow-white picture, glowing, burnt out white)
      const float tint[3] = {qr / 15.0f, qg / 15.0f * 0.8f, qb / 15.0f * 0.55f};
      for (size_t i = 0; i < tinted.size(); i += 4)
         for (int c = 0; c < 3; ++c)
            tinted[i + c] = uint8_t(std::clamp(tinted[i + c] * tint[c], 0.0f, 255.0f));
      if (!rtmat::prepare_flame(g_matDir, name, tinted.data(), base->width, base->height))
         return nullptr;
      auto details = RgOriginalTextureDetailsEXT{
         .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_DETAILS_EXT,
         .pNext = nullptr, .flags = 0, .format = RG_FORMAT_R8G8B8A8_SRGB,
      };
      auto info = RgOriginalTextureInfo{
         .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_INFO,
         .pNext = &details,
         .pTextureName = name,
         .pPixels = pixels.data(),
         .size = {uint32_t(base->width), uint32_t(base->height)},
         .filter = RG_SAMPLER_FILTER_AUTO,
         .addressModeU = RG_SAMPLER_ADDRESS_MODE_CLAMP,
         .addressModeV = RG_SAMPLER_ADDRESS_MODE_CLAMP,
      };
      if (rt.rgProvideOriginalTexture(&info) != RG_RESULT_SUCCESS)
         return nullptr;
      s_made.insert(name);
   }
   return s_made.find(name)->c_str();
}

// A texture RTGL1 should see in full every frame (canvas, movie).
struct FrameTexture {
   const char *name;
   bool provided = false;
   bool dirty = true;
   std::vector<uint8_t> rgba, scratch;
   int width = 0, height = 0;
   // (the canvas: its pixels as the game gave them last, to convert only the
   // rows that changed -- SetCanvas)
   std::vector<uint8_t> raw, rawPalette;
   int rawDepth = 0;
   bool rawScene = false;
   RgSamplerFilter filter = RG_SAMPLER_FILTER_NEAREST;
   void upload()
   {
      dirty = false;
      if (provided)
         rt.rgMarkOriginalTextureAsDeleted(name);
      auto details = RgOriginalTextureDetailsEXT{
         .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_DETAILS_EXT,
         .pNext = nullptr, .flags = 0, .format = RG_FORMAT_R8G8B8A8_SRGB,
      };
      auto info = RgOriginalTextureInfo{
         .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_INFO,
         .pNext = &details,
         .pTextureName = name,
         .pPixels = rgba.data(),
         .size = {uint32_t(width), uint32_t(height)},
         .filter = filter,
         .addressModeU = RG_SAMPLER_ADDRESS_MODE_CLAMP,
         .addressModeV = RG_SAMPLER_ADDRESS_MODE_CLAMP,
      };
      provided = rt.rgProvideOriginalTexture(&info) == RG_RESULT_SUCCESS;
   }
};
FrameTexture g_canvasTex{"dark.canvas"};
FrameTexture g_movieTex{"dark.movie"};

// The pictures over the view in play (runtime.h's DarkRenderSetHudLayer):
// the subtitles, the reticle
struct HudLayer {
   FrameTexture tex;
   float x = 0, y = 0, w = 0, h = 0;
   unsigned serial = ~0u;
   double touched = -1.0;
};
HudLayer g_hud[4] = {{{"dark.hud0"}}, {{"dark.hud1"}}, {{"dark.hud2"}}, {{"dark.hud3"}}};

// ---- frame state ------------------------------------------------------------

bool g_frameStarted = false;
bool g_inScene = false;
bool g_suppress = true;
bool g_cameraUploaded = false;
bool g_vsync = true;
// Test switch (panel): the scene given to the path tracer stops changing --
// models and lights stay as they were -- while the camera still moves. What
// still changes as you walk is then the path tracer's own doing.
bool g_freeze = false;         // the models as they were (test)
bool g_freezeLights = false;   // the lights as they were (test)
int g_freezeMode = 0;          // 0 off, 1 both, 2 models only, 3 lights only
// Test switch (panel): faces turned away from the camera, which the game culls,
// are dropped instead of kept for shadows.
bool g_dropBackFaces = false;
// Test switch (panel): how the path tracer reuses light samples between
// pixels and frames. 0 normal, 1 no spatial reuse, 2 no reuse at all,
// 3 normal with 8 shadow rays and 4 light samples per pixel.
int g_reuseTest = 0;
bool g_blinkTest = false;   // the light nearest the camera goes off and on (test)
uint32_t g_blinkId = ~0u;
struct PendingLight {
   uint32_t id;
   float pos[3], rgb[3], dir[3];
   float radius, inner, outer, peak, score = 0;
   float size = 0;        // the source's radius in metres (0: the setting's)
   bool reaches = true;   // shines on a cell near the camera or in view
   float walk = -2.0f;    // metres from the camera through the openings; -1 out of reach, -2 not known
};
std::vector<PendingLight> g_pendingLights;
constexpr uint32_t kWindowLightIds = 0x01000000u;   // lit windows' lights (build_window_lights)
// lights a lamp's glowing glass (or a flame's bowl) was seen at: a lamp, so
// it lights its surroundings as well as the cone the mapper gave it
std::unordered_set<uint32_t> g_fixtureLights;
// how each light was last given to the path tracer, for the inspector
struct LightGiven { float lumens = 0, radius = 0; bool sphere = true, fixture = false, flame = false, lampSpot = false; };
std::unordered_map<uint32_t, LightGiven> g_lightGiven;
// A lamp model whose glass glows by a light inside it (lamp glow): that
// light's place, by object -- its lantern lets the light out (the passes)
std::unordered_map<uint32_t, std::array<float, 3>> g_lampLightAt;
// of those, a flame's (a torch's, a brazier's): warm, and flickering
std::unordered_set<uint32_t> g_flameLights;
// lights moved out of walls (see fix_light_position)
struct LightFix {
   float offset[3];   // meters
   float before;      // clearance found, meters
   bool done;
   bool asFlame;      // fixed as a flame's (its room: a flame's size)
};
std::unordered_map<uint64_t, LightFix> g_lightFixes;
uint32_t g_lightsTotal = 0, g_frameLightsShown = 0, g_lightsReaching = 0;
std::vector<PendingLight> g_lastLights;   // last frame's, for the inspector
std::vector<PendingLight> g_lastOffered;  // all the game gave last frame, before culling
std::vector<PendingLight> g_dimPending, g_lastDim;   // too dim to trace (off)
int g_lightEventFrames = 0;   // a light just put out or lit: the denoiser lets go for a few frames
std::vector<PendingLight> g_fadingOut;   // left the traced set, still fading out
std::vector<PendingLight> g_frozenLights;  // while g_freeze
bool g_underwater = false;
float g_waterRgb[3] = {56.0f, 107.0f, 97.0f};   // the mission's water colour (RenderRTWorldWaterColor)
// the mission's fog for this frame (a fog zone's, eased): colour 0-255 and the
// distance in feet at which it is opaque, 0 none (portal.c, fogzone.h)
float g_fogRgb[3] = { 0, 0, 0 };
float g_fogDistFt = 0;
int g_drawableW = 1, g_drawableH = 1;
uint32_t g_framePrims = 0, g_frameDropped = 0, g_frameLights = 0;
// this frame's light positions (meters), for making light fixtures glow
std::vector<RgFloat3D> g_lightPositions;
std::vector<uint32_t> g_lightPositionIds;   // (their lights' ids, in the same order)
// light id -> 0 plain, 1 a lamp's, 2 a flame's, 3 a candle's (by its object)
std::unordered_map<uint32_t, int> g_lightOwnerKind;
// Each light's brightness this frame and the most it has had, and the lights
// an object owns (its own Light/AnimLight): a lamp's glow follows its own
// light -- off with it, dimmed and flickering with it.
struct LightState {
   float now = 0.0f, most = 0.0f; uint32_t frame = 0; float pos[3] = {0, 0, 0}; bool flameOut = false;
   // going off and on again, and when (flicker, not a dousing: light_flickers)
   bool off = false;
   double toggles[6] = {};
   int toggleNext = 0;
};
std::unordered_map<uint32_t, LightState> g_lightState;
double now_seconds();
// A light the game turns fully off and on again and again -- a gas lantern's
// flicker (Black Parade's: off for 60 ms, on for 60, all the time): off and on
// three times in the last 3 s. Not a light put out: kept in the traced set
// while off (its flicker eased as any other's, smooth_flicker), and no
// "light event" -- each off had the denoiser let go of what it had gathered
// over the whole screen for 10 frames, so near such a lantern it never
// settled: the crawl and flicker everywhere round it.
bool light_flickers(uint32_t id)
{
   auto it = g_lightState.find(id);
   if (it == g_lightState.end() || it->second.flameOut)
      return false;
   const double t = now_seconds();
   int n = 0;
   for (double at : it->second.toggles)
      if (at > 0.0 && t - at < 3.0)
         ++n;
   return n >= 3;
}
std::unordered_map<uint32_t, std::vector<uint32_t>> g_ownedLights;
// A lamp the game makes flicker (its anim light's mode: flicker, flip or
// random -- a faulty electric lamp jumping between two brightnesses): its light
// follows the game's at once, as its glowing glass does. Eased like a torch's,
// the jumps (every few tens of ms) were averaged away: the glass flickered and
// the light it gave stayed steady. (Not a flame's: torches keep their easing,
// and their own flicker, flame_noise.)
std::unordered_set<uint32_t> g_snapLights;
// Electric arcs (a "zap" model, its see-through electric texture: BigZapArc in
// the Thief Gold mines): their light is blue-white and flashes as an arc does --
// the light the mission put at one (white, steady) given that colour and
// flicker, or one of its own when it has none (arc_lights)
std::unordered_set<uint32_t> g_arcObjects;
constexpr uint32_t kArcLightIds = 0x02000000u;
void fx_reset();   // (a new world: the effects' objects and lava's lights forgotten)
std::unordered_map<uint32_t, float> g_fxGlow; // this frame's effects' model glow, by object (fx_lights)
// a gas cloud's particles (a gas arrow's, a gas mine's: their archetype says
// "gas"): their olive colour passed for a flame's, and they were drawn as one --
// a flame picture made from a faint disc, so nothing at all. The elemental
// crystals: drawn solid -- the HD Mod's water crystal is a see-through vial
// under an added shimmer, all of it drawn see-through: a glow, the crystal
// itself next to invisible.
extern "C" void RenderRTGameObjectKind(uint32_t obj, char *arch, int an, char *model, int mn);
extern "C" int RenderRTGameObjectArchetype(uint32_t obj);
// what an object is, by its archetype's name (and model's): 1 a gas cloud,
// 2 an elemental crystal (as fx_classify has them), 0 neither -- known at once,
// the first time it is drawn (fx_scan looks every few frames)
int object_special(uint32_t obj)
{
   static std::unordered_map<uint32_t, std::pair<int, int>> s_known;   // object -> archetype, kind
   if (!obj)
      return 0;
   const int arch = RenderRTGameObjectArchetype(obj);
   auto it = s_known.find(obj);
   if (it != s_known.end() && it->second.first == arch)
      return it->second.second;
   char a[128] = "", m[64] = "";
   RenderRTGameObjectKind(obj, a, sizeof(a), m, sizeof(m));
   std::string n(a), md(m);
   for (char &ch : n)
      ch = char(tolower((unsigned char)ch));
   for (char &ch : md)
      ch = char(tolower((unsigned char)ch));
   int kind = 0;
   // (a gas cloud: particles, or an animated picture -- gasarr_, a name ending in "_")
   if (n.find("gas") != std::string::npos &&
       (md.empty() || md.find("particle") != std::string::npos || md.back() == '_'))
      kind = 1;
   else if (n.find("crystal") != std::string::npos && !md.empty() && md != "arrow" &&
            md.find("cryemit") == std::string::npos && md.find("particle") == std::string::npos)
      kind = 2;
   s_known[obj] = {arch, kind};
   return kind;
}
bool object_is_gas(uint32_t obj) { return object_special(obj) == 1; }
extern "C" int RenderRTGameObjectModelType(uint32_t obj);
float gem_value(const float pos[3], std::vector<struct GemPart> *parts);
extern uint32_t g_frameNumber;
// the light at a picture (rt: the place, in metres), by the light gem's
// reckoning: anew every few frames
float picture_light(uint32_t obj, const float rt[3])
{
   struct Seen { uint32_t frame; float value; };
   static std::unordered_map<uint32_t, Seen> s_seen;
   auto it = s_seen.find(obj);
   if (it != s_seen.end() && g_frameNumber - it->second.frame < 6u)
      return it->second.value;
   if (s_seen.size() > 512)
      s_seen.clear();
   const float pos[3] = {rt[0] / kMetersPerUnit, rt[1] / kMetersPerUnit, rt[2] / kMetersPerUnit};
   const float v = gem_value(pos, nullptr);
   s_seen[obj] = {g_frameNumber, v};
   return v;
}
bool g_spriteGas = false;   // the sprite being drawn is a gas cloud's
// a light's flame: the particle group whose flame was seen at it (a candle's
// light, often a plain static one the game never turns off when the candle
// is doused -- the flame went, its light and the candle's glow stayed)
std::unordered_map<uint32_t, uint32_t> g_lightFlameObj;
// the level's ambient light (0..1), and the glow it gives surfaces
float g_levelAmbient = 0.0f;
// the player's light, by the game and by the path tracer (for the frame counter)
float g_noteOriginal = -1, g_noteTraced = -1;
uint32_t g_noteFrame = 0;   // when the light gem last read the traced light
// The eyes getting used to the dark: stops of exposure gained, now (draw_frame)
float g_darkAdapted = 0.0f;
double g_scriptWaterAt = -1.0;       // when last a script's water was over his eyes (SetScriptWater)
float g_underwaterLifted = 0.0f;   // stops, eased in and out (update_dark_adapt)
// a Thief 2 mission's sun (RenderRTSun): where it is, its colour and brightness
struct Sun { bool on = false; float to[3] = {0, 0, 1}; float rgb[3] = {1, 1, 1}; float bright = 0; } g_sun;
// a light from the sky (the mission's sun, or the moon): the sky's faces kept
// for its test that it came in through the sky
bool sky_light_on() { return (g_sun.on && g_cfg.sun > 0.0f) || g_cfg.moon > 0.0f; }
float ambient_emissive()
{
   // calibrated by eye against the OpenGL renderer's dark corners
   return g_levelAmbient * 0.6f * g_cfg.ambient;
}

struct Camera {
   float pos[3], fwd[3], left[3], up[3];
   float zoom;
   int width, height;
} g_camera;

struct Canvas {
   bool valid = false;
   bool scene = false;
   darkrt::Rect viewport{};
   int width = 0, height = 0;
} g_canvas;

// screen-space draws after the main view, composited before the canvas
struct Overlay {
   std::vector<RgPrimitiveVertex> verts;
   RtTexture *texture;
   int blend;
   int canvasW, canvasH;
   darkrt::Rect viewport;
};
std::vector<Overlay> g_overlays;

// The mission's enhanced sky (clouds, stars, moon), as the game draws it: one
// face of a cube round the viewer a frame (rendloop.c rt_capture_sky_face),
// each face's polygons put back in 3D round the origin -- their screen
// points turned to directions by the face's view pyramid, out to the depth
// they were drawn at -- and given to the path tracer as its rasterized sky.
constexpr int kSkyFaceSize = 1024;
struct SkyDraw {
   RtTexture *tex = nullptr;
   uint32_t serial = 0;   // the texture's, when drawn (a handle is reused)
   int blend = 0;
   int layer = 0;         // the sky's part it is of (RenderRTSkyLayer): drawn in that order
   bool world = false;    // whole polygons, already in 3D (RenderRTSkyPoly)
   std::vector<RgPrimitiveVertex> verts;
};
// the polygon the sky is drawing now, whole (RenderRTSkyPoly), and the part
int g_skyPolyN = 0;
void **g_skyPolyPts = nullptr;
bool g_skyPolyDone = false;    // its first piece seen (and it taken whole, or left)
bool g_skyPolyClipped = false; // a draw it could not be made from: its pieces as clipped
int g_skyLayer = 0;
struct SkyCapture {
   int face = -1;
   float ul[3] = {}, right[3] = {}, down[3] = {};
   // how far its drawn triangles reach on it (screen points; not grown):
   // the face's edges as the game clipped to them (RenderRTSkyFaceEnd)
   float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
} g_skyCap;
std::vector<SkyDraw> g_skyFaces[6];
unsigned g_skyFacesSeen = 0;   // a bit for each face drawn since the world came
int g_skyNextFace = 0;
uint32_t g_skyWorldSerial = ~0u;
size_t g_skyTris = 0;
float g_skyScale = 0.0f;
float g_skyBackdrop[3] = {0, 0, 0};   // the opaque layers' average colour (behind all)
double g_skyBackSum[4] = {0, 0, 0, 0};   // one scale for every face's points (to ~100 m), so shared corners stay shared
// The old textured sky (no enhanced sky, the sky mode "textures"): the
// background cube's six faces, given every frame (RenderRTSkyBoxFace)
struct SkyBoxFace {
   RtTexture *tex = nullptr;
   uint32_t serial = 0;
   uint32_t frame = ~0u;   // g_frameNumber when given
   RgPrimitiveVertex verts[6] = {};
};
SkyBoxFace g_skyBox[6];
bool sky_ready();
void upload_sky();

std::unordered_map<uint32_t, uint32_t> g_primitiveCounters;

double now_seconds()
{
   using namespace std::chrono;
   return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// The graphics card's time a frame, by pass, as the library measures it with
// the performance log on (RTGL1_METAL_PROFILE: a frame's GPU timeline every 2
// seconds, each pass its own encoder): gathered here for perf.log's "graphics
// card" line, not each line of it in thief.log. (Its handler may run on the
// library's own thread: a completed command buffer's.)
struct GpuPasses {
   std::mutex lock;
   std::map<std::string, double> ms;   // summed over the sampled frames
   double total = 0, busy = 0;
   int frames = 0;
   std::string resolution;
} g_gpuPasses;

void print(const char *message, RgMessageSeverityFlags, void *)
{
   static const char kTimeline[] = "Metal GPU timeline: ";
   if (strncmp(message, kTimeline, sizeof(kTimeline) - 1) == 0) {
      const char *m = message + sizeof(kTimeline) - 1;
      double a = 0, b = 0;
      int n = 0;
      std::lock_guard<std::mutex> hold(g_gpuPasses.lock);
      if (sscanf(m, "%lf ms from the first encoder's start to the last one's end, %lf ms with any encoder running, %d",
                 &a, &b, &n) == 3) {
         g_gpuPasses.total += a;
         g_gpuPasses.busy += b;
         ++g_gpuPasses.frames;
         return;
      }
      double start = 0, len = 0;
      int used = 0;
      if (sscanf(m, "+ %lf %lf ms %n", &start, &len, &used) >= 2 && used > 0) {
         std::string name = m + used;
         if (name.rfind("(no encoder", 0) == 0)
            name = "MetalFX upscaling, or waiting";
         g_gpuPasses.ms[name] += len;
         return;
      }
   }
   static const char kDynres[] = "Metal profile: dynamic resolution ";
   if (strncmp(message, kDynres, sizeof(kDynres) - 1) == 0) {
      std::lock_guard<std::mutex> hold(g_gpuPasses.lock);
      const char *m = message + sizeof(kDynres) - 1;
      const char *end = strchr(m, ' ');
      g_gpuPasses.resolution.assign(m, end ? size_t(end - m) : strlen(m));
   }
   // (said by the library every frame with no 3D view -- the menus, a
   // loading screen: once is enough)
   static bool s_saidNoCamera = false;
   if (strstr(message, "No camera provided")) {
      if (s_saidNoCamera)
         return;
      s_saidNoCamera = true;
   }
   fprintf(stderr, "RTGL1: %s\n", message);
}

uint32_t pack_color(float r, float g, float b, float a)
{
   auto c = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
   // RgColor4DPacked32: R in the low byte
   return c(r) | (c(g) << 8) | (c(b) << 16) | (c(a) << 24);
}

void render_size(int &w, int &h);
void flush_lights();
// MetalFX frame interpolation (macOS 26, with a MetalFX upscaler): whether the
// library can, asked once; and whether it is on this frame
[[maybe_unused]] bool frame_gen_available(const char **why = nullptr)
{
   static int s_known = -1;
   static const char *s_why = nullptr;
   if (s_known < 0) {
      s_known = rt.rgUtilIsUpscaleTechniqueAvailable &&
                        rt.rgUtilIsUpscaleTechniqueAvailable(RG_RENDER_UPSCALE_TECHNIQUE_AMD_FSR2,
                                                             RG_FRAME_GENERATION_MODE_ON, &s_why)
                    ? 1 : 0;
      if (!s_why && !s_known)
         s_why = "not in this library";
   }
   if (why)
      *why = s_why;
   return s_known == 1;
}
// Frame generation is off, its row gone: with two drawables to a frame, and
// macOS handing each back only 2-3 refreshes after it is replaced (the
// window's composition), a frame waited for a drawable from the one before:
// 30 frames drawn at most (60 shown), fewer than without it.
bool frame_gen_on() { return false; }

// Windows: whether the library has DLSS (an NVIDIA RTX GPU, nvngx_dlss.dll
// beside it) and FSR 2 (ffx_fsr2_x64.dll and its Vulkan backend), asked once
bool upscaler_available(RgRenderUpscaleTechnique technique)
{
   static int s_known[4] = {-1, -1, -1, -1};
   int &known = s_known[int(technique) & 3];
   if (known < 0) {
      const char *why = nullptr;
      known = rt.rgUtilIsUpscaleTechniqueAvailable &&
                    rt.rgUtilIsUpscaleTechniqueAvailable(technique, RG_FRAME_GENERATION_MODE_OFF, &why)
                 ? 1 : 0;
      fprintf(stderr, "RT: %s %s%s%s\n",
              technique == RG_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS ? "DLSS" : "FSR 2",
              known ? "available" : "not available", why ? ": " : "", why ? why : "");
   }
   return known == 1;
}

// the upscaler in use, as the panel says it
std::string upscale_name()
{
   static const char *kModes[] = {"Off", "Quality", "Balanced", "Performance", "Ultra Performance", "Custom"};
   const int mode = std::clamp(g_cfg.upscale, 0, 5);
   if (mode == 0)
      return "Off";
#if defined(__APPLE__)
   return std::string("MetalFX ") + kModes[mode];
#else
   const bool dlss = g_cfg.upscaler == 0;
   std::string name = std::string(dlss ? "DLSS " : "FSR 2 ") + kModes[mode];
   if (g_active && !upscaler_available(dlss ? RG_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS
                                            : RG_RENDER_UPSCALE_TECHNIQUE_AMD_FSR2))
      name += " (not available)";
   return name;
#endif
}

bool metalfx_denoiser_available()
{
   return rt.rgUtilGetSupportedFeatures &&
          (rt.rgUtilGetSupportedFeatures() & RG_FEATURE_METALFX_DENOISER) != 0;
}

void start_frame()
{
   if (g_frameStarted || !g_active)
      return;
   auto resolution = RgStartFrameRenderResolutionParams{
      .sType = RG_STRUCTURE_TYPE_START_FRAME_RENDER_RESOLUTION_PARAMS,
      .pNext = nullptr,
   };
   switch (g_cfg.upscale) {
   case 1: resolution.resolutionMode = RG_RENDER_RESOLUTION_MODE_QUALITY; break;
   case 2: resolution.resolutionMode = RG_RENDER_RESOLUTION_MODE_BALANCED; break;
   case 3: resolution.resolutionMode = RG_RENDER_RESOLUTION_MODE_PERFORMANCE; break;
   case 4: resolution.resolutionMode = RG_RENDER_RESOLUTION_MODE_ULTRA_PERFORMANCE; break;
   default: break;
   }
   // 0: no upscaler, traced at rt_scale of the window (1 = native) and
   //    stretched; 1..4: MetalFX quality .. ultra performance; 5: MetalFX from
   //    rt_scale of the window.
   // MetalFX's temporal scaler upscales at most 3x per axis
   const float scale = std::clamp(g_cfg.scale, g_cfg.upscale == 5 ? 0.34f : 0.25f, 1.0f);
   const RgExtent2D custom{uint32_t(std::max(1, int(g_drawableW * scale))),
                           uint32_t(std::max(1, int(g_drawableH * scale)))};
   // a frame made between each two (the HUD laid over it as drawn, not moved)
   resolution.frameGeneration = frame_gen_on() ? RG_FRAME_GENERATION_MODE_ON : RG_FRAME_GENERATION_MODE_OFF;
   resolution.denoiser = RG_DENOISER_DEFAULT;
   const bool metalfx = g_cfg.upscale >= 1 && g_cfg.upscale <= 5;
   // (MetalFX's denoising upscaler: noisier than RTGL1's, tried twice; only
   // with metalfx_denoiser = 1 in the settings file, no longer in the panel)
   const bool mfxDenoiser = metalfx && g_cfg.mfxDenoise && metalfx_denoiser_available();
   // Dynamic resolution (the Metal backend reads RTGL1_DYNRES_* every frame):
   // the size asked for here is the largest; each frame's follows the GPU time.
   // Not with the MetalFX denoiser, which needs a fixed size.
   // (nor with frame generation: the interpolator is made for one size)
#if defined(__APPLE__)
   const bool dyn = g_cfg.dynres > 0 && !mfxDenoiser && !frame_gen_on();
#else
   const bool dyn = false;   // (the Metal backend's alone)
#endif
   {
      static int s_fps = -1;
      const int fps = dyn ? std::clamp(g_cfg.dynres, 20, 240) : 0;
      if (fps != s_fps) {
         s_fps = fps;
         if (fps) {
            char v[16];
            snprintf(v, sizeof(v), "%d", fps);
            setenv("RTGL1_DYNRES_FPS", v, 1);
            setenv("RTGL1_DYNRES_MIN", "0.25", 1);
         } else {
            unsetenv("RTGL1_DYNRES_FPS");
         }
      }
   }
   int maxW, maxH;
   render_size(maxW, maxH);
#if !defined(__APPLE__)
   if (metalfx) {
      // Windows: NVIDIA DLSS (with Ray Reconstruction if asked: it denoises as
      // it scales up, in place of the path tracer's denoiser) or AMD FSR 2,
      // whichever is chosen and there; FSR 2 if DLSS isn't
      const bool dlss = g_cfg.upscaler == 0 && upscaler_available(RG_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS);
      resolution.upscaleTechnique = dlss ? RG_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS
                                         : RG_RENDER_UPSCALE_TECHNIQUE_AMD_FSR2;
      resolution.sharpenTechnique = dlss ? RG_RENDER_SHARPEN_TECHNIQUE_NONE : RG_RENDER_SHARPEN_TECHNIQUE_AMD_CAS;
      if (g_cfg.upscale == 5) {
         resolution.resolutionMode = RG_RENDER_RESOLUTION_MODE_CUSTOM;
         resolution.customRenderSize = custom;
      }
      resolution.rayReconstruction = dlss && g_cfg.rayRecon ? 1 : 0;
      resolution.dlssPreset = 0;     // (the DLL's own choice: DLSS 4's transformer on a 310 runtime)
      resolution.dlssRrPreset = 0;
   } else
#endif
   if (metalfx) {
      // on Metal the AMD FSR2 slot is the MetalFX temporal scaler
      resolution.upscaleTechnique = RG_RENDER_UPSCALE_TECHNIQUE_AMD_FSR2;
      resolution.sharpenTechnique = RG_RENDER_SHARPEN_TECHNIQUE_AMD_CAS;
      if (g_cfg.upscale == 5) {
         resolution.resolutionMode = RG_RENDER_RESOLUTION_MODE_CUSTOM;
         resolution.customRenderSize = custom;
      }
      if (mfxDenoiser) {
         resolution.denoiser = RG_DENOISER_METALFX;
         resolution.rayReconstruction = 1;
      }
      if (dyn) {
         resolution.resolutionMode = RG_RENDER_RESOLUTION_MODE_CUSTOM;
         resolution.customRenderSize = {uint32_t(maxW), uint32_t(maxH)};
      }
   } else {
      resolution.upscaleTechnique = RG_RENDER_UPSCALE_TECHNIQUE_LINEAR;
      resolution.resolutionMode = RG_RENDER_RESOLUTION_MODE_CUSTOM;
      resolution.customRenderSize = custom;
      resolution.sharpenTechnique = RG_RENDER_SHARPEN_TECHNIQUE_NONE;
   }
   auto info = RgStartFrameInfo{
      .sType = RG_STRUCTURE_TYPE_START_FRAME_INFO,
      .pNext = &resolution,
      .pMapName = nullptr,
      .ignoreExternalGeometry = true,
      .vsync = g_vsync ? 1u : 0u,
      .hdr = false,
      .allowMapAutoExport = false,
      .lightmapScreenCoverage = 0.0f,
      .lightstyleValuesCount = 0,
      .pLightstyleValues8 = nullptr,
      .pResultStaticSceneStatus = nullptr,
      .staticSceneAnimationTime = 0,
   };
   const double t0 = now_seconds();
   RgResult r = rt.rgStartFrame(&info);
   g_ui.waitSum += now_seconds() - t0;
   g_frameStarted = r == RG_RESULT_SUCCESS;
   if (!g_frameStarted) {
      static int warned = 0;
      if (warned++ < 5)
         fprintf(stderr, "RT: rgStartFrame failed: %s\n",
                 rt.rgUtilGetResultDescription ? rt.rgUtilGetResultDescription(r) : "?");
   }
   g_cameraUploaded = false;
   g_frameLightsShown = g_frameLights;
   g_framePrims = g_frameDropped = g_frameLights = 0;
   g_lightPositions.clear();
   g_lightPositionIds.clear();
   g_pendingLights.clear();
   g_primitiveCounters.clear();
}

RgFloat3D to_rt(const float *p)
{
   return {{p[0] * kMetersPerUnit, p[1] * kMetersPerUnit, p[2] * kMetersPerUnit}};
}

RgTransform identity_transform()
{
   return RgTransform{{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
}

double g_uploadLibrarySecs = 0;   // time inside rgUploadMeshPrimitive (the "capture parts" line)

// Garrett's own model (RenderRTPlayerBodyWanted): the object, and whether
// what is being given now is it -- unseen by the camera (it is inside it),
// but casting his shadow and seen in mirrors, glass and water
uint32_t g_viewerObj = 0, g_viewerFrame = 0;
// objects the game drew with nothing captured, when (RenderRTObjectWanted)
std::unordered_map<uint32_t, uint32_t> g_emptyOut;
// and what he holds that the double's model has not (his blackjack)
uint32_t g_viewerItem = 0, g_viewerItemFrame = 0;
bool g_uploadViewer = false;
// A big model kept out of view (a building, a tower -- the game did not draw
// it: none of its cells is in view) given unseen by the camera, as Garrett's
// own body is: its shadow and its reflection stay. Its walls run through the
// level's own: drawn whole, Black Parade's TowerBig stood in the middle of
// the library, from outside, whenever it was kept for its shadow.
bool g_uploadUnseen = false;
constexpr float kUnseenExt = 6.0f;   // metres across, and more

bool upload(uint64_t id, const RgMeshPrimitiveInfo &prim, bool firstPerson = false)
{
   auto mesh = RgMeshInfo{
      .sType = RG_STRUCTURE_TYPE_MESH_INFO,
      .pNext = nullptr,
      .flags = firstPerson      ? RgMeshInfoFlags(RG_MESH_FIRST_PERSON)
               : (g_uploadViewer || (g_uploadUnseen && !(prim.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY)))
                  ? RgMeshInfoFlags(RG_MESH_FIRST_PERSON_VIEWER)
                                : 0u,
      .uniqueObjectID = id,
      .pMeshName = nullptr,
      .transform = identity_transform(),
      .isExportable = false,
      .animationTime = 0.0f,
      .localLightsIntensity = 1.0f,
   };
   const auto t0 = std::chrono::steady_clock::now();
   const bool ok = rt.rgUploadMeshPrimitive(&mesh, &prim) == RG_RESULT_SUCCESS;
   g_uploadLibrarySecs += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
   if (ok) {
      ++g_framePrims;
      return true;
   }
   ++g_frameDropped;
   return false;
}

// ---- captured objects -------------------------------------------------------

// what thin_see_through did to the models' captures (triangles, summed over
// the performance log's window)
struct ThinStats {
   double twins = 0, opaque = 0, clear = 0, mixed = 0;
} g_thin;

// A triangle list lgd3d drew for the main view, in RTGL1 terms.
// Where the ray tracer's capture time goes, for the performance log (the
// "capture parts" line): summed over its window, then cleared.
struct CaptureParts {
   double draws = 0, ends = 0, faces = 0, match = 0, world = 0, models = 0, lights = 0;
   double drawCalls = 0, fresh = 0;
   double endsAway = 0, endsWait = 0, endsAwayModels = 0;   // made ready by other threads (EndPool), and waited for
   double hashes = 0;   // models' ends hashing what was drawn
   double reused = 0;   // models the game did not draw again: as they were (RenderRTObjectReuse)
   double halfRate = 0;   // of them, far moving ones given as last frame's (every other frame)
   double nearSame = 0;  // captures taken as unchanged to within 2 mm (same_within)
   double prep[8] = {};              // RenderRTPrepMark's parts
   // the models drawn out of view (RenderRTObjectWanted): never captured, moved
   // since, and not asked for again (they came empty a moment ago)
   double outNew = 0, outMoved = 0, outEmpty = 0;
} g_capParts;
// What each model cost this report's frames (its capture's end, and making
// its faces steady when captured anew), for the performance log's costliest
// models: a hitch looking up at a fan mission's rooftops was 30 more models
// captured anew every frame, and which they were no log said.
struct ObjCost { double secs = 0; uint32_t ends = 0, fresh = 0; size_t verts = 0; };
std::unordered_map<uint32_t, ObjCost> g_objCost;

struct PartTimer {
   double &acc;
   std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
   explicit PartTimer(double &a) : acc(a) {}
   ~PartTimer() { acc += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
};

// (on a thread making models ready -- EndPool -- the parts above are not its to
// add to: a number of its own, dropped)
thread_local bool t_endsAway = false;
thread_local double t_awayPart = 0;
inline double &main_part(double &part) { return t_endsAway ? t_awayPart : part; }

struct CapturedPrim {
   std::vector<RgPrimitiveVertex> verts;
   std::string texture;   // RTGL1 name, "" for untextured
   RgMeshPrimitiveFlags flags = 0;
   float emissive = 0.0f;
   // The primitive's colour. RTGL1's path tracer ignores vertex colours, so
   // an untextured part (a model's flat-coloured material) is split by colour
   // and each piece gets its colour here -- otherwise it is white.
   uint32_t color = 0xffffffffu;
   // for the inspector
   const RtTexture *tex = nullptr;
   uint32_t texSerial = 0;
   int blend = 0;
   bool alphaTest = false, sprite = false;
   bool firstPerson = false;   // the player's arm, weapon, arrow (kRenderRTObjectFirstPerson)
   float avgColor[4] = {};  // the game's vertex colours, before they were replaced
   // a model texture's animation (anim_family): its frames' one name, else ""
   std::string family;
};

// What an object looked like the last time the engine drew it. Objects the
// portal renderer does not draw (out of view) would otherwise vanish from the
// traced scene, taking their shadows -- and the light a lamp's shade blocks --
// with them, so lighting changed with the view direction. An object that has
// not moved since it was last drawn (lamps, furniture, closed doors, idle AI)
// is kept while out of view, for as long as the game says it still exists
// where it was, and it is near enough to the camera to matter.
struct CachedObject {
   std::vector<CapturedPrim> prims;
   uint64_t hash = 0;
   // which of its faces the game drew turned toward the camera when it was
   // last made ready (front_hash): its faces turned away are given as their
   // texture's look seen from the front, or only cast shadows (a face never
   // seen from the front, the one of two back to back turned away) -- that
   // decided from where the camera was then, so a capture the same in shape
   // but with other faces toward the camera is made ready anew
   uint64_t frontHash = 0;
   uint32_t frame = 0;
   int unchanged = 0;
   bool posed = false;
   // a model drawn in pieces (one in each cell it reaches into) and never
   // whole: the triangles of every piece seen since it last moved, so a
   // capture of pieces already known changes nothing
   std::unordered_set<uint64_t> pieceKeys;
   // its triangles by where they lie, for same_within (built when needed)
   std::shared_ptr<struct TolIndex> tol;
   int pieceMerges = 0;       // pieces added since; past 8 it is taken to be moving in place
   int creature = -1;         // the game's say (-1 not asked yet)
   float pose[6] = {};
   float center[3] = {};   // meters
   bool whole = false;     // captured unclipped by the view
   std::vector<RgNormalPacked32> normals;   // of prims' vertices, computed for normalsHash
   uint64_t normalsHash = 0;
   float bmin[3] = {}, bmax[3] = {};   // meters
   bool passLight = false;   // a small fixture around a light: it does not block it
   bool passGiven = false;   // passLight as last given (a change: its shadows given anew)
   float glowGiven = 1.0f;   // its glowing parts' scale last given (its light's now / most), for the inspector
   float highlightGiven = 0.0f;   // the game's highlight on it last given (in reach and usable)
   bool settled = false;     // prims made steady and given normals for hash
   bool keptOut = false;     // given out of view last frame
   bool unseenGiven = false; // last given unseen by the camera (see g_uploadUnseen)
   uint32_t givenFrame = 0;  // last given to the path tracer
   size_t givenTris = 0;     // how many triangles it had when last given
   // each texture's look as a face turned toward the camera (flags, glow,
   // colour), for its faces captured turned away: kept across frames
   std::unordered_map<std::string, CapturedPrim> looks;
   // as given to the path tracer last time: this frame's faces are put in
   // its order, so each vertex is the same vertex as last frame (see
   // match_previous)
   std::vector<CapturedPrim> prev;
   bool prevTaken = false;  // prev is last given prims, swapped in (not copied) with this capture
   bool splitGiven = false; // last given split round a flame (c.split), not as c.prims
   bool fresh = false;      // captured anew this frame (not as it was)
   bool steadied = false;   // steady_faces done on this frame's capture
   bool matched = false;    // match_previous too
   bool pending = false;    // being made ready by another thread (EndPool): ends_wait before its prims are touched
   // a torch round its flame's light: its faces next to the flame let the
   // light out, the rest cast shadows (split: the near ones first)
   bool flameInside = false;
   float flameAt[3] = {};
   float flameReach = 0.12f;   // what lets the light out: within this of it (m)
   // a flat thing flush on a wall (a plaque, a poster): moved off it a little
   // (wall_offset), found again only when it moves
   bool wallChecked = false;
   float wallPose[6] = {};
   float wallOffset[3] = {};
   bool wallApplied = false;   // to this capture
   std::vector<CapturedPrim> split;
   std::vector<uint64_t> ids;   // its primitives' names (object_prim_ids), kept while they last
   size_t splitNear = 0;
   bool splitValid = false;
};

// cached objects farther than this from the camera are not drawn out of view
constexpr float kKeepDistance = 60.0f;

// The log of models near the camera that leave the traced scene or lose much
// of their shape (logs/thief.log), to find what makes models pop in and out.
int g_modelLogLines = 0;
constexpr int kModelLogMax = 400;
// The renderer's running notes -- each light coming into and out of the traced
// set, brightness changes, models leaving the scene, lamp glow decisions, the
// light reach -- are for working on the renderer: off unless asked for
// (log_detail = 1 in rt_settings.txt, THIEF_RT_LOG_DETAIL=1, or the performance
// log on). They cost frame time where the log is slow to write (Windows).
bool rt_log_detail()
{
   return g_cfg.logDetail || g_cfg.perfLog;
}

void log_model_change(uint32_t obj, const char *what, ...);

std::unordered_map<uint32_t, CachedObject> g_objects;
uint32_t g_frameNumber = 1;
struct DroppedObject {
   uint32_t obj, frame;
   const char *why;
};
std::deque<DroppedObject> g_droppedObjects;   // the last few, for the inspector
void note_dropped(uint32_t obj, const char *why)
{
   g_droppedObjects.push_back({obj, g_frameNumber, why});
   while (g_droppedObjects.size() > 12)
      g_droppedObjects.pop_front();
}
uint32_t g_currentObject = 0;
uint32_t g_emptyCaptures = 0, g_pieceCaptures = 0;   // for the inspector
bool g_currentWhole = false;
bool g_currentNoShadow = false;
bool g_currentFirstPerson = false;
std::vector<CapturedPrim> g_currentCapture;
bool g_emissiveSpriteNow = false;

// Smoke and steam: the particles the game draws as flat sprites, turned into
// puffs of the path tracer's volumetric smoke (lit by the lamps around them,
// darkening what is behind). Collected while the scene is drawn, sent with
// the frame. The volume's depth slices are long (its grid is 64 deep), so a
// puff must be at least about a slice across to be seen at all: too small or
// too far for that, a particle stays the game's sprite.
struct SmokePuff {
   float pos[3];
   float radius;
   float albedo[3];
   float density;   // as the volume wants it: optical depth per slice, x 1000
};
std::vector<SmokePuff> g_smokePuffs;   // this frame's
constexpr size_t kSmokeBudget = 112;   // (128 in all, the heat haze's at the end)
constexpr float kSmokeOnlyFar = 16.0f; // the volume's reach when only the smoke uses it
float g_smokeSlice = kSmokeOnlyFar / 64.0f;   // the volume's slice length, last frame
float g_smokeReach = kSmokeOnlyFar * 0.85f;   // and how far its smoke goes
uint32_t g_smokeKeptSprites = 0;      // smoke left as sprites this frame (too small, far, many)
bool g_currentPuffed = false;         // the object being drawn gave smoke puffs

// More puffs than the volume takes (a steam vent's 250 particles; it takes
// 112): neighbours merged, on a grid in the world, coarser until they fit.
// (Those past the budget were left sprites: which ones, the order they were
// drawn in decided, and it changed as the view turned -- the steam flicked
// between the volume and the flat sprites.) A merged puff keeps their
// smoke: its mass (density x radius^3), at their centre of mass, as big as
// their volumes together or as their spread, its colour theirs.
void merge_smoke_puffs(std::vector<SmokePuff> &puffs, size_t budget)
{
   float cell = 0.2f;
   while (puffs.size() > budget && cell < 100.0f) {
      struct Acc {
         double mass = 0, pos[3] = {0, 0, 0}, alb[3] = {0, 0, 0}, vol = 0;
         float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
      };
      std::unordered_map<int64_t, size_t> at;
      std::vector<Acc> acc;
      for (const SmokePuff &p : puffs) {
         const int64_t kx = int64_t(std::floor(p.pos[0] / cell)) & 0xfffff;
         const int64_t ky = int64_t(std::floor(p.pos[1] / cell)) & 0xfffff;
         const int64_t kz = int64_t(std::floor(p.pos[2] / cell)) & 0xfffff;
         const int64_t key = (kx << 40) | (ky << 20) | kz;
         auto it = at.find(key);
         if (it == at.end()) {
            it = at.emplace(key, acc.size()).first;
            acc.emplace_back();
         }
         Acc &a = acc[it->second];
         const double r3 = double(p.radius) * p.radius * p.radius;
         const double m = double(p.density) * r3;
         a.mass += m;
         a.vol += r3;
         for (int k = 0; k < 3; ++k) {
            a.pos[k] += m * p.pos[k];
            a.alb[k] += m * p.albedo[k];
            a.lo[k] = std::min(a.lo[k], p.pos[k] - p.radius);
            a.hi[k] = std::max(a.hi[k], p.pos[k] + p.radius);
         }
      }
      std::vector<SmokePuff> out;
      out.reserve(acc.size());
      for (const Acc &a : acc) {
         if (a.mass <= 0)
            continue;
         SmokePuff p;
         float spread = 0;
         for (int k = 0; k < 3; ++k) {
            p.pos[k] = float(a.pos[k] / a.mass);
            p.albedo[k] = float(a.alb[k] / a.mass);
            spread = std::max(spread, 0.5f * (a.hi[k] - a.lo[k]));
         }
         p.radius = std::max(float(std::cbrt(a.vol)), 0.7f * spread);
         p.density = float(a.mass / (double(p.radius) * p.radius * p.radius));
         out.push_back(p);
      }
      puffs.swap(out);
      cell *= 1.4f;
   }
   if (puffs.size() > budget)
      puffs.resize(budget);
}

uint64_t hash_prims(const std::vector<CapturedPrim> &prims)
{
   uint64_t h = 1469598103934665603ull;
   auto mix = [&h](const void *data, size_t n) {
      const uint8_t *b = static_cast<const uint8_t *>(data);
      for (size_t i = 0; i < n; ++i)
         h = (h ^ b[i]) * 1099511628211ull;
   };
   for (const CapturedPrim &p : prims) {
      for (const RgPrimitiveVertex &v : p.verts) {
         // quantized: lighting jitter in the vertex colours is not a change
         int32_t q[3] = {int32_t(v.position[0] * 256), int32_t(v.position[1] * 256),
                         int32_t(v.position[2] * 256)};
         mix(q, sizeof(q));
      }
      mix(p.texture.data(), p.texture.size());
   }
   return h;
}

// Vertex normals for captured triangles. The game hands over only positions;
// a zero normal decodes in RTGL1 as straight down, and the shader then bends
// that toward each pixel's view direction to keep it plausible -- so models
// were lit by the angle you looked at them from, changing as you walked up to
// them. Smooth across edges up to 60 degrees (round lamp shades, posts), keep
// sharper creases (box corners, the two faces of a thin part) hard.
void compute_normals(CapturedPrim *prims, size_t count)
{
   // The corners at each place are found by sorting (place, corner) pairs:
   // a map of lists made a heap allocation for every place of every moving
   // character every frame -- milliseconds a frame in a crowd. (The same
   // corners, summed in the same order: the same normals.)
   static thread_local std::vector<float> faceN, unitN;               // per triangle: area-weighted, unit
   static thread_local std::vector<std::pair<uint32_t, uint32_t>> corners;   // (prim, vertex)
   static thread_local std::vector<std::pair<uint64_t, uint32_t>> places;    // (place, corner)
   auto key = [](const float *p) {
      auto q = [](float x) { return uint64_t(uint32_t(int32_t(std::lround(x * 1024.0f))) & 0x1fffffu); };
      return q(p[0]) | (q(p[1]) << 21) | (q(p[2]) << 42);
   };
   faceN.clear();
   corners.clear();
   places.clear();
   for (size_t pi = 0; pi < count; ++pi) {
      std::vector<RgPrimitiveVertex> &v = prims[pi].verts;
      for (size_t t = 0; t + 2 < v.size(); t += 3) {
         const float *a = v[t].position, *b = v[t + 1].position, *c = v[t + 2].position;
         const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
         const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
         faceN.push_back(e1[1] * e2[2] - e1[2] * e2[1]);
         faceN.push_back(e1[2] * e2[0] - e1[0] * e2[2]);
         faceN.push_back(e1[0] * e2[1] - e1[1] * e2[0]);
         for (int k = 0; k < 3; ++k) {
            places.emplace_back(key(v[t + k].position), uint32_t(corners.size()));
            corners.emplace_back(uint32_t(pi), uint32_t(t + k));
         }
      }
   }
   auto unit = [](const float *n, float *out) {
      const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      for (int k = 0; k < 3; ++k)
         out[k] = l > 1e-12f ? n[k] / l : (k == 2 ? 1.0f : 0.0f);
      return l > 1e-12f;
   };
   const size_t nTris = faceN.size() / 3;
   unitN.resize(nTris * 3);
   for (size_t i = 0; i < nTris; ++i)
      unit(&faceN[i * 3], &unitN[i * 3]);
   std::sort(places.begin(), places.end());
   const float kCos = 0.5f;
   for (size_t g0 = 0; g0 < places.size();) {
      size_t g1 = g0 + 1;
      while (g1 < places.size() && places[g1].first == places[g0].first)
         ++g1;
      for (size_t i = g0; i < g1; ++i) {
         const uint32_t ci = places[i].second;
         const size_t ti = ci / 3;
         const float *mine = &unitN[ti * 3];
         float sum[3] = {0, 0, 0};
         for (size_t j = g0; j < g1; ++j) {
            const size_t oi = places[j].second / 3;
            const float *on = &unitN[oi * 3];
            if (oi != ti && mine[0] * on[0] + mine[1] * on[1] + mine[2] * on[2] < kCos)
               continue;
            for (int k = 0; k < 3; ++k)
               sum[k] += faceN[oi * 3 + k];   // area weighted
         }
         float n[3];
         if (!unit(sum, n))
            memcpy(n, mine, sizeof(n));
         RgPrimitiveVertex &dst = prims[corners[ci].first].verts[corners[ci].second];
         dst.normalPacked = rt.rgUtilPackNormal ? rt.rgUtilPackNormal(n[0], n[1], n[2]) : 0;
      }
      g0 = g1;
   }
}

// The game draws the faces of a model that are turned toward the camera; the
// ones turned away were captured too, as shadow-only. Which is which changed
// with every step: a face the path tracer's bounce light (and what it sees
// in a reflection) did not see one moment, it did the next, and a glass pane
// captured from behind was a solid shadow caster -- the shadows and light
// that came and went as you walked up to a lamp (frozen models: steady).
// So every face is given as seen, by the look its texture has from the front;
// only one of each pair of coincident opposite faces (a two-sided part) stays
// shadow-only, chosen by a fixed rule, so the two do not fight. The order of
// everything is fixed too, so the same model gives the same primitives.
//
// A model that moves or animates is ordered by what does not change as it
// does: its texture coordinates (and, between faces mapped alike -- a left
// and a right arm -- where they are on the model, turned with it). The game
// draws a model's faces in an order that changes as they turn toward or away
// from the camera; given so, a face's vertices were other vertices each
// frame, the path tracer's motion vectors pointed anywhere, and its denoiser
// threw its history away: characters and horses flickered and blotched as
// they walked (frozen models: steady). pose: the game's (feet, fixang), or
// null for a model holding still.
}   // namespace
extern "C" void poster_backs(std::vector<CapturedPrim> &prims);   // (below, among the extern "C")
namespace {

void steady_faces(CachedObject &c, const float *pose = nullptr)
{
   PartTimer partTimer(main_part(g_capParts.faces));
   for (const CapturedPrim &p : c.prims)
      if (!(p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) && !p.sprite) {
         // (one look a texture, kept: a texture with a glowing part and a
         // plain one gave its back faces the one or the other by the view)
         auto f = c.looks.find(p.texture);
         if (f != c.looks.end() && f->second.flags != p.flags)
            continue;
         CapturedPrim look = p;
         look.verts.clear();
         c.looks[p.texture] = look;
      }
   struct Tri {
      std::array<int64_t, 9> key;   // the corners, 2 mm grid, sorted
      std::array<int64_t, 9> order; // a moving model's: its corners' texture coordinates, then its place
      float n[3];
      const CapturedPrim *from;
      size_t at;
      bool shadowOnly;
   };
   std::vector<Tri> tris;
   std::vector<CapturedPrim> keep;   // sprites: as they are
   for (const CapturedPrim &p : c.prims) {
      if (p.sprite) {
         keep.push_back(p);
         continue;
      }
      for (size_t t = 0; t + 2 < p.verts.size(); t += 3) {
         Tri tri{};
         std::array<std::array<int64_t, 3>, 3> q;
         for (int k = 0; k < 3; ++k)
            for (int j = 0; j < 3; ++j)
               q[k][j] = int64_t(std::llround(p.verts[t + k].position[j] * 500.0f));
         std::sort(q.begin(), q.end());
         for (int k = 0; k < 3; ++k)
            for (int j = 0; j < 3; ++j)
               tri.key[k * 3 + j] = q[k][j];
         if (pose) {
            std::array<std::array<int64_t, 2>, 3> uv;
            float m[3] = {0, 0, 0};
            for (int k = 0; k < 3; ++k) {
               uv[k][0] = int64_t(std::llround(p.verts[t + k].texCoord[0] * 8192.0f));
               uv[k][1] = int64_t(std::llround(p.verts[t + k].texCoord[1] * 8192.0f));
               for (int j = 0; j < 3; ++j)
                  m[j] += p.verts[t + k].position[j] / 3.0f;
            }
            std::sort(uv.begin(), uv.end());
            for (int k = 0; k < 3; ++k) {
               tri.order[k * 2] = uv[k][0];
               tri.order[k * 2 + 1] = uv[k][1];
            }
            // where on the model, in its own turn (15 cm cells)
            const float h = pose[5] * (6.2831853f / 65536.0f);
            const float dx = m[0] - pose[0] * kMetersPerUnit, dy = m[1] - pose[1] * kMetersPerUnit,
                        dz = m[2] - pose[2] * kMetersPerUnit;
            const float lx = dx * std::cos(h) + dy * std::sin(h), ly = -dx * std::sin(h) + dy * std::cos(h);
            tri.order[6] = int64_t(std::floor(lx / 0.15f));
            tri.order[7] = int64_t(std::floor(ly / 0.15f));
            tri.order[8] = int64_t(std::floor(dz / 0.15f));
         }
         const float *a = p.verts[t].position, *b = p.verts[t + 1].position, *e = p.verts[t + 2].position;
         const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
         const float e2[3] = {e[0] - a[0], e[1] - a[1], e[2] - a[2]};
         tri.n[0] = e1[1] * e2[2] - e1[2] * e2[1];
         tri.n[1] = e1[2] * e2[0] - e1[0] * e2[2];
         tri.n[2] = e1[0] * e2[1] - e1[1] * e2[0];
         tri.from = &p;
         tri.at = t;
         tris.push_back(tri);
      }
   }
   // a fixed order: by corners, then by facing
   const float ref[3] = {0.267f, 0.535f, 0.802f};
   auto facing = [&ref](const Tri &t) { return t.n[0] * ref[0] + t.n[1] * ref[1] + t.n[2] * ref[2]; };
   // (two faces on the same corners turned the same way -- a model with a
   // part twice over, mapped two ways: a Remastered door's slab -- by their
   // mapping, not by the hair between their facings: that tipped one way or
   // the other each frame as the door swung, the one seen and the one only
   // casting shadows changed places, and the door flickered and juddered)
   auto uvMid = [](const Tri &t) {
      const RgPrimitiveVertex *v = &t.from->verts[t.at];
      return std::array<float, 2>{v[0].texCoord[0] + v[1].texCoord[0] + v[2].texCoord[0],
                                  v[0].texCoord[1] + v[1].texCoord[1] + v[2].texCoord[1]};
   };
   std::sort(tris.begin(), tris.end(), [&](const Tri &x, const Tri &y) {
      if (x.key != y.key)
         return x.key < y.key;
      const float fx = facing(x), fy = facing(y);
      if ((fx >= 0) != (fy >= 0))
         return fx >= 0;   // (turned toward the fixed direction first)
      const auto ux = uvMid(x), uy = uvMid(y);
      if (ux != uy)
         return ux < uy;
      return fx > fy;
   });
   // the same corners again: a coincident face; facing the other way, it is
   // the back of a two-sided part and only casts shadows
   for (size_t i = 1; i < tris.size(); ++i)
      if (tris[i].key == tris[i - 1].key) {
         const float d = tris[i].n[0] * tris[i - 1].n[0] + tris[i].n[1] * tris[i - 1].n[1] +
                         tris[i].n[2] * tris[i - 1].n[2];
         tris[i].shadowOnly = true;   // the same way, a duplicate: shadow-only too
         (void)d;
      }
   // Two faces back to back in one plane but cut into triangles another
   // way (a sign's printed front and its plain back, a box scaled flat):
   // the corners differ, so the rule above missed them, and both were seen
   // -- the path tracer hit the one or the other, and the denoiser blended
   // them into a grey smear. The one the game turned away from the camera
   // (captured shadow-only) only casts shadows where the other covers it.
   if (tris.size() <= 800) {
      struct Flat { float n[3], c[3], p[4][3]; bool ok; };
      std::vector<Flat> fl(tris.size());
      for (size_t i = 0; i < tris.size(); ++i) {
         const Tri &t = tris[i];
         Flat &f = fl[i];
         const float l = std::sqrt(t.n[0] * t.n[0] + t.n[1] * t.n[1] + t.n[2] * t.n[2]);
         f.ok = l > 1e-10f;
         if (!f.ok)
            continue;
         const RgPrimitiveVertex *v = &t.from->verts[t.at];
         for (int k = 0; k < 3; ++k) {
            f.n[k] = t.n[k] / l;
            f.c[k] = (v[0].position[k] + v[1].position[k] + v[2].position[k]) / 3.0f;
         }
         // test points: the middle and toward each corner
         for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k)
               f.p[j][k] = 0.6f * v[j].position[k] + 0.2f * v[(j + 1) % 3].position[k] + 0.2f * v[(j + 2) % 3].position[k];
         for (int k = 0; k < 3; ++k)
            f.p[3][k] = f.c[k];
      }
      auto inside = [&](const float *q, size_t j) {
         const RgPrimitiveVertex *v = &tris[j].from->verts[tris[j].at];
         const float *n = fl[j].n;
         for (int e = 0; e < 3; ++e) {
            const float *a = v[e].position, *bb = v[(e + 1) % 3].position;
            const float u[3] = {bb[0] - a[0], bb[1] - a[1], bb[2] - a[2]};
            const float w[3] = {q[0] - a[0], q[1] - a[1], q[2] - a[2]};
            const float x[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]};
            const float ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
            if ((x[0] * n[0] + x[1] * n[1] + x[2] * n[2]) / std::max(ul, 1e-6f) < -0.001f)
               return false;
         }
         return true;
      };
      auto away = [&](size_t i) { return (tris[i].from->flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) != 0; };
      // Each turned-away face is tried only against the seen ones near it
      // (their boxes, along x, then y and z): against every face, a
      // character of 800 cost some 300,000 tests every frame it moved, a
      // millisecond each -- a street of people slowed the game right down.
      std::vector<std::array<float, 6>> box(tris.size());
      for (size_t i = 0; i < tris.size(); ++i) {
         const RgPrimitiveVertex *v = &tris[i].from->verts[tris[i].at];
         for (int k = 0; k < 3; ++k) {
            box[i][k] = std::min({v[0].position[k], v[1].position[k], v[2].position[k]});
            box[i][k + 3] = std::max({v[0].position[k], v[1].position[k], v[2].position[k]});
         }
      }
      std::vector<uint32_t> seen;
      float widest = 0.0f;
      for (size_t j = 0; j < tris.size(); ++j)
         if (fl[j].ok && !tris[j].shadowOnly && !away(j)) {
            seen.push_back(uint32_t(j));
            widest = std::max(widest, box[j][3] - box[j][0]);
         }
      std::sort(seen.begin(), seen.end(), [&](uint32_t x, uint32_t y) { return box[x][0] < box[y][0]; });
      for (size_t i = 0; i < tris.size(); ++i) {
         if (!fl[i].ok || tris[i].shadowOnly || !away(i))
            continue;
         // (as near as a face tilted the most the test allows could be: the
         // planes 3 mm apart at the middle, up to a fifth of its size at its
         // corners)
         const float kNear = 0.01f + 0.2f * std::max({box[i][3] - box[i][0], box[i][4] - box[i][1], box[i][5] - box[i][2]});
         const float from = box[i][0] - widest - kNear, to = box[i][3] + kNear;
         auto first = std::lower_bound(seen.begin(), seen.end(), from,
                                       [&](uint32_t x, float v) { return box[x][0] < v; });
         for (auto it = first; it != seen.end() && box[*it][0] <= to && !tris[i].shadowOnly; ++it) {
            const size_t j = *it;
            if (box[j][3] < box[i][0] - kNear || box[j][1] > box[i][4] + kNear || box[j][4] < box[i][1] - kNear ||
                box[j][2] > box[i][5] + kNear || box[j][5] < box[i][2] - kNear)
               continue;
            const float *ni = fl[i].n, *nj = fl[j].n;
            if (ni[0] * nj[0] + ni[1] * nj[1] + ni[2] * nj[2] > -0.985f)
               continue;
            const float d = (fl[i].c[0] - fl[j].c[0]) * nj[0] + (fl[i].c[1] - fl[j].c[1]) * nj[1] +
                            (fl[i].c[2] - fl[j].c[2]) * nj[2];
            if (std::fabs(d) > 0.003f)
               continue;
            for (int s = 0; s < 4; ++s)
               if (inside(fl[i].p[s], j)) {
                  tris[i].shadowOnly = true;
                  break;
               }
         }
      }
   }
   // a moving model: then in the order that does not change as it moves
   if (pose)
      std::stable_sort(tris.begin(), tris.end(), [&](const Tri &x, const Tri &y) {
         if (x.from->texture != y.from->texture)
            return x.from->texture < y.from->texture;
         return x.order < y.order;
      });
   // regroup: by texture and final look, in a fixed order
   std::map<std::pair<std::string, int>, CapturedPrim> out;
   for (const Tri &t : tris) {
      const CapturedPrim &src = *t.from;
      const bool wasShadow = (src.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) != 0;
      const CapturedPrim *look = &src;
      bool shadowOnly = t.shadowOnly;
      if (wasShadow && !shadowOnly) {
         auto f = c.looks.find(src.texture);
         if (f == c.looks.end())
            shadowOnly = true;   // never seen from the front yet: as it was
         else
            look = &f->second;
      }
      // (by its look too: two looks of a texture in one primitive took the
      // first one's, which with the view became the other's)
      const CapturedPrim &as = shadowOnly ? src : *look;
      const std::pair<std::string, int> key{
         src.texture, shadowOnly ? 1 : int(2 + ((as.flags & 0xffffu) << 2) + (as.emissive > 0.0f ? 1 : 0))};
      auto it = out.find(key);
      if (it == out.end()) {
         CapturedPrim p = shadowOnly ? src : *look;
         p.verts.clear();
         if (shadowOnly) {
            p.flags = RG_MESH_PRIMITIVE_SHADOW_ONLY | (src.flags & RG_MESH_PRIMITIVE_ALPHA_TESTED);
            p.emissive = 0.0f;
         }
         it = out.emplace(key, std::move(p)).first;
      }
      for (int k = 0; k < 3; ++k)
         it->second.verts.push_back(src.verts[t.at + k]);
   }
   std::vector<CapturedPrim> prims;
   for (auto &e : out)
      prims.push_back(std::move(e.second));
   for (CapturedPrim &p : keep)
      prims.push_back(std::move(p));
   // a poster's board behind it again only a shadow: the board kept as seen
   // here -- the game draws it facing the camera, so it counts as a face
   // ever seen -- undid poster_backs' work, and Black Parade's broadsides
   // had their grey board round the torn edges after all
   poster_backs(prims);
   c.prims = std::move(prims);
}

// the same as hash_prims, but the same for the same triangles in any order
// one triangle's key, as hash_prims_unordered makes them
uint64_t triangle_key(uint64_t textureHash, const RgPrimitiveVertex *v)
{
   uint64_t h = textureHash;
   uint64_t corner[3];
   for (int k = 0; k < 3; ++k) {
      uint64_t ch = 0;
      for (int j = 0; j < 3; ++j)
         ch = ch * 1000003ull + uint64_t(int64_t(std::lround(v[k].position[j] * 256.0f)));
      for (int j = 0; j < 2; ++j)
         ch = ch * 1000003ull + uint64_t(int64_t(std::lround(v[k].texCoord[j] * 1024.0f)));
      corner[k] = ch;
   }
   std::sort(corner, corner + 3);
   for (uint64_t ch : corner)
      h = (h ^ ch) * 1099511628211ull;
   return h;
}

uint64_t texture_hash(const std::string &t)
{
   uint64_t th = 1469598103934665603ull;
   for (unsigned char ch : t)
      th = (th ^ ch) * 1099511628211ull;
   return th;
}

// A model's triangles by where they lie (1 cm cells), to tell its capture
// apart from a near copy of it: same_within.
struct TolIndex {
   uint64_t forHash = 0;
   float cell = 0.0f;
   struct Corner { float p[3], uv[2]; };
   std::vector<Corner> tris;   // three a triangle (copies: the model's own arrays are replaced)
   std::vector<uint64_t> tex;
   std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
};
inline uint64_t tol_cell(int64_t x, int64_t y, int64_t z)
{
   return (uint64_t(x) * 73856093ull) ^ (uint64_t(y) * 19349663ull) ^ (uint64_t(z) * 83492791ull);
}
uint64_t texture_hash(const std::string &t);

// Whether a capture is the model already held, to within 2 mm. A model's
// vertices reach the capture through the camera (object to camera to world,
// in floats): as the camera turned they wobbled by a fraction of a
// millimetre, and its exact fingerprint (to 4 mm) changed whenever one of
// thousands crossed a step -- Black Parade's chains between the towers,
// 8235 vertices each, made anew nearly every frame, 9 ms a frame looking up.
bool same_within(struct CachedObject &c, const std::vector<CapturedPrim> &cap);

uint64_t hash_prims_unordered(const std::vector<CapturedPrim> &prims)
{
   uint64_t sum = 0, x = 0;
   for (const CapturedPrim &p : prims) {
      if (p.sprite)
         continue;
      uint64_t th = 1469598103934665603ull;
      // (an animated texture by its frames' one name: a model whose texture
      // only turns to its next frame has not changed -- its textures are
      // brought up to date as it is kept, RenderRTObjectEnd)
      for (unsigned char ch : p.family.empty() ? p.texture : p.family)
         th = (th ^ ch) * 1099511628211ull;
      for (size_t t = 0; t + 2 < p.verts.size(); t += 3) {
         uint64_t h = th;
         uint64_t corner[3];
         for (int k = 0; k < 3; ++k) {
            uint64_t ch = 0;
            for (int j = 0; j < 3; ++j)
               ch = ch * 1000003ull + uint64_t(int64_t(std::lround(p.verts[t + k].position[j] * 256.0f)));
            // and where its texture lies on it: a scrolling texture (running
            // water) changes only that, and a model taken as unchanged froze
            for (int j = 0; j < 2; ++j)
               ch = ch * 1000003ull + uint64_t(int64_t(std::lround(p.verts[t + k].texCoord[j] * 1024.0f)));
            corner[k] = ch;
         }
         std::sort(corner, corner + 3);
         for (uint64_t ch : corner)
            h = (h ^ ch) * 1099511628211ull;
         h ^= h >> 29;
         sum += h;
         x ^= h * 0x9E3779B97F4A7C15ull;
      }
   }
   return sum ^ (x << 1);
}

// The faces of a capture the game drew turned toward the camera (see
// CachedObject::frontHash).
uint64_t front_hash(const std::vector<CapturedPrim> &prims)
{
   static std::vector<CapturedPrim> front;
   front.clear();
   for (const CapturedPrim &p : prims)
      if (!(p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) && !p.sprite)
         front.push_back(p);
   return hash_prims_unordered(front);
}

float g_uploadHighlight = 0.0f;   // upload_captured: the model being given is the highlit one
}   // namespace
extern "C" int highlit_obj;                 // objlight.c: the object in reach (ObjID)
extern "C" float objlight_highlight_level;  // how much the game lights it up (highlight_level)
namespace {

// Thief's own RTGL1 (patches/rtgl1-lib/0016): a primitive given with this flag
// has the same vertices and indices as when last given under its id -- the
// path tracer keeps what it found from them then (a key and a cell, from every
// vertex) instead of finding it again. (A library without the patch ignores it.)
constexpr RgMeshPrimitiveFlags kRtPrimUnchanged = 1u << 29;

void upload_captured(uint64_t id, const CapturedPrim &p, bool passLight = false, bool unchanged = false,
                     float glowScale = 1.0f, float lampGlow = 0.0f)
{
   // (a lamp's glowing parts as bright as its light is now: dark when it is
   // off; lampGlow: its shade or glass, lit by its own light, see upload_objects)
   const float pEmissive = std::max(p.emissive * glowScale, lampGlow);
   // a torch's own model sits around its light: as a shadow caster it put
   // the light out (lit or doused, the room looked the same)
   if (passLight && (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY))
      return;
   // Flat: each face shaded by its own direction. RTGL1 bent a blended
   // normal toward the viewer where it disagreed with the face (to keep
   // reflections out of the surface), so smooth shading changed with the
   // angle a model was seen from -- light that came and went as you moved.
   // (rt/bin/shaders sanitizeNormal now bends only a normal turned away from
   // the viewer: smooth is the default.)
   const RgMeshPrimitiveFlags shading =
      g_cfg.smoothModels ? 0u : RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_FORCE_EXACT_NORMALS);
   // A glowing part (a lamp's bulb, a torch's flame cup) as Blood RT's: it
   // looks lit, but gives the bounce light only a little of it -- the light
   // it stands for is traced already, and a small bright emitter that only
   // random bounce rays find is a splotch on every wall around it.
   // (Garrett's own body: the camera is inside it, every face of it turned
   // away and taken as shadow-only -- it is all there is of him, for the
   // mirrors too)
   // (Not seen at all -- "Garrett himself seen" off: every face of him
   // shadow-only, nothing of him in mirrors or water, only his shadow.)
   const RgMeshPrimitiveFlags own =
      !g_uploadViewer ? p.flags
      : g_cfg.playerLegs ? p.flags & ~RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_SHADOW_ONLY)
                         : p.flags | RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_SHADOW_ONLY);
   const bool opaque = !(own & (RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_SHADOW_ONLY)) && !p.sprite;
   const float ambient = opaque ? ambient_emissive() : 0.0f;
   // the object the player can pick up or use, lit up as the game lights it
   // (Dark adds its highlight to the model's lighting, which the path tracer
   // replaces: nothing showed which object was in reach)
   const float highlight = opaque ? g_uploadHighlight : 0.0f;
   const bool glows = (pEmissive > 0.0f || highlight > 0.0f) && opaque;
   const RgMeshPrimitiveFlags glowFlags =
      glows ? RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_EMISSIVE_OVERRIDE | RG_MESH_PRIMITIVE_EMISSIVE_SCREEN_SCALED) : 0u;
   auto prim = RgMeshPrimitiveInfo{
      .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_INFO,
      .pNext = nullptr,
      .flags = own | shading | glowFlags |
               (passLight ? RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_NO_SHADOW) : 0u) |
               (unchanged ? kRtPrimUnchanged : 0u),
      .primitiveIndexInMesh = 0,
      .pVertices = p.verts.data(),
      .vertexCount = uint32_t(p.verts.size()),
      .pIndices = nullptr,
      .indexCount = 0,
      .pTextureName = p.texture.empty() ? nullptr : p.texture.c_str(),
      .textureFrame = 0,
      .color = p.color,
      .emissive = std::max({pEmissive, ambient, highlight}),
      .classicLight = 1.0f,
      .emissiveGi = glows ? std::max(pEmissive * 0.06f, ambient) : 0.0f,
   };
   upload(id, prim, p.firstPerson);
}

uint32_t g_cachedDrawn = 0;
// this frame's models for the performance log
uint32_t g_perfModels = 0, g_perfPrims = 0;
size_t g_perfTris = 0;

// A model's primitive named by its texture and kind, the n-th such in the
// model, not by its place in the list: the list's order changed as faces
// turned toward or away, and RTGL1 matched the wrong primitives between
// frames (a walking character smeared).
// A model captured anew is given to the path tracer with its faces in the
// order it had last frame, each turned to start at the same corner. The path
// tracer finds where each vertex was last frame by its place in the
// primitive (and only if the primitive has as many as before); the game draws
// a model's faces in an order that changes with the view and as it animates,
// so given as drawn, a vertex was another vertex last frame, its motion
// pointed anywhere and the denoiser threw its history away -- the flicker and
// blotches on characters, a swinging sign, a lamp walked up to (frozen
// models: steady). A face is found again by its corners where it has not
// moved, else by where its texture lies on it (the same as it animates),
// the nearest such face where several are mapped alike (a left and a right
// arm).
namespace {
inline uint64_t corner_hash(int64_t a, int64_t b, int64_t c = 0)
{
   uint64_t h = 1469598103934665603ull;
   for (int64_t v : {a, b, c})
      h = (h ^ uint64_t(v)) * 1099511628211ull;
   return h ^ (h >> 31);
}
// a face's corners, in any order of the three, with the way it winds
inline uint64_t face_key(uint64_t k0, uint64_t k1, uint64_t k2, uint64_t salt)
{
   const int odd = (int(k0 > k1) + int(k0 > k2) + int(k1 > k2)) & 1;   // its winding
   uint64_t k[3] = {k0, k1, k2};
   std::sort(k, k + 3);
   uint64_t h = salt ^ uint64_t(odd);
   for (uint64_t v : k)
      h = (h ^ v) * 0x9E3779B97F4A7C15ull;
   return h ^ (h >> 29);
}
inline uint64_t place_key(const RgPrimitiveVertex *v)
{
   uint64_t k[3];
   for (int i = 0; i < 3; ++i)
      k[i] = corner_hash(std::llround(v[i].position[0] * 500.0f), std::llround(v[i].position[1] * 500.0f),
                         std::llround(v[i].position[2] * 500.0f));
   return face_key(k[0], k[1], k[2], 0x51ull);
}
inline uint64_t map_key(const RgPrimitiveVertex *v)
{
   uint64_t k[3];
   for (int i = 0; i < 3; ++i)
      k[i] = corner_hash(std::llround(v[i].texCoord[0] * 4096.0f), std::llround(v[i].texCoord[1] * 4096.0f));
   return face_key(k[0], k[1], k[2], 0xA3ull);
}
}   // namespace

void match_faces(CapturedPrim &p, const CapturedPrim &q)
{
   const size_t np = p.verts.size() / 3, nq = q.verts.size() / 3;
   if (!np || !nq)
      return;
   // the same faces, in the same order and turn, as last frame: as they are
   if (np == nq && memcmp(p.verts.data(), q.verts.data(), p.verts.size() * sizeof(RgPrimitiveVertex)) == 0)
      return;
   // (sorted lists, not hash maps of lists: those were thousands of small
   // allocations a model, every frame it moved)
   using Keyed = std::pair<uint64_t, uint32_t>;
   std::vector<Keyed> byPlace(nq), byMap(nq);
   std::vector<std::array<float, 3>> qMid(nq);
   for (size_t j = 0; j < nq; ++j) {
      const RgPrimitiveVertex *v = &q.verts[j * 3];
      byPlace[j] = {place_key(v), uint32_t(j)};
      byMap[j] = {map_key(v), uint32_t(j)};
      for (int k = 0; k < 3; ++k)
         qMid[j][k] = (v[0].position[k] + v[1].position[k] + v[2].position[k]) / 3.0f;
   }
   std::sort(byPlace.begin(), byPlace.end());
   std::sort(byMap.begin(), byMap.end());
   // the faces of a key, in their order last frame
   struct Range {
      const Keyed *b = nullptr, *e = nullptr;
      const Keyed *begin() const { return b; }
      const Keyed *end() const { return e; }
   };
   auto find = [](const std::vector<Keyed> &list, uint64_t key) {
      auto lo = std::lower_bound(list.begin(), list.end(), Keyed{key, 0});
      Range r;
      r.b = r.e = list.data() + (lo - list.begin());
      while (r.e != list.data() + list.size() && r.e->first == key)
         ++r.e;
      return r;
   };
   std::vector<int32_t> slot(np, -1);
   std::vector<char> taken(nq, 0);
   size_t matched = 0;
   for (size_t i = 0; i < np; ++i) {
      const Range f = find(byPlace, place_key(&p.verts[i * 3]));
      for (const Keyed &kj : f) {
         const uint32_t j = kj.second;
         if (!taken[j]) {
            taken[j] = 1;
            slot[i] = int32_t(j);
            ++matched;
            break;
         }
      }
   }
   if (matched < np)
      for (size_t i = 0; i < np; ++i) {
         if (slot[i] >= 0)
            continue;
         const RgPrimitiveVertex *v = &p.verts[i * 3];
         const Range f = find(byMap, map_key(v));
         if (f.b == f.e)
            continue;
         float m[3];
         for (int k = 0; k < 3; ++k)
            m[k] = (v[0].position[k] + v[1].position[k] + v[2].position[k]) / 3.0f;
         int32_t best = -1;
         float bestD = 1e30f;
         int looked = 0;
         for (const Keyed &kj : f) {
            const uint32_t j = kj.second;
            if (taken[j])
               continue;
            const float dx = qMid[j][0] - m[0], dy = qMid[j][1] - m[1], dz = qMid[j][2] - m[2];
            const float d = dx * dx + dy * dy + dz * dz;
            if (d < bestD) {
               bestD = d;
               best = int32_t(j);
            }
            if (++looked >= 64)
               break;   // (an untextured model: every face mapped alike)
         }
         if (best >= 0) {
            taken[size_t(best)] = 1;
            slot[i] = best;
         }
      }
   // The rest, in a small part (a door's slab, a lever): the nearest face
   // left, by where it is and how it is mapped together. A model's vertices
   // come back from the screen, its texture coordinates with them, so a
   // moving one's mapping was a hair off each frame (0.787, then 0.788): the
   // keys above missed, and a swinging door's slab was given in another
   // order every frame -- the path tracer saw its faces leap about, its
   // motion was nonsense, and the door juddered as it opened.
   if (matched < np && np * nq <= 65536) {
      std::vector<std::array<float, 2>> qUv(nq);
      for (size_t j = 0; j < nq; ++j) {
         const RgPrimitiveVertex *v = &q.verts[j * 3];
         for (int k = 0; k < 2; ++k)
            qUv[j][k] = (v[0].texCoord[k] + v[1].texCoord[k] + v[2].texCoord[k]) / 3.0f;
      }
      for (size_t i = 0; i < np; ++i) {
         if (slot[i] >= 0)
            continue;
         const RgPrimitiveVertex *v = &p.verts[i * 3];
         float m[3], uv[2];
         for (int k = 0; k < 3; ++k)
            m[k] = (v[0].position[k] + v[1].position[k] + v[2].position[k]) / 3.0f;
         for (int k = 0; k < 2; ++k)
            uv[k] = (v[0].texCoord[k] + v[1].texCoord[k] + v[2].texCoord[k]) / 3.0f;
         int32_t best = -1;
         float bestD = 0.3f * 0.3f;   // (no further than a frame's move could take it)
         for (size_t j = 0; j < nq; ++j) {
            if (taken[j])
               continue;
            const float dx = qMid[j][0] - m[0], dy = qMid[j][1] - m[1], dz = qMid[j][2] - m[2];
            const float du = qUv[j][0] - uv[0], dv = qUv[j][1] - uv[1];
            const float d = dx * dx + dy * dy + dz * dz + du * du + dv * dv;
            if (d < bestD) {
               bestD = d;
               best = int32_t(j);
            }
         }
         if (best >= 0) {
            taken[size_t(best)] = 1;
            slot[i] = best;
            ++matched;
         }
      }
   }
   std::vector<int32_t> from(nq, -1);
   for (size_t i = 0; i < np; ++i)
      if (slot[i] >= 0)
         from[size_t(slot[i])] = int32_t(i);
   std::vector<RgPrimitiveVertex> out;
   out.reserve(p.verts.size());
   auto put = [&](size_t i, const RgPrimitiveVertex *was) {
      const RgPrimitiveVertex *v = &p.verts[i * 3];
      int turn = 0;
      if (was) {
         // the turn of its corners that puts each where it was (a turn only:
         // the face keeps its winding)
         float best = 1e30f;
         for (int r = 0; r < 3; ++r) {
            float d = 0;
            for (int k = 0; k < 3; ++k) {
               const RgPrimitiveVertex &a = v[(k + r) % 3], &b = was[k];
               for (int j = 0; j < 2; ++j)
                  d += (a.texCoord[j] - b.texCoord[j]) * (a.texCoord[j] - b.texCoord[j]);
               for (int j = 0; j < 3; ++j)
                  d += (a.position[j] - b.position[j]) * (a.position[j] - b.position[j]);
            }
            if (d < best) {
               best = d;
               turn = r;
            }
         }
      }
      for (int k = 0; k < 3; ++k)
         out.push_back(v[(k + turn) % 3]);
   };
   for (size_t j = 0; j < nq; ++j)
      if (from[j] >= 0)
         put(size_t(from[j]), &q.verts[j * 3]);
   for (size_t i = 0; i < np; ++i)
      if (slot[i] < 0)
         put(i, nullptr);   // new this frame: after the rest
   p.verts.swap(out);
}

void match_previous(CachedObject &c)
{
   PartTimer partTimer(main_part(g_capParts.match));
   if (!c.prev.empty()) {
      // the same primitive as last frame: by texture and flags, in turn (as
      // object_prim_ids names them)
      std::map<std::tuple<std::string, uint32_t, int>, size_t> was;
      std::map<std::pair<std::string, uint32_t>, int> seen;
      for (size_t i = 0; i < c.prev.size(); ++i) {
         const CapturedPrim &q = c.prev[i];
         was[{q.texture, uint32_t(q.flags), seen[{q.texture, uint32_t(q.flags)}]++}] = i;
      }
      seen.clear();
      for (CapturedPrim &p : c.prims) {
         const int nth = seen[{p.texture, uint32_t(p.flags)}]++;
         auto f = was.find({p.texture, uint32_t(p.flags), nth});
         if (f != was.end())
            match_faces(p, c.prev[f->second]);
      }
   }
   if (!c.prevTaken)
      c.prev = c.prims;   // (to be matched to next time: as given)
   c.prevTaken = false;
}

std::vector<uint64_t> object_prim_ids(uint32_t obj, const std::vector<CapturedPrim> &prims)
{
   std::vector<uint64_t> ids(prims.size());
   std::unordered_map<uint32_t, uint32_t> seen;   // key -> how many so far
   std::vector<bool> used(4096, false);
   for (size_t i = 0; i < prims.size(); ++i) {
      uint32_t h = 2166136261u;
      for (unsigned char ch : prims[i].texture)
         h = (h ^ ch) * 16777619u;
      h = (h ^ uint32_t(prims[i].flags)) * 16777619u;
      const uint32_t nth = seen[h]++;
      uint32_t slot = (h + nth * 2654435761u) & 0xfffu;
      for (int tries = 0; used[slot] && tries < 4096; ++tries)
         slot = (slot + 1) & 0xfffu;
      used[slot] = true;
      ids[i] = 0x500000000ull + (uint64_t(obj) << 12) + slot;
   }
   return ids;
}

bool same_within(CachedObject &c, const std::vector<CapturedPrim> &cap)
{
   // (2 mm near, more far off: its vertices come back from the screen, and
   // the HD Mod's grass clumps 20 m off moved by more than 2 mm as the camera
   // turned -- each one captured anew, 9900 vertices, every frame)
   const RgFloat3D cam = to_rt(g_camera.pos);
   const float cdx = c.center[0] - cam.data[0], cdy = c.center[1] - cam.data[1], cdz = c.center[2] - cam.data[2];
   const float far = 0.0005f * std::sqrt(cdx * cdx + cdy * cdy + cdz * cdz);
   const float kTol = far < 0.005f ? 0.002f : far < 0.01f ? 0.005f : far < 0.02f ? 0.01f : 0.02f;
   const float kCell = std::max(0.01f, kTol);   // (two sizes: its index made again seldom)
   size_t a = 0, b = 0;
   for (const CapturedPrim &p : c.prims)
      if (!p.sprite)
         a += p.verts.size();
   for (const CapturedPrim &p : cap) {
      if (p.sprite)
         return false;
      b += p.verts.size();
   }
   if (a != b || a < 3)
      return false;
   if (!c.tol || c.tol->forHash != c.hash || c.tol->cell != kCell) {
      auto t = std::make_shared<TolIndex>();
      t->forHash = c.hash;
      t->cell = kCell;
      for (const CapturedPrim &p : c.prims) {
         if (p.sprite)
            continue;
         const uint64_t th = texture_hash(p.family.empty() ? p.texture : p.family);
         for (size_t i = 0; i + 2 < p.verts.size(); i += 3) {
            const uint32_t idx = uint32_t(t->tex.size());
            for (int m = 0; m < 3; ++m) {
               TolIndex::Corner k;
               memcpy(k.p, p.verts[i + m].position, sizeof(k.p));
               memcpy(k.uv, p.verts[i + m].texCoord, sizeof(k.uv));
               t->tris.push_back(k);
            }
            t->tex.push_back(th);
            float cen[3];
            for (int k = 0; k < 3; ++k)
               cen[k] = (p.verts[i].position[k] + p.verts[i + 1].position[k] + p.verts[i + 2].position[k]) / 3.0f;
            // in every cell its centre is within the tolerance of
            int64_t lo[3], hi[3];
            for (int k = 0; k < 3; ++k) {
               lo[k] = int64_t(std::floor((cen[k] - kTol) / kCell));
               hi[k] = int64_t(std::floor((cen[k] + kTol) / kCell));
            }
            for (int64_t x = lo[0]; x <= hi[0]; ++x)
               for (int64_t y = lo[1]; y <= hi[1]; ++y)
                  for (int64_t z = lo[2]; z <= hi[2]; ++z)
                     t->cells[tol_cell(x, y, z)].push_back(idx);
         }
      }
      c.tol = std::move(t);
   }
   const TolIndex &t = *c.tol;
   auto near = [kTol](const RgPrimitiveVertex &u, const TolIndex::Corner &v) {
      for (int k = 0; k < 3; ++k)
         if (std::fabs(u.position[k] - v.p[k]) > kTol)
            return false;
      return std::fabs(u.texCoord[0] - v.uv[0]) < 0.002f && std::fabs(u.texCoord[1] - v.uv[1]) < 0.002f;
   };
   for (const CapturedPrim &p : cap) {
      const uint64_t th = texture_hash(p.family.empty() ? p.texture : p.family);
      for (size_t i = 0; i + 2 < p.verts.size(); i += 3) {
         const RgPrimitiveVertex *v = &p.verts[i];
         int64_t q[3];
         for (int k = 0; k < 3; ++k)
            q[k] = int64_t(std::floor(((v[0].position[k] + v[1].position[k] + v[2].position[k]) / 3.0f) / kCell));
         auto f = t.cells.find(tol_cell(q[0], q[1], q[2]));
         if (f == t.cells.end())
            return false;
         bool found = false;
         for (uint32_t idx : f->second) {
            if (t.tex[idx] != th)
               continue;
            const TolIndex::Corner *w = &t.tris[size_t(idx) * 3];
            bool all = true;
            for (int m = 0; m < 3 && all; ++m)
               all = near(v[m], w[0]) || near(v[m], w[1]) || near(v[m], w[2]);
            if (all) {
               found = true;
               break;
            }
         }
         if (!found)
            return false;
      }
   }
   return true;
}

void ends_wait();   // (below: the models being made ready by other threads, done)

void upload_objects()
{
   ends_wait();
   g_cachedDrawn = 0;
   g_perfModels = g_perfPrims = 0;
   g_perfTris = 0;
   if (g_freeze) {
      // the test switch: the models exactly as they were when it was set
      for (const auto &e : g_objects) {
         const std::vector<uint64_t> ids = object_prim_ids(e.first, e.second.prims);
         for (size_t i = 0; i < e.second.prims.size(); ++i)
            upload_captured(ids[i], e.second.prims[i], e.second.passLight);
      }
      return;
   }
   bool toward_sky_light(const float c[3], float r);   // (below)
   // A budget for the models kept out of view: the nearest first, to about
   // 30000 triangles. Each is kept within a few metres to 40 m of the camera
   // (a straight line, through floors and walls); a walk round Black
   // Parade's mansion gathered 630 of them, 125000 triangles -- the scene
   // twice its size, every ray of the path tracer twice as slow (28 ms a
   // frame), until a saved game was loaded and they were let go.
   std::unordered_set<uint32_t> overBudget;
   {
      const RgFloat3D cam = to_rt(g_camera.pos);
      struct Cand { float score; uint32_t obj; size_t tris; };
      std::vector<Cand> cands;
      cands.reserve(g_objects.size());
      for (const auto &e : g_objects) {
         const CachedObject &c = e.second;
         if (c.frame == g_frameNumber)
            continue;
         const float dx = c.center[0] - cam.data[0], dy = c.center[1] - cam.data[1],
                     dz = c.center[2] - cam.data[2];
         float d = std::sqrt(dx * dx + dy * dy + dz * dz);
         bool lit = c.passLight;
         size_t tris = 0;
         for (const CapturedPrim &p : c.prims) {
            lit = lit || (p.emissive > 0.0f && !p.sprite);
            tris += p.verts.size() / 3;
         }
         // (only those within their own reach, as below)
         const float ext = std::max({c.bmax[0] - c.bmin[0], c.bmax[1] - c.bmin[1], c.bmax[2] - c.bmin[2], 0.0f});
         float keepBase = lit ? 40.0f : std::clamp(4.0f + 8.0f * ext, 4.0f, 25.0f);
         // (a big one -- a tree, a cart -- toward the moon from round the
         // camera: its shadow on the ground near you, to 40 m)
         if (keepBase < 40.0f && ext >= 2.0f) {
            const float rel[3] = {dx, dy, dz};
            if (toward_sky_light(rel, 0.5f * ext))
               keepBase = 40.0f;
         }
         const float keepAt = keepBase + (c.keptOut ? std::min(8.0f, 0.5f * keepBase) : 0.0f);
         if (d > std::min(keepAt, kKeepDistance))
            continue;
         // a lamp a little ahead of the rest (its light, its reflection);
         // one kept last frame a little too (no coming and going at the edge)
         if (lit)
            d *= 0.6f;
         if (c.keptOut)
            d *= 0.85f;
         // and a big one ahead of small ones: a tree's, a statue's, a cart's
         // shadow falls across what is seen, a bottle's or a cobweb's
         // hardly (Reflections in Red's outdoors: its many mushroom clumps
         // and stumps took the budget, and a tree 17 m off went from the
         // scene as you looked down, its shadow on the grass with it)
         d /= std::clamp(ext * 0.5f, 0.5f, 3.0f);
         cands.push_back({d, e.first, tris});
      }
      // (a kept model unchanged costs the graphics card nothing a frame now --
      // its BLAS kept as it was, RTGL1 0030 -- only its share of the scene)
      constexpr size_t kOutOfViewTris = 40000, kOutOfViewModels = 300;
      size_t total = 0;
      for (const Cand &k : cands)
         total += k.tris;
      if (total > kOutOfViewTris || cands.size() > kOutOfViewModels) {
         std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) { return a.score < b.score; });
         size_t sum = 0, n = 0;
         for (const Cand &k : cands) {
            sum += k.tris;
            if (sum > kOutOfViewTris || ++n > kOutOfViewModels)
               overBudget.insert(k.obj);
         }
      }
   }
   for (auto it = g_objects.begin(); it != g_objects.end();) {
      const uint32_t obj = it->first;
      CachedObject &c = it->second;
      bool draw = c.frame == g_frameNumber;
      bool unseen = false;
      if (!draw) {
         float pose[6];
         const RgFloat3D cam = to_rt(g_camera.pos);
         const float dx = c.center[0] - cam.data[0], dy = c.center[1] - cam.data[1],
                     dz = c.center[2] - cam.data[2];
         // How far out of view a model is still given, for its shadow: by its
         // size (a lamp post's reaches far, a bottle's does not), with some
         // slack once given so models do not come and go at the edge -- each
         // one coming or going made the path tracer rebuild a piece of the
         // scene, and a long walk round the city gave it more and more.
         const float ext = std::max({c.bmax[0] - c.bmin[0], c.bmax[1] - c.bmin[1], c.bmax[2] - c.bmin[2], 0.0f});
         // (a bottle or a cabbage out of view shadows nothing seen from more
         // than a few metres: Black Parade's markets kept ~400 such models,
         // 8000 primitives a frame, costing milliseconds of uploading)
         // (4 m + 8 m per metre of size, at most 25 m: some 280 models were
         // kept out of view in a fan mission's streets, 5000 primitives
         // uploaded every frame for shadows mostly nobody saw)
         // (a lamp, a torch -- a model with a light in it or a part that
         // glows -- much further: seen in a polished floor or a window, it went
         // as you looked down, its reflection with it)
         bool lit = c.passLight;
         for (const CapturedPrim &p : c.prims)
            lit = lit || (p.emissive > 0.0f && !p.sprite);
         float keepBase = lit ? 40.0f : std::clamp(4.0f + 8.0f * ext, 4.0f, 25.0f);
         // (a big one -- a tree, a cart -- toward the moon from round the
         // camera: its shadow on the ground near you, to 40 m)
         if (keepBase < 40.0f && ext >= 2.0f) {
            const float rel[3] = {dx, dy, dz};
            if (toward_sky_light(rel, 0.5f * ext))
               keepBase = 40.0f;
         }
         const float keepAt = keepBase + (c.keptOut ? std::min(8.0f, 0.5f * keepBase) : 0.0f);
         if (overBudget.count(obj) ||
             dx * dx + dy * dy + dz * dz > std::min(keepAt, kKeepDistance) * std::min(keepAt, kKeepDistance)) {
            if (c.givenFrame + 1 == g_frameNumber && dx * dx + dy * dy + dz * dz < 20.0f * 20.0f)
               log_model_change(obj, "leaves the scene: not drawn by the game for %u frames, %.1f m away (kept to %.1f m%s)",
                                g_frameNumber - c.frame, std::sqrt(dx * dx + dy * dy + dz * dz),
                                std::min(keepAt, kKeepDistance),
                                overBudget.count(obj) ? "; over the budget for models out of view" : "");
            c.keptOut = false;
            ++it;   // remembered, but too far away to shadow anything seen
            continue;
         }
         c.keptOut = true;
         // a texture of its gone (freed by the game: a mission or a saved
         // game loaded since): it would be kept, untextured and grey, forever
         bool stale = false;
         for (const CapturedPrim &p : c.prims)
            if (p.tex && (p.tex->serial != p.texSerial || p.tex->rgba.empty())) {
               stale = true;
               break;
            }
         // (one that moved, drawn in the last two frames: as it was then --
         // out of view, a moving one is drawn every third frame only)
         const bool keep = !stale && c.posed && RenderRTGameObjectPose(obj, pose) &&
                           (g_frameNumber - c.frame < 3 ||
                            (std::fabs(pose[0] - c.pose[0]) < 0.01f &&
                             std::fabs(pose[1] - c.pose[1]) < 0.01f &&
                             std::fabs(pose[2] - c.pose[2]) < 0.01f &&
                             pose[3] == c.pose[3] && pose[4] == c.pose[4] && pose[5] == c.pose[5]));
         if (!keep) {
            if (c.givenFrame + 1 == g_frameNumber && dx * dx + dy * dy + dz * dz < 20.0f * 20.0f)
               log_model_change(obj, "leaves the scene: not drawn by the game this frame and %s, %.1f m away",
                                c.posed ? "moved since it was last drawn" : "no position known",
                                std::sqrt(dx * dx + dy * dy + dz * dz));
            note_dropped(obj, c.posed ? "moved since it was last drawn" : "no position known");
            it = g_objects.erase(it);
            continue;
         }
         draw = true;
         ++g_cachedDrawn;
         unseen = ext >= kUnseenExt;
      }
      const bool givenLast = c.givenFrame + 1 == g_frameNumber;
      c.givenFrame = g_frameNumber;
      c.passLight = false;
      bool flameInside = false;
      float flameAt[3] = {};
      float flameReach = 0.12f;
      if (g_cfg.fixturesPass) {
         const float ext = std::max({c.bmax[0] - c.bmin[0], c.bmax[1] - c.bmin[1], c.bmax[2] - c.bmin[2]});
         // A big lamp with its own light inside it -- a chandelier, 2 m from
         // its chain to its bowl -- lets it out too: its stem through the
         // light and its bowl under it shadowed nearly all of it, a ring of
         // light round the ceiling and the floor under it dark.
         const auto own = g_ownedLights.find(obj);
         const std::vector<uint32_t> *owned =
            own != g_ownedLights.end() && ext < 4.0f ? &own->second : nullptr;
         if (ext < 1.0f || owned)
            for (size_t li = 0; li < g_lightPositions.size(); ++li) {
               if (ext >= 1.0f &&
                   (li >= g_lightPositionIds.size() ||
                    std::find(owned->begin(), owned->end(), g_lightPositionIds[li]) == owned->end()))
                  continue;
               const RgFloat3D &l = g_lightPositions[li];
               bool in = true;
               for (int k = 0; k < 3 && in; ++k)
                  in = l.data[k] > c.bmin[k] - 0.15f && l.data[k] < c.bmax[k] + 0.15f;
               if (in) {
                  c.passLight = true;
                  // a flame's (a torch's): only what is next to the flame
                  // lets it out; the torch's body shadows the wall below
                  // as a real one does
                  if (li < g_lightPositionIds.size() && g_flameLights.count(g_lightPositionIds[li])) {
                     flameInside = true;
                     for (int k = 0; k < 3; ++k)
                        flameAt[k] = l.data[k];
                  }
                  break;
               }
            }
         // A lamp too big for that (a street lamp, its post and all) whose
         // glass glows by the light in its lantern: the lamp's head -- what
         // is within 80 cm of the light -- lets it out, the post still casts
         // its shadow. Black Parade's lamps: the light sat in the roof of the
         // lantern, above the metre-wide hood it hangs from and the plate
         // under its glass; they shadowed the street below, and only the
         // walls round it were lit, through the panes. (45 cm let the plate
         // through, not the hood's brim.)
         if (!c.passLight) {
            const auto lamp = g_lampLightAt.find(obj);
            if (lamp != g_lampLightAt.end()) {
               bool in = true;
               for (int k = 0; k < 3 && in; ++k)
                  in = lamp->second[k] > c.bmin[k] - 0.15f && lamp->second[k] < c.bmax[k] + 0.15f;
               if (in) {
                  c.passLight = true;
                  flameInside = true;
                  flameReach = 0.8f;
                  for (int k = 0; k < 3; ++k)
                     flameAt[k] = lamp->second[k];
               }
            }
         }
      }
      if (flameInside != c.flameInside || flameReach != c.flameReach ||
          (flameInside && (std::fabs(flameAt[0] - c.flameAt[0]) > 0.02f ||
                           std::fabs(flameAt[1] - c.flameAt[1]) > 0.02f ||
                           std::fabs(flameAt[2] - c.flameAt[2]) > 0.02f)))
         c.splitValid = false;
      c.flameInside = flameInside;
      c.flameReach = flameReach;
      for (int k = 0; k < 3; ++k)
         c.flameAt[k] = flameAt[k];
      size_t tris = 0;
      for (const CapturedPrim &p : c.prims)
         if (!(p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY))
            tris += p.verts.size() / 3;
      // (off: a model's faces turning between seen and shadow-only made most
      // of these; the pop-in they were for is found)
      if (false && givenLast && c.givenTris > 0 && tris * 10 < c.givenTris * 7) {
         const RgFloat3D cam = to_rt(g_camera.pos);
         const float dx = c.center[0] - cam.data[0], dy = c.center[1] - cam.data[1], dz = c.center[2] - cam.data[2];
         if (dx * dx + dy * dy + dz * dz < 20.0f * 20.0f)
            log_model_change(obj, "shrinks from %zu to %zu seen triangles (%s, drawn %s)", c.givenTris, tris,
                             c.whole ? "whole" : "in pieces", c.frame == g_frameNumber ? "this frame" : "earlier, kept");
      }
      c.givenTris = tris;
      ++g_perfModels;
      g_perfPrims += uint32_t(c.prims.size());
      for (const CapturedPrim &p : c.prims)
         g_perfTris += p.verts.size() / 3;
      const bool wasFresh = c.fresh;
      g_uploadUnseen = unseen;
      if (c.fresh) {
         g_capParts.fresh += 1;
         const auto tf = std::chrono::steady_clock::now();
         // (a model drawn in pieces: its faces made steady once it is all in)
         if (g_cfg.steadyFaces && !c.steadied)
            steady_faces(c);
         if (g_cfg.steadyFaces && !c.matched)
            match_previous(c);
         {
            ObjCost &k = g_objCost[obj];
            k.secs += std::chrono::duration<double>(std::chrono::steady_clock::now() - tf).count();
            ++k.fresh;
         }
         c.fresh = c.steadied = c.matched = false;
         c.splitValid = false;
      }
      // (testing: DARK_TEST_WATCH=id -- that model as it is given, frame by
      // frame: captured this frame or kept, where, where the game has it, its
      // primitives, and its faces that jumped from last frame's -- the motion
      // the path tracer is told of)
      static const uint32_t s_watch = getenv("DARK_TEST_WATCH") ? uint32_t(atoi(getenv("DARK_TEST_WATCH"))) : 0u;
      if (s_watch != 0 && obj == s_watch) {
         static std::vector<CapturedPrim> s_last;
         float pose[6] = {};
         RenderRTGameObjectPose(obj, pose);
         std::string prims;
         size_t jumped = 0, faces = 0;
         for (size_t i = 0; i < c.prims.size(); ++i) {
            const CapturedPrim &p = c.prims[i];
            char b[48];
            snprintf(b, sizeof(b), " %zu%s", p.verts.size() / 3, (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) ? "s" : "");
            prims += b;
            const size_t jumpedBefore = jumped;
            if (i < s_last.size() && s_last[i].verts.size() == p.verts.size())
               for (size_t t = 0; t + 2 < p.verts.size(); t += 3) {
                  float d = 0;
                  for (int k = 0; k < 3; ++k) {
                     float m = 0;
                     for (int q = 0; q < 3; ++q)
                        m += p.verts[t + q].position[k] - s_last[i].verts[t + q].position[k];
                     d += (m / 3) * (m / 3);
                  }
                  ++faces;
                  jumped += d > 0.08f * 0.08f;
                  // (the first few: where it is, and where that place's face was)
                  static int s_shown = 0;
                  if (d > 0.08f * 0.08f && s_shown < 60) {
                     ++s_shown;
                     const RgPrimitiveVertex *v = &p.verts[t], *w = &s_last[i].verts[t];
                     fprintf(stderr, "RT watch: prim %zu face %zu (%.3f %.3f %.3f | %.3f %.3f) was (%.3f %.3f %.3f | %.3f %.3f)\n",
                             i, t / 3, v[0].position[0], v[0].position[1], v[0].position[2], v[0].texCoord[0],
                             v[0].texCoord[1], w[0].position[0], w[0].position[1], w[0].position[2], w[0].texCoord[0],
                             w[0].texCoord[1]);
                  }
               }
            if (jumped != jumpedBefore) {
               char jb[32];
               snprintf(jb, sizeof(jb), "(%zu jumped)", jumped - jumpedBefore);
               prims += jb;
            }
         }
         fprintf(stderr, "RT watch %u: frame %u, %s, centre (%.3f %.3f %.3f), game (%.2f %.2f %.2f %d), "
                 "prims%s, %zu of %zu faces jumped 8 cm+\n", obj, g_frameNumber, wasFresh ? "captured" : "kept",
                 c.center[0], c.center[1], c.center[2], pose[0], pose[1], pose[2], int(pose[5]), prims.c_str(), jumped, faces);
         s_last = c.prims;
      }
      g_uploadHighlight = (highlit_obj != 0 && uint32_t(highlit_obj) == obj)
                             ? std::clamp(objlight_highlight_level, 0.0f, 1.0f) * 0.7f
                             : 0.0f;
      // A lamp's glowing parts follow its light: switched off (a light
      // switch, a doused torch), they go dark with it; dimmed or flickering,
      // they dim and flicker with it. Its bulb shone on, and the corridor
      // looked lit while the game (and the light gem) had it dark. The
      // lamp's own light (the object's Light / AnimLight) decides; a lamp
      // whose light is a separate marker beside it, by that: an off light
      // in or just round the model and none on. Only its own lights, so a
      // switch for the electric lamps leaves the torches next to them be.
      float glowScale = 1.0f;
      bool glowing = false;
      for (const CapturedPrim &p : c.prims)
         glowing = glowing || (p.emissive > 0.0f && !p.sprite);
      bool decided = false;
      if (glowing) {
         auto own = g_ownedLights.find(obj);
         if (own != g_ownedLights.end()) {
            float now = 0.0f, most = 0.0f;
            for (uint32_t lid : own->second) {
               auto st = g_lightState.find(lid);
               if (st != g_lightState.end() && st->second.frame == g_frameNumber) {
                  now += st->second.now;
                  most += st->second.most;
               }
            }
            if (most > 0.5f) {
               glowScale = std::clamp(now / most, 0.0f, 1.0f);
               decided = true;
            }
         }
      }
      {
         if (glowing && !decided && !g_lastDim.empty()) {
            auto near = [&c](const float *q) {
               for (int k = 0; k < 3; ++k)
                  if (q[k] < c.bmin[k] - 0.3f || q[k] > c.bmax[k] + 0.3f)
                     return false;
               return true;
            };
            bool off = false;
            for (const PendingLight &d : g_lastDim) {
               const RgFloat3D q = to_rt(d.pos);
               if (near(q.data)) {
                  off = true;
                  break;
               }
            }
            bool on = false;
            if (off)
               for (const RgFloat3D &l : g_lightPositions)
                  if (near(l.data)) {
                     on = true;
                     break;
                  }
            if (off && !on)
               glowScale = 0.0f;
         }
      }
      // A lamp that carries its own light (the object's Light / AnimLight,
      // not a flame), its shade or glass glowing as bright as the light is
      // now: the game draws it lit by its own light, the path tracer lit it
      // only from inside, and a lamp switched on looked hardly any different.
      // The parts of it next to its light (within 40 cm), not of metal,
      // wood or stone (the bracket, the fittings).
      std::vector<float> lampGlow;
      if (g_cfg.glow > 0.0f) {
         auto own = g_ownedLights.find(obj);
         if (own != g_ownedLights.end()) {
            float at[3] = {0, 0, 0};
            float level = 0.0f;
            bool found = false;
            for (uint32_t lid : own->second) {
               auto k = g_lightOwnerKind.find(lid);
               auto st = g_lightState.find(lid);
               if (k == g_lightOwnerKind.end() || k->second != 1 || st == g_lightState.end() ||
                   st->second.frame != g_frameNumber || st->second.most <= 0.5f)
                  continue;
               const RgFloat3D q = to_rt(st->second.pos);
               memcpy(at, q.data, sizeof(at));
               level = std::max(level, std::clamp(st->second.now / st->second.most, 0.0f, 1.0f));
               found = true;
            }
            if (found && level > 0.0f) {
               lampGlow.assign(c.prims.size(), 0.0f);
               for (size_t i = 0; i < c.prims.size(); ++i) {
                  const CapturedPrim &p = c.prims[i];
                  if (p.sprite || p.verts.empty() || (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY))
                     continue;
                  if (p.tex && p.tex->cls) {
                     const std::string &n = p.tex->cls->name;
                     if (n == "metal" || n == "blade" || n == "rust" || n == "wood" || n == "stone" ||
                         n == "rock" || n == "brick" || n == "marble" || n == "tile" || n == "skin")
                        continue;
                  }
                  float m[3] = {0, 0, 0};
                  for (const RgPrimitiveVertex &v : p.verts)
                     for (int k = 0; k < 3; ++k)
                        m[k] += v.position[k];
                  for (float &x : m)
                     x /= float(p.verts.size());
                  const float dx = m[0] - at[0], dy = m[1] - at[1], dz = m[2] - at[2];
                  if (dx * dx + dy * dy + dz * dz < 0.4f * 0.4f)
                     lampGlow[i] = g_cfg.glow * level;
               }
            }
         }
      }
      // an effect's model glowing (a crystal, a talisman, the Eye, a fire
      // elemental: fx_lights), with its light's pulse
      bool fxGlowing = false;
      if (auto fg = g_fxGlow.find(obj); fg != g_fxGlow.end() && fg->second > 0.0f) {
         fxGlowing = true;
         lampGlow.resize(c.prims.size(), 0.0f);
         for (size_t i = 0; i < c.prims.size(); ++i) {
            const CapturedPrim &p = c.prims[i];
            if (!p.sprite && !p.verts.empty() && !(p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY))
               lampGlow[i] = std::max(lampGlow[i], fg->second);
         }
      }
      if (c.passLight && c.flameInside && g_cfg.torchShadows) {
         const bool splitKept = c.splitValid && !wasFresh && c.splitGiven && c.unseenGiven == unseen;
         if (!c.splitValid) {
            // the faces within 12 cm of the flame (the cup it burns in) let
            // its light out; the rest cast shadows
            std::vector<CapturedPrim> nearPrims, farPrims;
            for (const CapturedPrim &p : c.prims) {
               CapturedPrim n = p, f = p;
               n.verts.clear();
               f.verts.clear();
               for (size_t t = 0; t + 2 < p.verts.size(); t += 3) {
                  bool close = false;
                  for (int k = 0; k < 3 && !close; ++k) {
                     const float *v = p.verts[t + k].position;
                     const float dx = v[0] - c.flameAt[0], dy = v[1] - c.flameAt[1], dz = v[2] - c.flameAt[2];
                     close = dx * dx + dy * dy + dz * dz < c.flameReach * c.flameReach;
                  }
                  CapturedPrim &to = (close || p.sprite) ? n : f;
                  to.verts.insert(to.verts.end(), p.verts.begin() + t, p.verts.begin() + t + 3);
               }
               if (!n.verts.empty())
                  nearPrims.push_back(std::move(n));
               if (!f.verts.empty() && !(f.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY))
                  farPrims.push_back(std::move(f));
            }
            c.splitNear = nearPrims.size();
            c.split = std::move(nearPrims);
            for (CapturedPrim &p : farPrims)
               c.split.push_back(std::move(p));
            c.splitValid = true;
         }
         g_uploadViewer = obj != 0 && (obj == g_viewerObj || obj == g_viewerItem) && g_cfg.playerBody == 1;
         const std::vector<uint64_t> ids = object_prim_ids(obj, c.split);
         c.glowGiven = glowScale;
         c.highlightGiven = g_uploadHighlight;
         for (size_t i = 0; i < c.split.size(); ++i)
            upload_captured(ids[i], c.split[i], i < c.splitNear, splitKept, glowScale);
         c.splitGiven = true;
      } else {
         // (named again only when its primitives change: a vector and a map
         // made for each of hundreds of models every frame)
         if (wasFresh || c.ids.size() != c.prims.size())
            c.ids = object_prim_ids(obj, c.prims);
         const std::vector<uint64_t> &ids = c.ids;
         // (as given last time it was given, unless captured anew since)
         c.glowGiven = glowScale;
         c.highlightGiven = g_uploadHighlight;
         const bool same = !wasFresh && !c.splitGiven && c.passGiven == c.passLight && c.unseenGiven == unseen &&
                           !fxGlowing;
         g_uploadViewer = obj != 0 && (obj == g_viewerObj || obj == g_viewerItem) && g_cfg.playerBody == 1;
         for (size_t i = 0; i < c.prims.size(); ++i)
            upload_captured(ids[i], c.prims[i], c.passLight, same, glowScale,
                            i < lampGlow.size() ? lampGlow[i] : 0.0f);
         if (g_uploadViewer && obj == g_viewerObj && g_cfg.playerLegs) {
            // His legs and feet, seen as he looks down (a shadow with no one
            // standing in it looked wrong): his body below the waist given
            // again, seen by the camera only (as his arm is: the whole of him,
            // unseen, still casts his shadow and is him in mirrors). Cut
            // through at the waist -- 80 cm over his soles, at least 60 cm
            // under his eyes (crouched, his chest is lower) -- and closed
            // there, each leg's cut capped flat (open, the camera looked down
            // into them). Not his hands, hanging at his sides (cut off at the
            // wrist they floated beside him). Set back 20 cm, the cap mostly
            // behind the eyes' straight-down.
            const RgFloat3D cam = to_rt(g_camera.pos);
            const float cut = std::min(c.bmin[2] + 0.80f, cam.data[2] - 0.60f);
            // (his left, level; his facing, level, from it: the view's
            // forward is straight down as he looks down)
            float lx = g_camera.left[0], ly = g_camera.left[1];
            const float ll = std::sqrt(lx * lx + ly * ly);
            const bool level = ll > 1e-4f;
            if (level)
               lx /= ll, ly /= ll;
            const float fx = ly, fy = -lx;   // forward: left turned a quarter clockwise
            const float back = 0.20f;
            const RgNormalPacked32 upNormal = rt.rgUtilPackNormal ? rt.rgUtilPackNormal(0, 0, 1) : 0;
            g_uploadViewer = false;
            for (size_t i = 0; i < c.prims.size() && level; ++i) {
               const CapturedPrim &p = c.prims[i];
               if (p.sprite)
                  continue;
               CapturedPrim lo = p;
               lo.verts.clear();
               // where the cut crosses a face: a segment of the cap's edge
               std::vector<std::pair<RgPrimitiveVertex, RgPrimitiveVertex>> edge;
               auto cross = [&](const RgPrimitiveVertex &in, const RgPrimitiveVertex &out) {
                  const float s = (cut - in.position[2]) / (out.position[2] - in.position[2]);
                  RgPrimitiveVertex r = in;
                  for (int k = 0; k < 3; ++k)
                     r.position[k] = in.position[k] + (out.position[k] - in.position[k]) * s;
                  r.position[2] = cut;
                  for (int k = 0; k < 2; ++k)
                     r.texCoord[k] = in.texCoord[k] + (out.texCoord[k] - in.texCoord[k]) * s;
                  return r;
               };
               for (size_t v = 0; v + 2 < p.verts.size(); v += 3) {
                  const RgPrimitiveVertex *tri = &p.verts[v];
                  float m[3] = {0, 0, 0};
                  for (int j = 0; j < 3; ++j)
                     for (int k = 0; k < 3; ++k)
                        m[k] += tri[j].position[k] / 3.0f;
                  // (a hand: out to his side, over his knees)
                  const float side = (m[0] - c.center[0]) * lx + (m[1] - c.center[1]) * ly;
                  if (std::fabs(side) > 0.22f && m[2] > c.bmin[2] + 0.45f)
                     continue;
                  int below = 0;
                  for (int j = 0; j < 3; ++j)
                     below += tri[j].position[2] < cut;
                  if (below == 3) {
                     lo.verts.insert(lo.verts.end(), tri, tri + 3);
                     continue;
                  }
                  if (below == 0)
                     continue;
                  // the part below the cut, in the triangle's own order
                  RgPrimitiveVertex poly[4];
                  int n = 0;
                  RgPrimitiveVertex hit[2];
                  int hits = 0;
                  for (int j = 0; j < 3; ++j) {
                     const RgPrimitiveVertex &a = tri[j], &b = tri[(j + 1) % 3];
                     const bool ain = a.position[2] < cut, bin = b.position[2] < cut;
                     if (ain)
                        poly[n++] = a;
                     if (ain != bin) {
                        const RgPrimitiveVertex x = ain ? cross(a, b) : cross(b, a);
                        poly[n++] = x;
                        if (hits < 2)
                           hit[hits++] = x;
                     }
                  }
                  for (int j = 1; j + 1 < n; ++j) {
                     lo.verts.push_back(poly[0]);
                     lo.verts.push_back(poly[j]);
                     lo.verts.push_back(poly[j + 1]);
                  }
                  if (hits == 2)
                     edge.push_back({hit[0], hit[1]});
               }
               // the caps: the cut's edges joined where they meet (each leg's
               // ring its own), each closed by a fan from its middle, facing up
               if (!edge.empty()) {
                  std::vector<int> parent(edge.size());
                  for (size_t e = 0; e < edge.size(); ++e)
                     parent[e] = int(e);
                  std::function<int(int)> root = [&](int e) { return parent[e] == e ? e : parent[e] = root(parent[e]); };
                  std::unordered_map<uint64_t, int> at;
                  auto key = [](const RgPrimitiveVertex &q) {
                     return (uint64_t(uint32_t(int32_t(std::lround(q.position[0] * 500.0f)))) << 32) ^
                            uint64_t(uint32_t(int32_t(std::lround(q.position[1] * 500.0f))));
                  };
                  for (size_t e = 0; e < edge.size(); ++e)
                     for (const RgPrimitiveVertex *q : {&edge[e].first, &edge[e].second}) {
                        auto f = at.find(key(*q));
                        if (f == at.end())
                           at[key(*q)] = int(e);
                        else
                           parent[root(int(e))] = root(f->second);
                     }
                  std::unordered_map<int, std::array<double, 4>> mid;   // x, y, count
                  for (size_t e = 0; e < edge.size(); ++e) {
                     std::array<double, 4> &s = mid[root(int(e))];
                     s[0] += edge[e].first.position[0] + edge[e].second.position[0];
                     s[1] += edge[e].first.position[1] + edge[e].second.position[1];
                     s[2] += 2.0;
                  }
                  for (size_t e = 0; e < edge.size(); ++e) {
                     const std::array<double, 4> &s = mid[root(int(e))];
                     RgPrimitiveVertex m = edge[e].first, q0 = edge[e].first, q1 = edge[e].second;
                     m.position[0] = float(s[0] / s[2]);
                     m.position[1] = float(s[1] / s[2]);
                     m.position[2] = cut;
                     for (int k = 0; k < 2; ++k)
                        m.texCoord[k] = 0.5f * (q0.texCoord[k] + q1.texCoord[k]);
                     // (facing up: counter-clockwise seen from above)
                     const float cz = (q0.position[0] - m.position[0]) * (q1.position[1] - m.position[1]) -
                                      (q0.position[1] - m.position[1]) * (q1.position[0] - m.position[0]);
                     if (cz < 0)
                        std::swap(q0, q1);
                     m.normalPacked = q0.normalPacked = q1.normalPacked = upNormal;
                     lo.verts.push_back(m);
                     lo.verts.push_back(q0);
                     lo.verts.push_back(q1);
                  }
               }
               if (lo.verts.empty())
                  continue;
               for (RgPrimitiveVertex &q : lo.verts) {
                  q.position[0] -= fx * back;
                  q.position[1] -= fy * back;
               }
               lo.flags &= ~RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_SHADOW_ONLY);
               lo.firstPerson = true;
               upload_captured(ids[i] ^ 0x4000000000000000ull, lo, false, false, glowScale);
            }
            g_uploadViewer = true;
         }
         c.passGiven = c.passLight;
         c.splitGiven = false;
      }
      g_uploadHighlight = 0.0f;
      g_uploadViewer = false;
      g_uploadUnseen = false;
      c.unseenGiven = unseen;
      ++it;
   }
   g_uploadUnseen = false;
}

void log_model_change(uint32_t obj, const char *what, ...)
{
   if (!rt_log_detail() || g_modelLogLines >= kModelLogMax)
      return;
   if (++g_modelLogLines == kModelLogMax) {
      fprintf(stderr, "RT: (no more model changes logged)\n");
      return;
   }
   char name[128];
   RenderRTGameObjectName(obj, name, sizeof(name));
   char text[256];
   va_list args;
   va_start(args, what);
   vsnprintf(text, sizeof(text), what, args);
   va_end(args);
   fprintf(stderr, "RT: model %u \"%s\" %s (frame %u)\n", obj, name, text, g_frameNumber);
}

// ---- world representation -------------------------------------------------

// The world in pieces: one per texture in each 24 m block of the mission, so
// rooms far from the camera can be left out (Raze RT 0077: the biggest saving
// on big maps -- every mission's every polygon was traced, every frame).
struct WorldGroup {
   int textureId;
   int flags;
   std::vector<RgPrimitiveVertex> verts;
   std::vector<uint32_t> indices;
   std::vector<int> cells;           // the cells its polygons are in
   // each polygon's middle, the way it faces (toward its room) and its area
   // (metres): a lit window's light is put in front of it
   struct Poly { float c[3], n[3], area; };
   std::vector<Poly> polys;
   float bmin[3] = {1e30f, 1e30f, 1e30f}, bmax[3] = {-1e30f, -1e30f, -1e30f};   // meters
   bool shown = false;               // given to the path tracer last frame
   uint32_t wantedFrame = 0;         // the last frame it was wanted (near, in reach or in view)
   bool given = false;               // given to it since the world was made (unchanged since)
   uint64_t givenSig = 0;            // all else it was last given with (world_prim_sig)
   int lmPage = -1;                  // the game's light: its lightmaps' page of the atlas
   int underWater = 0;               // under water: 0 not, else (its depth in 0.25 m steps) + 1
   bool underside = false;           // a water surface's face seen from under it (facing down)
   std::vector<float> baseUv;        // the stand-in water's own texture coordinates (stand_in_water)
   std::vector<RgFloat2D> lmuv;      // and where on it, a u,v for each vertex
};
constexpr float kWorldChunk = 24.0f;      // meters
constexpr float kWorldReach = 60.0f;      // meters walked from the camera (as Raze RT)
constexpr float kWorldNear = 20.0f;       // meters in a straight line: always (shadows, reflections)
constexpr float kWorldView = 300.0f;      // meters in a straight line, in the view's cone: a vista outdoors
// the sky's light (the mission's sun, the moon) as last given: toward it, in
// the map's axes (upload_moon), for what may shade the ground round the camera
float g_skyLightTo[3] = {0, 0, 1};
bool g_skyLightToSet = false;
// what lies toward the sky's light from round the camera (within kSunShadowWide
// of the line from the camera toward it, out to kSunShadowReach): it shadows
// the ground and walls round the camera -- kept in the scene though out of view
constexpr float kSunShadowWide = 25.0f, kSunShadowReach = 150.0f;   // meters
bool toward_sky_light(const float c[3], float r)
{
   if (!g_skyLightToSet || !sky_light_on())
      return false;
   const float *s = g_skyLightTo;
   const float t = c[0] * s[0] + c[1] * s[1] + c[2] * s[2];
   if (t < -r || t > kSunShadowReach + r)
      return false;
   const float len2 = c[0] * c[0] + c[1] * c[1] + c[2] * c[2];
   const float lateral = std::sqrt(std::max(len2 - t * t, 0.0f));
   return lateral <= kSunShadowWide + r;
}
int g_worldCell = -1;
float g_nextFacing[3] = {0, 0, 1};
bool g_nextFacingSet = false;
uint32_t g_worldShownGroups = 0;
uint32_t g_worldRepeated = 0;   // of them, given again as they were (rgThiefRepeatPrimitives)
uint32_t g_worldSerial = 0;
bool g_worldValid = false;
std::vector<WorldGroup> g_world;
std::unordered_map<uint64_t, size_t> g_worldIndex;

// The game's own light: its lightmaps (portal.c), packed into pages for the
// path tracer, where the ambient glow follows them -- dimmer and cooler where
// the game (and the light gem) has it dark, so a shadow the light gem calls
// black looks it, while the path tracer's own light still lights the scene.
// (RTGL1 with patches/rtgl1-lib/0025 only: rgThiefGameLight.)
struct LmPage {
   std::vector<uint8_t> rgba;
   bool dirty = false, provided = false;
   double uploaded = 0;
   char name[32] = {};
};
std::vector<LmPage> g_lmPages;
uint32_t g_lmGeneration = 0;       // (the pages' names: a new world's are new)
int g_nextLmPage = -1;
std::vector<RgFloat2D> g_nextLmUv;
bool game_light_supported()
{
   // (in the library's own handle: it is opened RTLD_LOCAL, so not found in
   // the process's global symbols)
   static int s = -1;
   if (s < 0 && g_lib)
      s = dlsym(g_lib, "rgThiefGameLight") ? 1 : 0;
   return s == 1;
}
const char *game_light_status()
{
   if (!game_light_supported())
      return " (needs the updated path tracer)";
   if (g_lmPages.empty())
      return " (the mission's light not read yet)";
   return "";
}
double lm_now()
{
   return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
// pages changed (a light put out, a switch): given again, at most 4 times a second each
void upload_lightmaps()
{
   const double now = lm_now();
   for (LmPage &pg : g_lmPages) {
      if (!pg.dirty || pg.rgba.empty() || (pg.provided && now - pg.uploaded < 0.25))
         continue;
      if (pg.provided)
         rt.rgMarkOriginalTextureAsDeleted(pg.name);
      auto details = RgOriginalTextureDetailsEXT{
         .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_DETAILS_EXT,
         .pNext = nullptr, .flags = 0, .format = RG_FORMAT_R8G8B8A8_UNORM,
      };
      auto info = RgOriginalTextureInfo{
         .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_INFO,
         .pNext = &details,
         .pTextureName = pg.name,
         .pPixels = pg.rgba.data(),
         .size = {uint32_t(RENDER_RT_LIGHTMAP_PAGE), uint32_t(RENDER_RT_LIGHTMAP_PAGE)},
         .filter = RG_SAMPLER_FILTER_LINEAR,
         .addressModeU = RG_SAMPLER_ADDRESS_MODE_CLAMP,
         .addressModeV = RG_SAMPLER_ADDRESS_MODE_CLAMP,
      };
      const bool first = !pg.provided && pg.uploaded == 0;
      pg.provided = rt.rgProvideOriginalTexture(&info) == RG_RESULT_SUCCESS;
      if (first)
         fprintf(stderr, "RT: the game's light: page %s %s\n", pg.name, pg.provided ? "given" : "NOT given");
      pg.dirty = false;
      pg.uploaded = now;
   }
}
std::unordered_map<int, RtTexture *> g_worldTextures;

bool g_worldFresh = false;   // a new world: its textures to preload

// The test mirror (its setting): the world textures inspected while it is
// on, drawn as perfect mirrors -- to see Garrett's body double whole
std::set<int> g_mirrorTextures;

void mirror_world_regive(int textureId)
{
   for (WorldGroup &g : g_world)
      if (textureId < 0 || g.textureId == textureId)
         g.given = false;
}

void mirror_textures_clear()
{
   g_mirrorTextures.clear();
   mirror_world_regive(-1);
}

// The stand-in texture on untextured water (portal.c, PORTAL_RT_STAND_IN_WATER)
constexpr int kStandInWater = 0xffff;

// ...drifting (its texture coordinates moved on every frame: 1 tile in 40 s
// one way, in 70 s the other) and lit by the game's lights at each vertex
// (falling off, spot cones, from above; no shadows): in the vertices' colours
void stand_in_water(WorldGroup &g)
{
   if (g.baseUv.size() != g.verts.size() * 2) {
      g.baseUv.resize(g.verts.size() * 2);
      for (size_t i = 0; i < g.verts.size(); ++i) {
         g.baseUv[i * 2] = g.verts[i].texCoord[0];
         g.baseUv[i * 2 + 1] = g.verts[i].texCoord[1];
      }
   }
   const double t = now_seconds();
   const float du = float(std::fmod(t / 40.0, 1.0)), dv = float(std::fmod(t / 70.0, 1.0));
   for (size_t i = 0; i < g.verts.size(); ++i) {
      g.verts[i].texCoord[0] = g.baseUv[i * 2] + du;
      g.verts[i].texCoord[1] = g.baseUv[i * 2 + 1] + dv;
   }
   struct Near {
      float pos[3], rgb[3], dir[3], reach, inner, outer;
   };
   std::vector<Near> near;
   for (const PendingLight &l : g_lastLights) {
      const RgFloat3D lp = to_rt(l.pos);
      const float reach = l.radius > 0.0f ? l.radius * kMetersPerUnit : 12.0f;
      float d2 = 0.0f;
      for (int k = 0; k < 3; ++k) {
         const float d = std::max({g.bmin[k] - lp.data[k], 0.0f, lp.data[k] - g.bmax[k]});
         d2 += d * d;
      }
      if (d2 >= reach * reach || lp.data[2] < g.bmin[2] - 0.05f)
         continue;
      Near n{};
      for (int k = 0; k < 3; ++k) {
         n.pos[k] = lp.data[k];
         n.rgb[k] = l.rgb[k] / 255.0f;
         n.dir[k] = l.dir[k];
      }
      n.reach = reach;
      n.inner = l.inner;
      n.outer = l.outer;
      near.push_back(n);
   }
   for (RgPrimitiveVertex &v : g.verts) {
      float lit[3] = {0.0f, 0.0f, 0.0f};
      for (const Near &n : near) {
         const float dx = n.pos[0] - v.position[0], dy = n.pos[1] - v.position[1], dz = n.pos[2] - v.position[2];
         const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
         if (d >= n.reach || dz <= 0.0f)
            continue;
         float f = (1.0f - d / n.reach) * (dz / std::max(d, 1e-3f));   // falling off; from above
         if (n.outer > -1.0f && n.inner > n.outer) {
            // (a spot: its cone, toward the vertex)
            const float c = -(n.dir[0] * dx + n.dir[1] * dy + n.dir[2] * dz) / std::max(d, 1e-3f);
            f *= std::clamp((c - n.outer) / (n.inner - n.outer), 0.0f, 1.0f);
         }
         for (int k = 0; k < 3; ++k)
            lit[k] += n.rgb[k] * f;
      }
      // (a little even in the dark: it is still there)
      const float L = std::clamp(0.1f + 0.9f * (lit[0] + lit[1] + lit[2]) / 3.0f, 0.0f, 1.0f);
      // (the rasterizer takes vertex colours as sRGB: rasterizedVertexColorGamma)
      const float e = std::pow(L, 1.0f / 2.2f);
      v.color = pack_color(e, e, e, 1.0f);
   }
}

// Thief's own RTGL1 (patches/rtgl1-lib/0028): a primitive given before marked
// unchanged, given again as it was then without its data -- the path tracer
// keeps its vertices and all it found from them. (Null: a library without it.)
using RepeatPrimitivesFn = uint32_t (*)(const uint64_t *ids, uint32_t count, uint8_t *repeated);
// The tracing layout test (RTGL1 0032, rgThiefTracingTest): how the scene is
// laid out for the rays, to find what makes them slow outdoors -- see
// kTraceTestNames. Not saved; in each performance log entry.
int g_traceTest = 0;
const char *const kTraceTestNames[] = {
   "Off", "See-through traced solid", "The map in one piece", "The map in 48 m pieces",
   "Still objects in the map's pieces", "Both: 48 m pieces with the objects",
};
void set_trace_test(int test)
{
   using Fn = void (*)(int);
   static Fn fn = nullptr;
   static bool looked = false;
   if (!looked && g_lib) {
      fn = reinterpret_cast<Fn>(dlsym(g_lib, "rgThiefTracingTest"));
      looked = true;
   }
   g_traceTest = test;
   if (fn)
      fn(test);
   fprintf(stderr, "RT: tracing layout test: %s%s\n", kTraceTestNames[test], fn ? "" : " (not in this library)");
}

// The half-size moon shadow pass (RTGL1 0033, rgThiefSunShadowPass): asked for
// each frame it is wanted -- off when not (no sky light, another setting); false
// if the library has no such pass (then the moon's shadow is traced as before)
bool sun_shadow_pass(bool on)
{
   using Fn = void (*)(int);
   static Fn fn = nullptr;
   static bool looked = false;
   static int was = -1;
   if (!looked && g_lib) {
      fn = reinterpret_cast<Fn>(dlsym(g_lib, "rgThiefSunShadowPass"));
      looked = true;
      fprintf(stderr, "RT: half-size moon shadow pass %s\n", fn ? "in the library" : "not in this library");
   }
   if (fn && int(on) != was) {
      fn(on ? 1 : 0);
      was = int(on);
   }
   return fn != nullptr && on;
}

RepeatPrimitivesFn repeat_primitives_fn()
{
   static int s = -1;
   static RepeatPrimitivesFn fn = nullptr;
   if (s < 0 && g_lib) {
      fn = reinterpret_cast<RepeatPrimitivesFn>(dlsym(g_lib, "rgThiefRepeatPrimitives"));
      s = 1;
   }
   return fn;
}

// everything a world piece is given with but its vertices: the same as last
// time, and it can be given again as it was
uint64_t world_prim_sig(const RgMeshPrimitiveInfo &prim, const RgTextureLayer *lm)
{
   uint64_t h = 1469598103934665603ull;
   auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 31; };
   auto mixStr = [&mix](const char *s) {
      uint64_t x = 0xcbf29ce484222325ull;
      for (; s && *s; ++s)
         x = (x ^ uint8_t(*s)) * 1099511628211ull;
      mix(x);
   };
   uint32_t em, emGi;
   memcpy(&em, &prim.emissive, 4);
   memcpy(&emGi, &prim.emissiveGi, 4);
   mix(prim.flags);
   mix(prim.color);
   mix(em);
   mix(emGi);
   mix(uint64_t(prim.vertexCount) << 32 | prim.indexCount);
   mixStr(prim.pTextureName);
   mix(lm != nullptr);
   if (lm) {
      mixStr(lm->pTextureName);
      mix(lm->color);
      mix(uint64_t(lm->blend));
   }
   return h;
}

void upload_world()
{
   if (!g_worldValid)
      return;
   if (g_worldFresh) {
      g_worldFresh = false;
      preload_textures();
      // which sky the mission has (the path tracer draws a plain colour)
      size_t skyGroups = 0, skyTris = 0;
      for (const WorldGroup &g : g_world)
         if (g.flags & kRenderRTWorldSky)
            ++skyGroups, skyTris += g.indices.size() / 3;
      fprintf(stderr, "RT: the mission's sky: %s%s; %zu sky groups, %zu triangles\n",
              GetSkyMode() == 0 ? "textures" : "stars", SkyRendererUseEnhanced() ? ", the enhanced sky (clouds, moon)" : "",
              skyGroups, skyTris);
   }
   static uint32_t s_reported = 0;
   size_t tris = 0, cutTris = 0;
   g_worldShownGroups = 0;
   upload_lightmaps();
   const bool gameLight = game_light_supported() && (g_cfg.ambientFollow > 0.0f || g_cfg.shadowCool > 0.0f);
   // how the ambient glow takes the game's light (HitInfo.inl, patch 0025): the
   // glow's colour in the dark, how far it follows the light, how grey it goes
   const float cool = g_cfg.shadowCool;
   const int followBits = int(std::lround(g_cfg.ambientFollow * 15.0f));
   const int greyBits = int(std::lround(cool * 0.7f * 15.0f));
   const RgColor4DPacked32 lmParams =
      pack_color(1.0f - 0.45f * cool, 1.0f - 0.25f * cool, 1.0f, float(followBits * 16 + greyBits) / 255.0f);
   int lmStat[6] = {};
   g_worldRepeated = 0;
   RepeatPrimitivesFn repeatFn = repeat_primitives_fn();
   // (seen from under the water, what is under it is not hazed by its depth:
   // the camera's own water does that -- given again as that changes)
   static bool s_hazedFromAbove = true;
   if (s_hazedFromAbove == g_underwater) {
      s_hazedFromAbove = !g_underwater;
      for (WorldGroup &g : g_world)
         if (g.underWater > 0 || (g.flags & kRenderRTWorldWater))
            g.given = false;
   }
   const RgFloat3D cam = to_rt(g_camera.pos);
   // the view's cone (a little wider than the screen): far land in view outdoors, which
   // the game's walk through the cells may not reach -- an island across the void
   const float tanX = 1.0f / std::max(g_camera.zoom, 0.1f);
   const float tanY = tanX * (g_camera.width > 0 ? float(g_camera.height) / float(g_camera.width) : 0.75f);
   const float coneA = std::min(std::atan(std::sqrt(tanX * tanX + tanY * tanY)) + 0.1f, 1.5f);
   const float coneSin = std::sin(coneA), coneCos = std::cos(coneA);
   float fwdN[3] = {g_camera.fwd[0], g_camera.fwd[1], g_camera.fwd[2]};
   {
      const float l = std::sqrt(fwdN[0] * fwdN[0] + fwdN[1] * fwdN[1] + fwdN[2] * fwdN[2]);
      for (float &f : fwdN)
         f = l > 0.0f ? f / l : 0.0f;
   }
   for (size_t i = 0; i < g_world.size(); ++i) {
      WorldGroup &g = g_world[i];
      if (g.verts.empty())
         continue;
      if (g.flags & kRenderRTWorldSky) {
         // The sky's own faces (the "sky hack" texture): a ray that meets one
         // sees the sky, and no shadow. They are walls the sky is painted on,
         // as the game draws them: what is behind one is hidden -- given only
         // while the moon was up (for its test that its light came in through
         // the sky, not out of the level through a gap: sunRequireSky), the
         // view saw through them, to bits of the level never meant to be seen
         // (The Thief Gold HD Mod's training courtyard: pieces of roofs
         // floating over it). All of them, near or far: few.
         auto skyPrim = RgMeshPrimitiveInfo{
            .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_INFO,
            .pNext = nullptr,
            .flags = RG_MESH_PRIMITIVE_SKY_VISIBILITY | RG_MESH_PRIMITIVE_NO_MOTION_VECTORS |
                     RG_MESH_PRIMITIVE_NO_SHADOW,
            .primitiveIndexInMesh = 0,
            .pVertices = g.verts.data(),
            .vertexCount = uint32_t(g.verts.size()),
            .pIndices = g.indices.data(),
            .indexCount = uint32_t(g.indices.size()),
            .pTextureName = nullptr,
            .textureFrame = 0,
            .color = pack_color(1, 1, 1, 1),
            .emissive = 0.0f,
            .classicLight = 1.0f,
            .emissiveGi = 0.0f,
         };
         if (g.given)
            skyPrim.flags |= kRtPrimUnchanged;
         upload(0x100000000ull + i, skyPrim);
         g.given = true;
         continue;
      }
      // a room far from the camera (walking, through the openings) is left
      // out, unless near in a straight line (its shadows and reflections);
      // once given, kept a little farther, so pieces do not come and go
      {
         const float reachFt = (g.shown ? kWorldReach * 1.25f : kWorldReach) / kMetersPerUnit;
         bool in = g.cells.empty();
         for (int c : g.cells) {
            const float w = portal_rt_cell_walk(c);
            if (w >= 0.0f && w < reachFt) {
               in = true;
               break;
            }
         }
         if (!in) {
            float d2 = 0;
            for (int k = 0; k < 3; ++k) {
               const float d = std::max({g.bmin[k] - cam.data[k], 0.0f, cam.data[k] - g.bmax[k]});
               d2 += d * d;
            }
            const float near = g.shown ? kWorldNear * 1.25f : kWorldNear;
            in = d2 < near * near;
         }
         if (!in) {
            float c[3], r2 = 0.0f;
            for (int k = 0; k < 3; ++k) {
               c[k] = 0.5f * (g.bmin[k] + g.bmax[k]) - cam.data[k];
               const float h = 0.5f * (g.bmax[k] - g.bmin[k]);
               r2 += h * h;
            }
            const float r = std::sqrt(r2);
            const float d = c[0] * fwdN[0] + c[1] * fwdN[1] + c[2] * fwdN[2];
            const float len2 = c[0] * c[0] + c[1] * c[1] + c[2] * c[2];
            const float view = g.shown ? kWorldView * 1.1f : kWorldView;
            if (d > -r && len2 < (view + r) * (view + r)) {
               const float lateral = std::sqrt(std::max(len2 - d * d, 0.0f));
               in = lateral * coneCos - d * coneSin <= r;
            }
            // Out of the view's cone, but toward the moon (the sun) from
            // round the camera: its shadow falls on the ground near you. (Looking
            // down at Reflections in Red's grass by the stairs, the wall that
            // shades it left the cone and its shadow went; looking up, back.)
            if (!in)
               in = toward_sky_light(c, r);
         }
         if (in)
            g.wantedFrame = g_frameNumber;
         // and once given, for a moment after it is no longer wanted (a
         // glance down and back up: not gone and rebuilt)
         else if (g.shown && g_frameNumber - g.wantedFrame < 45u)
            in = true;
         g.shown = in;
         if (!in)
            continue;
         ++g_worldShownGroups;
      }
      auto found = g_worldTextures.find(g.textureId);
      RtTexture *tex = found == g_worldTextures.end() ? nullptr : found->second;
      // (as Blood RT: the walls do not move, and each face is shaded flat)
      RgMeshPrimitiveFlags flags = RG_MESH_PRIMITIVE_NO_MOTION_VECTORS | RG_MESH_PRIMITIVE_FORCE_EXACT_NORMALS;
      // Alpha-tested geometry runs a shader at every hit any ray finds on it:
      // only where the game cuts holes (a colour-keyed texture that has
      // see-through texels: grates, railings, foliage).
      if ((g.flags & kRenderRTWorldTransparent) && tex && tex->cutout)
         flags |= RG_MESH_PRIMITIVE_ALPHA_TESTED;
      float alpha = 1.0f;
      float tint[3] = {1.0f, 1.0f, 1.0f};
      // lava (the Lost City's river, the Maw's pools: "water" with a lava
      // texture): glowing and slowly flowing (RTGL1's lava: its emission
      // boosted on screen and animated, and lighting the room as an area),
      // not see-through water
      const int lavaKind = (g.flags & kRenderRTWorldWater) ? lava_kind(g.textureId) : 0;
      const bool lava = (g.flags & kRenderRTWorldWater) && (lavaKind != 0 || is_lava(tex));
      // (its face from under it, in the same place as the one on top: the two
      // fought for each pixel -- black speckles and patches, changing as you
      // moved. Nothing sees lava from below.)
      if (lava && (g.underside || lavaKind == 2))
         continue;
      if (lava) {
         // (testing: where the mission's lava is, in feet as whereami says
         // -- the first few pools, once a mission)
         static std::set<std::pair<int, int>> s_lavaLogged;
         if (getenv("DARK_TEST_LAVA_LOG") && !g.verts.empty() && s_lavaLogged.size() < 12) {
            const float *p = g.verts[0].position;
            const std::pair<int, int> key{int(p[0] / kMetersPerUnit / 20.0f), int(p[1] / kMetersPerUnit / 20.0f)};
            if (s_lavaLogged.insert(key).second)
               fprintf(stderr, "RT: lava at %.1f %.1f %.1f ft\n", p[0] / kMetersPerUnit, p[1] / kMetersPerUnit,
                       p[2] / kMetersPerUnit);
         }
         flags &= ~RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_ALPHA_TESTED);
         flags |= RG_MESH_PRIMITIVE_LAVA;
      } else if (g.flags & kRenderRTWorldWater) {
         flags &= ~RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_ALPHA_TESTED);
         if (!tex) {
            // a water surface with no texture of its own (texture 0, as
            // Black Parade's canals, where the mission has no other water to
            // borrow one from, and Black Parade's own stand-in, portal.c,
            // missing): not drawn, as the game draws none -- what is under
            // it, hazed by its depth (below), is all the water shows. (A
            // see-through film of a colour of its own was never seen; the
            // path tracer's own water a flat grey sheet; a mirror showed the
            // world's unfinished undersides; drawn solid, a black slab.)
            continue;
         } else if (g.textureId == kStandInWater) {
            // the stand-in on untextured water (portal.c): see-through as
            // the game's water is, slowly drifting, and lit by the lamps
            // around (see-through surfaces are drawn unlit: as bright in the
            // darkest canal as under a lamp)
            if (g_underwater)
               continue;   // (from under it: the water's own haze)
            flags |= RG_MESH_PRIMITIVE_TRANSLUCENT;
            alpha = g_cfg.waterAlpha;
            stand_in_water(g);
         } else if (g_cfg.water == 1) {
            flags |= RG_MESH_PRIMITIVE_WATER;    // RTGL1's reflective/refractive water
         } else if (g_cfg.water == 0) {
            // Thief's water texture through its medium's palette (portal.c),
            // which carries the water's colour and translucency
            flags |= RG_MESH_PRIMITIVE_TRANSLUCENT;
            if (!tex || !tex->hasAlpha)
               alpha = g_cfg.waterAlpha;
         }
      }
      if (g.underWater > 0 && !g_underwater) {
         // under the water, seen from above it: hazed by its depth, toward
         // the water's colour -- each metre lets through 40-80% (the most of
         // the water's own strongest colour), a shallow bed clear, a deep
         // one dark and coloured as the water
         const float depthM = (g.underWater - 0.5f) * 0.25f;
         const float top = std::max({g_waterRgb[0], g_waterRgb[1], g_waterRgb[2], 1.0f});
         for (int k = 0; k < 3; ++k)
            tint[k] *= std::max(std::pow(0.40f + 0.40f * g_waterRgb[k] / top, depthM), 0.06f);
      }
      const char *texName = texture_name(tex);
      // smooth, polished surfaces (marble, glazed tile, metal): sharp traced
      // mirror reflections over their texture (the material table)
      if (tex && tex->polished && g_cfg.polish && g_cfg.materials &&
          !(flags & (RG_MESH_PRIMITIVE_WATER | RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_ALPHA_TESTED)))
         flags |= RG_MESH_PRIMITIVE_POLISHED;
      if (g_cfg.testMirror && g_mirrorTextures.count(g.textureId) &&
          !(flags & (RG_MESH_PRIMITIVE_WATER | RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_ALPHA_TESTED))) {
         // (both: rt/bin/shaders' reflection pass takes that pair as a
         // mirror reflecting 95% -- MIRROR alone is glossy, POLISHED alone
         // as smooth as its texture's material)
         flags |= RG_MESH_PRIMITIVE_MIRROR | RG_MESH_PRIMITIVE_POLISHED;
      }
      auto prim = RgMeshPrimitiveInfo{
         .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_INFO,
         .pNext = nullptr,
         .flags = flags,
         .primitiveIndexInMesh = 0,
         .pVertices = g.verts.data(),
         .vertexCount = uint32_t(g.verts.size()),
         .pIndices = g.indices.data(),
         .indexCount = uint32_t(g.indices.size()),
         .pTextureName = texName,
         .textureFrame = 0,
         .color = pack_color(tint[0], tint[1], tint[2], alpha),
         // (a glowing texture -- a lit window -- also lights its surroundings)
         .emissive = lava ? g_cfg.lavaGlow
                     : (g.flags & kRenderRTWorldFullbright) ? 0.25f
                     : (flags & (RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_SKY)) ? 0.0f
                     : (tex && tex->glows) ? std::max(ambient_emissive(), tex->glow)
                                           : ambient_emissive(),
         .classicLight = 1.0f,
         .emissiveGi = 0.0f,
      };
      // its ambient glow as the game's own light has it (not a lit window's
      // or a self-lit face's glow: their own)
      RgTextureLayer lmLayer{};
      RgMeshPrimitiveTextureLayersEXT lmLayers{};
      if (gameLight && g.lmPage >= 0 && g.lmPage < int(g_lmPages.size()) && g_lmPages[g.lmPage].provided &&
          g.lmuv.size() == g.verts.size() && !(g.flags & kRenderRTWorldFullbright) && !(tex && tex->glows) && !lava &&
          !(flags & (RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_SKY | RG_MESH_PRIMITIVE_WATER))) {
         lmLayer = RgTextureLayer{
            .pTexCoord = g.lmuv.data(),
            .pTextureName = g_lmPages[g.lmPage].name,
            .blend = RG_TEXTURE_LAYER_BLEND_TYPE_OPAQUE,
            .color = lmParams,
         };
         lmLayers = RgMeshPrimitiveTextureLayersEXT{
            .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_TEXTURE_LAYERS_EXT,
            .pNext = prim.pNext,
            .baseLayerBlend = RG_TEXTURE_LAYER_BLEND_TYPE_OPAQUE,
            .pLayer1 = nullptr,
            .pLayer2 = nullptr,
            .pLayer3 = &lmLayer,
         };
         prim.pNext = &lmLayers;
      }
      // (the stand-in water's texture drifts and its lamps light it: its
      // vertices change every frame)
      const bool same = g.given && g.textureId != kStandInWater;
      const uint64_t wid = 0x100000000ull + i;
      const uint64_t sig = world_prim_sig(prim, prim.pNext == &lmLayers ? &lmLayer : nullptr);
      bool repeated = false;
      if (same && repeatFn && g.givenSig == sig) {
         // as it was last given: nothing of it is given again
         uint8_t ok = 0;
         const auto t0 = std::chrono::steady_clock::now();
         repeated = repeatFn(&wid, 1, &ok) == 1 && ok;
         g_uploadLibrarySecs += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
         if (repeated) {
            ++g_framePrims;
            ++g_worldRepeated;
         }
      }
      if (!repeated) {
         if (same)
            prim.flags |= kRtPrimUnchanged;
         upload(wid, prim);
         g.givenSig = sig;
      }
      g.given = true;
      tris += g.indices.size() / 3;
      // (for the log: how many world pieces took the game's light, and why not)
      ++lmStat[prim.pNext == &lmLayers ? 0 : g.lmPage < 0 ? 1 : !gameLight ? 2 : (g.lmPage >= int(g_lmPages.size()) || !g_lmPages[g.lmPage].provided) ? 3 : g.lmuv.size() != g.verts.size() ? 4 : 5];
      if (flags & RG_MESH_PRIMITIVE_ALPHA_TESTED)
         cutTris += g.indices.size() / 3;
   }
   {
      static uint32_t s_lmFrame = 0;
      if (g_frameNumber - s_lmFrame >= 600 || s_lmFrame == 0) {
         s_lmFrame = g_frameNumber;
         if (rt_log_detail())
         fprintf(stderr, "RT: the game's light on %d world pieces (without: %d no lightmap, %d %s, %d page not given, "
                 "%d no corners, %d glowing/water/self-lit); params 0x%08x, %zu pages\n",
                 lmStat[0], lmStat[1], lmStat[2], game_light_supported() ? "settings at 0" : "library without it",
                 lmStat[3], lmStat[4], lmStat[5], unsigned(lmParams), g_lmPages.size());
      }
   }
   if (s_reported != g_worldSerial) {
      s_reported = g_worldSerial;
      fprintf(stderr, "RT: world %zu triangles in %zu groups, %zu of them alpha-tested\n", tris,
              g_world.size(), cutTris);
   }
}

} // namespace

// ============================================================================
// darkrt: called by opengl.cpp

namespace { void wd_start(); }   // (the watchdog, below)

// the path tracer's library, in the rt folder
#if defined(__MINGW32__)
const char *const kRtglLibrary = "/bin/RTGL1.dll";
#else
const char *const kRtglLibrary = "/bin/libRTGL1.dylib";
#endif

namespace darkrt {

bool Wanted()
{
   const char *v = getenv("THIEF_RT");
   if (!v || !*v || *v == '0')
      return false;

   // the rt folder
   std::vector<std::string> candidates;
   if (const char *dir = getenv("THIEF_RT_DIR"))
      candidates.push_back(dir);
#if defined(__APPLE__)
   char exe[PATH_MAX];
   uint32_t size = sizeof(exe);
   if (_NSGetExecutablePath(exe, &size) == 0) {
      std::string e(exe);
      e = e.substr(0, e.rfind('/'));                    // .../Contents/MacOS
      candidates.push_back(e + "/../Resources/rt");
      candidates.push_back(e + "/../../../rt");          // next to the .app
   }
#elif defined(__MINGW32__)
   char exe[PATH_MAX];
   if (dark_win_executable_path(exe, sizeof(exe))) {
      std::string e(exe);
      candidates.push_back(e.substr(0, e.rfind('/')) + "/rt");   // next to the .exe
   }
#endif
   candidates.push_back("rt");
   for (const std::string &c : candidates) {
      struct stat st;
      if (stat((c + kRtglLibrary).c_str(), &st) == 0) {
         char resolved[PATH_MAX];
         g_rtDir = realpath(c.c_str(), resolved) ? resolved : c;
         return true;
      }
   }
   fprintf(stderr, "RT: THIEF_RT is set but no rt%s was found; using OpenGL\n", kRtglLibrary);
   return false;
}

bool Open(SDL_Window *window)
{
   load_settings();
   g_shipping = env_float("THIEF_RT_SHIPPING", 0) != 0;
   if (g_shipping)
      g_cfg.perfLog = false;
   // a quality preset chosen in the launcher (THIEF_RT_PRESET: low, medium, high, ultra)
   if (const char *want = getenv("THIEF_RT_PRESET"); want && *want) {
      const int p = preset_by_name(want);
      if (p >= 0) {
         apply_preset(p);
         save_settings();
         fprintf(stderr, "RT: quality preset %s, from the launcher\n", kPresets[p].name);
      } else {
         fprintf(stderr, "RT: THIEF_RT_PRESET=%s is no preset (low, medium, high, ultra)\n", want);
      }
   }
   {
      // (written back now: quality_preset, for the launcher, in settings saved before it)
      save_settings();
      const int p = current_preset();
      if (p >= 0)
         fprintf(stderr, "RT: quality preset: %s\n", kPresets[p].name);
      else
         fprintf(stderr, "RT: quality preset: Custom (from High: %s)\n", preset_differences(kPresetHigh).c_str());
   }
   g_PlayerShadowAlert = g_cfg.shadowAlert;
   wd_start();
   // the Metal backend's GPU timeline, every 2 seconds, in the log
   if (env_float("THIEF_RT_LOG_DETAIL", 0) != 0)
      g_cfg.logDetail = true;
   if (env_float("THIEF_RT_PERF", 0) != 0)
      g_cfg.perfLog = true;
   // the GPU's time per pass (in logs/thief.log every 2 s) with the
   // performance log; read by the library when it starts
   if (env_float("THIEF_RT_PROFILE", 0) != 0 || g_cfg.perfLog)
      setenv("RTGL1_METAL_PROFILE", "1", 1);
   g_cfg.upscale = std::clamp(int(env_float("THIEF_RT_UPSCALE", float(g_cfg.upscale))), 0, 5);
   g_cfg.upscaler = std::clamp(int(env_float("THIEF_RT_UPSCALER", float(g_cfg.upscaler))), 0, 1);
   g_cfg.rayRecon = env_float("THIEF_RT_RR", g_cfg.rayRecon ? 1.0f : 0.0f) != 0;
   g_cfg.scale = std::clamp(env_float("THIEF_RT_SCALE", g_cfg.scale), 0.25f, 1.0f);
   g_cfg.light = env_float("THIEF_RT_LIGHT", g_cfg.light);
   g_cfg.sky = env_float("THIEF_RT_SKY", g_cfg.sky);
   g_cfg.flip = env_float("THIEF_RT_FLIP", 0) != 0;
   g_cfg.debug = env_float("THIEF_RT_DEBUG", 0) != 0;
   g_cfg.debugView = std::clamp(int(env_float("THIEF_RT_DEBUG_VIEW", float(g_cfg.debugView))), 0, 5);
   g_cfg.glow = env_float("THIEF_RT_GLOW", g_cfg.glow);
   g_cfg.lightSize = env_float("THIEF_RT_LIGHT_SIZE", g_cfg.lightSize);
   g_cfg.fps = env_float("THIEF_RT_FPS", g_cfg.fps ? 1.0f : 0.0f) != 0;
   g_ui.hintUntil = -1;

   g_sdlWindow = window;
#if defined(__MINGW32__)
   RgWin32SurfaceCreateInfo win32{};
   if (!dark_win_sdl_window(window, &win32.hinstance, &win32.hwnd)) {
      fprintf(stderr, "RT: no window handle: %s\n", SDL_GetError());
      return false;
   }
#else
   g_metalView = SDL_Metal_CreateView(window);
   if (!g_metalView) {
      fprintf(stderr, "RT: no Metal view: %s\n", SDL_GetError());
      return false;
   }
   auto metal = RgMetalSurfaceCreateInfo{
      .pLayer = static_cast<const CAMetalLayer *>(SDL_Metal_GetLayer(g_metalView)),
   };
#endif
   auto info = RgInstanceCreateInfo{
      .sType = RG_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pNext = nullptr,
      .version = RG_RTGL_VERSION_API,
      .sizeOfRgInterface = sizeof(RgInterface),
      .pAppName = "Thief RT",
      .pAppGUID = "3c9a6f02-8d1b-4b6e-a5f4-7e2d1c0b9a58",
#if defined(__MINGW32__)
      .pWin32SurfaceInfo = &win32,
      .pMetalSurfaceCreateInfo = nullptr,
#else
      .pWin32SurfaceInfo = nullptr,
      .pMetalSurfaceCreateInfo = &metal,
#endif
      .pWaylandSurfaceCreateInfo = nullptr,
      .pXcbSurfaceCreateInfo = nullptr,
      .pXlibSurfaceCreateInfo = nullptr,
      .pOverrideFolderPath = g_rtDir.c_str(),
      .pfnPrint = print,
      .pUserPrintData = nullptr,
      .allowedMessages = g_cfg.debug
         ? RgMessageSeverityFlags(RG_MESSAGE_SEVERITY_INFO | RG_MESSAGE_SEVERITY_WARNING |
                                  RG_MESSAGE_SEVERITY_ERROR)
         : RgMessageSeverityFlags(RG_MESSAGE_SEVERITY_WARNING | RG_MESSAGE_SEVERITY_ERROR),
      .primaryRaysMaxAlbedoLayers = 1,
      .indirectIlluminationMaxAlbedoLayers = 1,
      .replacementsMaxVertexCount = 1024 * 1024,
      .dynamicMaxVertexCount = 4 * 1024 * 1024,
      .rayCullBackFacingTriangles = 0,
      .allowTexCoordLayer1 = false,
      .allowTexCoordLayer2 = false,
      .allowTexCoordLayer3 = false,
      .lightmapTexCoordLayerIndex = 0,
      .rasterizedMaxVertexCount = 1 << 20,
      .rasterizedMaxIndexCount = 1 << 21,
      .rasterizedVertexColorGamma = true,
      .rasterizedSkyCubemapSize = 256,
      .textureSamplerForceMinificationFilterLinear = true,
      .textureSamplerForceNormalMapFilterLinear = true,
      .pbrTextureSwizzling = RG_TEXTURE_SWIZZLING_NULL_ROUGHNESS_METALLIC,
      .effectWipeIsUsed = false,
      .worldUp = {{0, 0, 1}},
      .worldForward = {{1, 0, 0}},
      .worldScale = 1.0f,
      .importedLightIntensityScaleDirectional = 1.0f,
      .importedLightIntensityScaleSphere = 1.0f,
      .importedLightIntensityScaleSpot = 1.0f,
   };
   fprintf(stderr, "RT: loading the path tracer from %s/bin\n", g_rtDir.c_str());
#if defined(__MINGW32__)
   RgResult r = rgLoadLibraryAndCreate(&info, false, kRtglLibrary, &rt, &g_lib);
#else
   RgResult r = rgLoadLibraryAndCreate(&info, false, nullptr, &rt, &g_lib);
#endif
   if (r != RG_RESULT_SUCCESS) {
      const char *err = r == RG_RESULT_CANT_FIND_DYNAMIC_LIBRARY ? dlerror() : nullptr;
      fprintf(stderr, "RT: RTGL1 failed to start (RgResult %d%s%s); using OpenGL\n", int(r),
              err ? ": " : "", err ? err : "");
      rt = RgInterface{};
      SDL_Metal_DestroyView(g_metalView);
      g_metalView = nullptr;
      return false;
   }
   g_active = true;
   {
      std::unique_lock<std::shared_mutex> open(g_prepareLock);
      g_prepareOpen = true;
   }
   fprintf(stderr, "RT: RTGL1 started (upscaling: %s)\n", upscale_name().c_str());
   return true;
}

void Close()
{
   {
      // (the threads making its textures: done with it first)
      std::unique_lock<std::shared_mutex> shut(g_prepareLock);
      g_prepareOpen = false;
   }
   if (g_active && rt.rgDestroyInstance)
      rt.rgDestroyInstance();
   rt = RgInterface{};
   g_active = false;
   if (g_metalView)
      SDL_Metal_DestroyView(g_metalView);
   g_metalView = nullptr;
   g_frameStarted = g_inScene = false;
   g_RenderRTCaptureVertices = 0;
   for (RtTexture &t : g_textures)
      t.provided = false, t.dirty = true;
   g_retired.clear();
   g_retiredOrder.clear();
   g_canvasTex.provided = g_movieTex.provided = false;
   for (HudLayer &l : g_hud)
      l.tex.provided = false, l.tex.dirty = true;
   g_ui.fontProvided = false;
}

bool Active() { return g_active; }

// the image the next texture is made from (lgd3d says, before it makes it)
const void *g_pendingSource = nullptr;

void take_source(RtTexture *t)
{
   t->source.clear();
   t->illumMap.clear();
   t->illumStrength = 0.0f;
   sResImageInfo info;
   if (g_pendingSource && ResImageInfoFind(g_pendingSource, &info) && info.name[0]) {
      t->source = info.name;
      if (info.illumStrength > 0 && info.illumMap[0]) {
         t->illumStrength = info.illumStrength;
         t->illumMap = info.illumMap;
      }
   }
   g_pendingSource = nullptr;
}

void *CreateTexture(int width, int height, const void *rgba, int rowBytes)
{
   if (width <= 0 || height <= 0 || !rgba || rowBytes < width * 4)
      return nullptr;
   RtTexture *t;
   if (!g_freeTextures.empty()) {
      // A freed handle is reused only for a new texture of its own; its old
      // RTGL1 name is retired so world groups never see different pixels
      // under a name they captured.
      t = g_freeTextures.back();
      g_freeTextures.pop_back();
   } else {
      g_textures.emplace_back();
      t = &g_textures.back();
   }
   t->serial = ++g_textureSerial;
   snprintf(t->name, sizeof(t->name), "dark.t%u", t->serial);
   t->provided = false;
   take_source(t);
   copy_pixels(*t, width, height, rgba, rowBytes);
   return t;
}

int UpdateTexture(void *handle, int width, int height, const void *rgba, int rowBytes)
{
   RtTexture *t = static_cast<RtTexture *>(handle);
   if (!t || width <= 0 || height <= 0 || !rgba || rowBytes < width * 4)
      return 0;
   if (g_pendingSource)
      take_source(t);
   copy_pixels(*t, width, height, rgba, rowBytes);
   return 1;
}

void DestroyTexture(void *handle)
{
   RtTexture *t = static_cast<RtTexture *>(handle);
   if (!t)
      return;
   for (RtTexture *&b : g_bound)
      if (b == t)
         b = nullptr;
   for (auto &w : g_worldTextures)
      if (w.second == t)
         w.second = nullptr;
   // as given finally (not a stand-in while its maps are made): kept a while
   const bool final = !t->job && !t->dirty;
   settle_job(*t, false);
   if (t->provided && final && g_active && !t->rgba.empty()) {
      const uint64_t k = texture_key(*t);
      if (!g_retired.count(k)) {
         Retired r;
         r.name = t->name;
         r.cls = t->cls;
         r.polished = t->polished;
         r.glows = t->glows;
         r.glow = t->glow;
         r.mapsNone = t->mapsNone;
         g_retired.emplace(k, std::move(r));
         g_retiredOrder.push_back(k);
         t->provided = false;   // (its hold on the name goes to the retired one)
         while (g_retired.size() > kRetiredMax)
            retire_oldest();
      }
   }
   if (t->provided)
      release_name(t->name);
   t->provided = false;
   t->rgba.clear();
   t->rgba.shrink_to_fit();
   g_freeTextures.push_back(t);
}

void BindTexture(int level, void *texture)
{
   if (level >= 0 && level < 2)
      g_bound[level] = static_cast<RtTexture *>(texture);
}

void SetBlend(int mode) { g_blend = mode; }
void SetAlphaTest(int enabled) { g_alphaTest = enabled != 0; }
void SetFog(int, uint32_t) {}

// a sky face's polygons (or points: stars), back in 3D (see g_skyFaces)
extern "C" int lgd3d_rt_sky_vertex(void *point, sRenderBackendVertex *out);

// The polygon being drawn, whole, in 3D (RenderRTSkyPoly): kept by the one
// face its middle is in, as the sky made it -- not the piece the face clipped.
// A polygon on two faces was two pieces, each clipped by its own face, and
// they did not quite meet: gaps along the cube's edges across the sky,
// whatever half pixel the faces were nudged by. False: taken as clipped.
bool sky_capture_whole()
{
   SkyCapture &c = g_skyCap;
   const int n = g_skyPolyN;
   if (n < 3 || n > 64)
      return false;
   // r3's clipping space: the face's view, its edges at x = +-z, y = +-z
   // (screen (x/z + 1) * S/2 - 0.5): a point at its pyramid's corners' mix
   float w[64][3];
   float mid[3] = {0, 0, 0};
   for (int i = 0; i < n; ++i) {
      const float *p = static_cast<const float *>(g_skyPolyPts[i]);
      const float x = p[0], y = p[1], z = p[2];
      if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
         return false;
      for (int k = 0; k < 3; ++k) {
         w[i][k] = c.ul[k] * z + c.right[k] * 0.5f * (x + z) + c.down[k] * 0.5f * (y + z);
         mid[k] += w[i][k];
      }
   }
   // the face its middle is in (by the face's own axis; the faces are the
   // cube's, round the map's axes): the others leave it (a polygon on an edge
   // of the cube to one face only -- a bias, so a middle on the diagonal goes
   // the same way from every face)
   float fwd[3];
   for (int k = 0; k < 3; ++k)
      fwd[k] = c.ul[k] + 0.5f * c.right[k] + 0.5f * c.down[k];
   int fAxis = 0, mAxis = 0;
   float fBest = -1.0f, mBest = -1.0f;
   for (int k = 0; k < 3; ++k) {
      if (std::fabs(fwd[k]) > fBest)
         fBest = std::fabs(fwd[k]), fAxis = k;
      const float s = std::fabs(mid[k]) * (1.0f + 1e-4f * float(k));
      if (s > mBest)
         mBest = s, mAxis = k;
   }
   if (mAxis != fAxis || (mid[mAxis] > 0.0f) != (fwd[fAxis] > 0.0f))
      return true;   // another face's
   sRenderBackendVertex bv[64];
   for (int i = 0; i < n; ++i)
      if (!lgd3d_rt_sky_vertex(g_skyPolyPts[i], &bv[i]))
         return false;
   std::vector<SkyDraw> &face = g_skyFaces[c.face];
   RtTexture *const tex = g_bound[0];
   if (face.empty() || face.back().tex != tex || face.back().blend != g_blend || !face.back().world ||
       face.back().layer != g_skyLayer) {
      face.emplace_back();
      face.back().tex = tex;
      face.back().serial = tex ? tex->serial : 0;
      face.back().blend = g_blend;
      face.back().layer = g_skyLayer;
      face.back().world = true;
   }
   std::vector<RgPrimitiveVertex> &out = face.back().verts;
   const bool opaque = g_blend == kRenderBackendBlendOpaque;
   auto put = [&](int i) {
      RgPrimitiveVertex d{};
      for (int k = 0; k < 3; ++k)
         d.position[k] = w[i][k];
      d.texCoord[0] = bv[i].u0;
      d.texCoord[1] = bv[i].v0;
      d.color = pack_color(bv[i].r, bv[i].g, bv[i].b, opaque ? 1.0f : bv[i].a);
      out.push_back(d);
   };
   for (int i = 2; i < n; ++i) {
      put(0);
      put(i - 1);
      put(i);
      ++g_skyTris;
   }
   if (opaque)
      for (int i = 0; i < n; ++i) {
         g_skyBackSum[0] += bv[i].r;
         g_skyBackSum[1] += bv[i].g;
         g_skyBackSum[2] += bv[i].b;
         g_skyBackSum[3] += 1.0;
      }
   return true;
}

void sky_capture(int primitive, const sRenderBackendVertex *v, int count)
{
   SkyCapture &c = g_skyCap;
   const float S = float(kSkyFaceSize);
   // a polygon given whole: taken so once (its clipped pieces left), or, a
   // draw it could not be made from, as clipped
   if (g_skyPolyN > 0 && !g_skyPolyClipped) {
      if (g_skyPolyDone)
         return;
      g_skyPolyDone = true;
      if (sky_capture_whole())
         return;
      g_skyPolyClipped = true;
   }
   // (kept as drawn -- the screen point and its depth -- and turned to a
   // direction when the face is done: RenderRTSkyFaceEnd)
   auto at = [&](float x, float y, float rhw, float out[3]) {
      out[0] = x;
      out[1] = y;
      out[2] = rhw > 1e-9f ? 1.0f / rhw : 1e6f;
   };
   auto vert = [&](const sRenderBackendVertex &q, const float p[3], float uOff, float vOff) {
      RgPrimitiveVertex d{};
      d.position[0] = p[0];
      d.position[1] = p[1];
      d.position[2] = p[2];
      d.texCoord[0] = q.u0 + uOff;
      d.texCoord[1] = q.v0 + vOff;
      // (an opaque draw's alpha means nothing to lgd3d; here it blends)
      d.color = pack_color(q.r, q.g, q.b, g_blend == kRenderBackendBlendOpaque ? 1.0f : q.a);
      return d;
   };
   std::vector<SkyDraw> &face = g_skyFaces[c.face];
   // (a point -- an old sky's star -- has no texture, whatever is bound)
   RtTexture *const tex = primitive == kRenderBackendPoints ? nullptr : g_bound[0];
   if (face.empty() || face.back().tex != tex || face.back().blend != g_blend || face.back().world ||
       face.back().layer != g_skyLayer) {
      face.emplace_back();
      face.back().tex = tex;
      face.back().serial = tex ? tex->serial : 0;
      face.back().blend = g_blend;
      face.back().layer = g_skyLayer;
   }
   std::vector<RgPrimitiveVertex> &out = face.back().verts;
   // As drawn, at the depth it was drawn at; scaled when the face is done
   // (RenderRTSkyFaceEnd), all by the same, inside the camera's reach. (Each
   // triangle scaled on its own was a crack along every shared edge: black
   // lines across the clouds.)
   auto triangle = [&](const sRenderBackendVertex *q[3], const float p[3][3]) {
      for (int i = 0; i < 3; ++i)
         out.push_back(vert(*q[i], p[i], 0.0f, 0.0f));
      ++g_skyTris;
   };
   if (primitive == kRenderBackendTriangles) {
      // The opaque layers (the dome's bands) grown a pixel on their face, so
      // neighbouring bands overlap: where they met, the path tracer's sky had
      // hairline gaps that kept the screen's older pixels (dark dots in rows,
      // left on the screen as it turned). (Not the see-through layers: their
      // overlap would show as lines.)
      const bool grow = g_blend == kRenderBackendBlendOpaque;
      auto finite = [](const sRenderBackendVertex &q) {
         return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.rhw) && q.rhw > 0.0f &&
                std::isfinite(q.u0) && std::isfinite(q.v0) && std::isfinite(q.r) && std::isfinite(q.g) &&
                std::isfinite(q.b) && std::isfinite(q.a) && std::fabs(q.x) < 1e5f && std::fabs(q.y) < 1e5f;
      };
      for (int i = 0; i + 2 < count; i += 3) {
         const sRenderBackendVertex *q[3] = {&v[i], &v[i + 1], &v[i + 2]};
         // (a point that is no number, or off the face's clipping, is no triangle)
         if (!finite(*q[0]) || !finite(*q[1]) || !finite(*q[2]))
            continue;
         float p[3][3];
         const float cx = (q[0]->x + q[1]->x + q[2]->x) / 3.0f, cy = (q[0]->y + q[1]->y + q[2]->y) / 3.0f;
         for (int j = 0; j < 3; ++j) {
            float x = q[j]->x, y = q[j]->y;
            // A point on the face's edge, put exactly on it: each face clips
            // the sky's layers at its edge itself, its points there a hair
            // off its neighbour's -- the clouds of two faces did not meet,
            // and the cube's edges showed across the sky as dotted dark lines
            // (Reflections in Red's opening vista).
            auto snap = [S](float &u) {
               if (std::fabs(u + 0.5f) < 1.0f)
                  u = -0.5f;
               else if (std::fabs(u - (S - 0.5f)) < 1.0f)
                  u = S - 0.5f;
            };
            snap(x);
            snap(y);
            c.x0 = std::min(c.x0, x);
            c.x1 = std::max(c.x1, x);
            c.y0 = std::min(c.y0, y);
            c.y1 = std::max(c.y1, y);
            if (grow) {
               const float dx = x - cx, dy = y - cy, l = std::sqrt(dx * dx + dy * dy);
               if (l > 1e-3f)
                  x += dx / l * 1.0f, y += dy / l * 1.0f;
               g_skyBackSum[0] += q[j]->r;
               g_skyBackSum[1] += q[j]->g;
               g_skyBackSum[2] += q[j]->b;
               g_skyBackSum[3] += 1.0;
            }
            at(x, y, q[j]->rhw, p[j]);
         }
         triangle(q, p);
      }
   } else if (primitive == kRenderBackendPoints) {
      // a star: a little square, a pixel and a half across on its face
      for (int i = 0; i < count; ++i) {
         const sRenderBackendVertex &q = v[i];
         if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.rhw) || q.rhw <= 0.0f)
            continue;
         const float h = 0.75f;
         float p[4][3];
         at(q.x - h, q.y - h, q.rhw, p[0]);
         at(q.x + h, q.y - h, q.rhw, p[1]);
         at(q.x + h, q.y + h, q.rhw, p[2]);
         at(q.x - h, q.y + h, q.rhw, p[3]);
         const sRenderBackendVertex *qq[3] = {&q, &q, &q};
         const float t0[3][3] = {{p[0][0], p[0][1], p[0][2]}, {p[1][0], p[1][1], p[1][2]}, {p[2][0], p[2][1], p[2][2]}};
         const float t1[3][3] = {{p[0][0], p[0][1], p[0][2]}, {p[2][0], p[2][1], p[2][2]}, {p[3][0], p[3][1], p[3][2]}};
         triangle(qq, t0);
         triangle(qq, t1);
      }
   }
}

int Draw(int primitive, const sRenderBackendVertex *v, int count, int canvasW, int canvasH,
         const Rect &viewport)
{
   if (g_active && v && g_skyCap.face >= 0) {
      sky_capture(primitive, v, count);
      return 1;
   }
   if (!g_active || !v || count < 3 || primitive != kRenderBackendTriangles)
      return 1;
   if (g_inScene)
      return 1;   // the path-traced scene replaces lgd3d's screen-space view
   // A model drawn on the screen (the HUD's item, the inventory wheel's
   // pictures) comes a polygon at a time: each run of polygons alike in
   // texture, blending and place is one draw, not hundreds.
   if (!g_overlays.empty()) {
      Overlay &last = g_overlays.back();
      if (last.texture == g_bound[0] && last.blend == g_blend && last.canvasW == canvasW &&
          last.canvasH == canvasH && last.viewport.x == viewport.x && last.viewport.y == viewport.y &&
          last.viewport.w == viewport.w && last.viewport.h == viewport.h && count % 3 == 0 &&
          last.verts.size() % 3 == 0) {
         const size_t at = last.verts.size();
         last.verts.resize(at + size_t(count));
         for (int i = 0; i < count; ++i) {
            RgPrimitiveVertex &d = last.verts[at + size_t(i)];
            d = {};
            d.position[0] = v[i].x;
            d.position[1] = v[i].y;
            d.position[2] = 0;
            d.texCoord[0] = v[i].u0;
            d.texCoord[1] = v[i].v0;
            d.color = pack_color(v[i].r, v[i].g, v[i].b, v[i].a);
            memcpy(&d._pad0, &v[i].rhw, sizeof(float));   // (its depth: sort_overlay_models)
         }
         return 1;
      }
   }
   Overlay o;
   o.texture = g_bound[0];
   o.blend = g_blend;
   o.canvasW = canvasW;
   o.canvasH = canvasH;
   o.viewport = viewport;
   o.verts.resize(size_t(count));
   for (int i = 0; i < count; ++i) {
      RgPrimitiveVertex &d = o.verts[size_t(i)];
      d = {};
      d.position[0] = v[i].x;
      d.position[1] = v[i].y;
      d.position[2] = 0;
      d.texCoord[0] = v[i].u0;
      d.texCoord[1] = v[i].v0;
      d.color = pack_color(v[i].r, v[i].g, v[i].b, v[i].a);
      memcpy(&d._pad0, &v[i].rhw, sizeof(float));   // (its depth: sort_overlay_models)
   }
   g_overlays.push_back(std::move(o));
   return 1;
}

void BeginSceneFrame() {}
void DeactivateScene() {}

void SetCanvas(const void *pixels, int width, int height, int rowBytes, int depth,
               const uint8_t *palette, bool scene, const Rect &viewport)
{
   if (!g_active || !pixels || width <= 0 || height <= 0)
      return;
   FrameTexture &t = g_canvasTex;
   // (a panel's picture in high resolution, the canvas over it: respanelpic.h)
   if (!scene && depth == 16) {
      static unsigned s_generation = 0;
      int pw = 0, ph = 0;
      unsigned last = t.raw.empty() ? s_generation : s_generation - 1;   // (the canvas in between: all anew)
      const int did = PanelPicCompose(pixels, width, height, rowBytes, &last, &pw, &ph, [&t](size_t size) {
         t.rgba.resize(size);
         return t.rgba.data();
      });
      if (did) {
         s_generation = last;
         if (did == 2 || t.width != pw || t.height != ph) {
            t.width = pw;
            t.height = ph;
            t.raw.clear();
            t.filter = RG_SAMPLER_FILTER_LINEAR;
            t.dirty = true;
         }
         g_canvas.valid = true;
         g_canvas.scene = false;
         g_canvas.viewport = viewport;
         g_canvas.width = width;
         g_canvas.height = height;
         return;
      }
   }
   t.filter = RG_SAMPLER_FILTER_NEAREST;
   // Only the rows that changed since last frame converted (the HUD and
   // the text rarely change; converting all of it every frame, and comparing
   // the result with last frame's, was some 8% of the frame), uploaded only
   // if any did.
   const size_t rowLen = size_t(width) * (depth == 8 ? 1 : 2);
   const bool paletteSame = depth != 8 || !palette ||
                            (t.rawPalette.size() == 768 && memcmp(t.rawPalette.data(), palette, 768) == 0);
   const bool whole = t.width != width || t.height != height || t.rawDepth != depth || t.rawScene != scene ||
                      !paletteSame || t.raw.size() != rowLen * size_t(height) || t.rgba.size() != size_t(width) * height * 4;
   if (whole) {
      t.raw.assign(rowLen * size_t(height), 0);
      t.rgba.assign(size_t(width) * height * 4, 0);
      t.rawDepth = depth;
      t.rawScene = scene;
      if (depth == 8 && palette)
         t.rawPalette.assign(palette, palette + 768);
   }
   // (RGB565 to 8 bits a channel)
   static uint8_t s_five[32], s_six[64];
   static bool s_tables = false;
   if (!s_tables) {
      for (int i = 0; i < 32; ++i)
         s_five[i] = uint8_t(i * 255 / 31);
      for (int i = 0; i < 64; ++i)
         s_six[i] = uint8_t(i * 255 / 63);
      s_tables = true;
   }
   bool changed = whole;
   for (int y = 0; y < height; ++y) {
      const uint8_t *row = static_cast<const uint8_t *>(pixels) + size_t(y) * rowBytes;
      uint8_t *kept = t.raw.data() + size_t(y) * rowLen;
      if (!whole && memcmp(row, kept, rowLen) == 0)
         continue;
      memcpy(kept, row, rowLen);
      changed = true;
      uint8_t *dst = t.rgba.data() + size_t(y) * width * 4;
      for (int x = 0; x < width; ++x, dst += 4) {
         uint32_t raw;
         uint8_t r, g, b;
         if (depth == 8) {
            raw = row[x];
            r = palette ? palette[raw * 3] : 0;
            g = palette ? palette[raw * 3 + 1] : 0;
            b = palette ? palette[raw * 3 + 2] : 0;
         } else {
            raw = reinterpret_cast<const uint16_t *>(row)[x];
            // the canvas is RGB565 when presented at 16 bits
            r = s_five[(raw >> 11) & 31];
            g = s_six[(raw >> 5) & 63];
            b = s_five[raw & 31];
         }
         dst[0] = r; dst[1] = g; dst[2] = b;
         dst[3] = (scene && raw == 0) ? 0 : 255;
      }
   }
   if (changed) {
      t.width = width;
      t.height = height;
      t.dirty = true;
   }
   g_canvas.valid = true;
   g_canvas.scene = scene;
   g_canvas.viewport = viewport;
   g_canvas.width = width;
   g_canvas.height = height;
}

} // namespace darkrt

namespace {

// 2D, in canvas coordinates (0..w, 0..h, y down), drawn into viewport.
// A model drawn on the screen (the HUD's item, an inventory picture) comes as
// the game's triangles in its own order; drawn with a depth buffer, as in
// OpenGL, the nearest face shows. The path tracer draws these with none, so a
// face behind (a chalice's far side, its inside) painted over the one in
// front: faces missing. Runs of such draws -- their triangles at depths, not
// flat 2D at one -- are put in order, the farthest first, by each triangle's
// depth (1/rhw, kept in the vertices' spare word by Draw), each draw's within
// itself.
std::string logs_dir();
void sort_overlay_models(std::vector<Overlay> &overlays)
{
   auto rhw_of = [](const RgPrimitiveVertex &v) { float r; memcpy(&r, &v._pad0, sizeof(r)); return r; };
   auto is3d = [&](const Overlay &o) {
      if (o.verts.size() < 3 || o.verts.size() % 3)
         return false;
      const float r0 = rhw_of(o.verts[0]);
      if (!(r0 > 0.0f) || std::fabs(r0 - 1.0f) > 1e-4f)
         return true;
      for (const RgPrimitiveVertex &v : o.verts)
         if (std::fabs(rhw_of(v) - r0) > 1e-6f * std::max(1.0f, r0))
            return true;
      return false;
   };
   std::vector<Overlay> out;
   out.reserve(overlays.size());
   size_t i = 0;
   while (i < overlays.size()) {
      if (!is3d(overlays[i])) {
         out.push_back(std::move(overlays[i++]));
         continue;
      }
      size_t j = i + 1;
      const Overlay &first = overlays[i];
      while (j < overlays.size() && is3d(overlays[j]) && overlays[j].canvasW == first.canvasW &&
             overlays[j].canvasH == first.canvasH && overlays[j].viewport.x == first.viewport.x &&
             overlays[j].viewport.y == first.viewport.y && overlays[j].viewport.w == first.viewport.w &&
             overlays[j].viewport.h == first.viewport.h)
         ++j;
      struct Tri { size_t o, t; float depth; float area; };
      std::vector<Tri> tris;
      for (size_t k = i; k < j; ++k)
         for (size_t t = 0; t + 2 < overlays[k].verts.size(); t += 3) {
            float d = 0.0f;
            for (int q = 0; q < 3; ++q) {
               const float r = rhw_of(overlays[k].verts[t + size_t(q)]);
               d += r > 1e-12f ? 1.0f / r : 1e12f;
            }
            const float *a = overlays[k].verts[t].position, *b = overlays[k].verts[t + 1].position,
                        *c = overlays[k].verts[t + 2].position;
            const float area = 0.5f * ((b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]));
            tris.push_back({k, t, d / 3.0f, area});
         }
      // (diagnosis: the first few models drawn so, face by face, for logs/hud-models.txt)
      {
         static std::vector<size_t> s_dumped;
         if (s_dumped.size() < 8 && std::find(s_dumped.begin(), s_dumped.end(), tris.size()) == s_dumped.end()) {
            s_dumped.push_back(tris.size());
            if (FILE *f = fopen((logs_dir() + "/hud-models.txt").c_str(), s_dumped.size() == 1 ? "w" : "a")) {
               fprintf(f, "model drawn on the screen: %zu faces in %zu draws (frame %u)\n", tris.size(), j - i, g_frameNumber);
               for (const Tri &tr : tris) {
                  const Overlay &o = overlays[tr.o];
                  fprintf(f, "  draw %zu tex %s blend %d depth %.4f area %.1f:", tr.o - i,
                          o.texture ? o.texture->name : "-", o.blend, tr.depth, tr.area);
                  for (int q = 0; q < 3; ++q) {
                     const RgPrimitiveVertex &v = o.verts[tr.t + size_t(q)];
                     fprintf(f, " (%.1f %.1f %08x)", v.position[0], v.position[1], unsigned(v.color));
                  }
                  fprintf(f, "\n");
               }
               fclose(f);
            }
         }
      }
      // The faces turned away (the light gem's back, behind its lit front):
      // by depth alone a big one behind can come after small ones before it.
      // The model's faces wind one way on the screen when they face the
      // viewer, the other way turned away; which way is which, the depths
      // tell: the faces winding one way are, on the whole, nearer. Those of
      // the other way are dropped -- when they are clearly further (two-sided
      // faces, a pair at one depth, are kept).
      {
         double area[2] = {0, 0}, depth[2] = {0, 0};
         float lo = 1e30f, hi = -1e30f;
         for (const Tri &tr : tris) {
            const int s = tr.area > 0.0f ? 0 : 1;
            const double w = std::fabs(tr.area);
            area[s] += w;
            depth[s] += w * tr.depth;
            lo = std::min(lo, tr.depth);
            hi = std::max(hi, tr.depth);
         }
         const double total = area[0] + area[1];
         if (total > 0 && area[0] > 0.05 * total && area[1] > 0.05 * total && hi > lo) {
            const double d0 = depth[0] / area[0], d1 = depth[1] / area[1];
            const int back = d0 > d1 ? 0 : 1;
            if (std::fabs(d0 - d1) > 0.1 * double(hi - lo)) {
               const size_t before = tris.size();
               tris.erase(std::remove_if(tris.begin(), tris.end(),
                                         [&](const Tri &tr) { return (tr.area > 0.0f ? 0 : 1) == back; }),
                          tris.end());
               static int s_told = 0;
               if (s_told < 20 && before >= 8) {
                  ++s_told;
                  fprintf(stderr, "HUD model: %zu of its %zu faces turned away (further by %.0f%% of its depth), not drawn\n",
                          before - tris.size(), before, 100.0 * std::fabs(d0 - d1) / double(hi - lo));
               }
            }
         }
      }
      // Each draw's triangles (one texture's: a chalice, its inside) in order
      // among themselves; the draws stay in the game's order. Sorted all
      // together, the light gem's crystal and the frame round it -- two
      // draws at one depth, the crystal laid over the frame -- came apart:
      // the frame's triangles a hair nearer were painted over the crystal
      // (a black wedge across the gem, its light half gone).
      std::stable_sort(tris.begin(), tris.end(), [](const Tri &a, const Tri &b) {
         return a.o != b.o ? a.o < b.o : a.depth > b.depth;
      });
      const size_t runStart = out.size();   // (a run's draws are not merged into what came before)
      for (const Tri &tr : tris) {
         const Overlay &src = overlays[tr.o];
         if (out.size() == runStart || out.back().texture != src.texture || out.back().blend != src.blend) {
            Overlay o;
            o.texture = src.texture;
            o.blend = src.blend;
            o.canvasW = src.canvasW;
            o.canvasH = src.canvasH;
            o.viewport = src.viewport;
            out.push_back(std::move(o));
         }
         out.back().verts.insert(out.back().verts.end(), src.verts.begin() + long(tr.t), src.verts.begin() + long(tr.t) + 3);
      }
      i = j;
   }
   overlays.swap(out);
}

void upload_2d(uint64_t id, const RgPrimitiveVertex *verts, uint32_t count,
               const char *texture, bool blend, int canvasW, int canvasH,
               const darkrt::Rect &vp)
{
   // Orthographic projection of the canvas, column-major, into Metal/Vulkan
   // clip space, where y points down: canvas y = 0 is the top of the screen
   const float w = float(std::max(canvasW, 1)), h = float(std::max(canvasH, 1));
   const float proj[16] = {
      2.0f / w, 0, 0, 0,
      0, 2.0f / h, 0, 0,
      0, 0, 1, 0,
      -1, -1, 0, 1,
   };
   static const float view[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
   const RgViewport viewport{vp.x, vp.y, vp.w, vp.h, 0.0f, 1.0f};
   auto swap = RgMeshPrimitiveSwapchainedEXT{
      .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_SWAPCHAINED_EXT,
      .pNext = nullptr,
      .flags = 0,
      .pViewport = &viewport,
      .pView = view,
      .pProjection = proj,
      .pViewProjection = nullptr,
   };
   auto prim = RgMeshPrimitiveInfo{
      .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_INFO,
      .pNext = &swap,
      .flags = blend ? RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_TRANSLUCENT) : 0u,
      .primitiveIndexInMesh = 0,
      .pVertices = verts,
      .vertexCount = count,
      .pIndices = nullptr,
      .indexCount = 0,
      .pTextureName = texture,
      .textureFrame = 0,
      .color = pack_color(1, 1, 1, 1),
      .emissive = 0,
      .classicLight = 1,
      .emissiveGi = 0,
   };
   upload(id, prim);
}

void quad(RgPrimitiveVertex *v, float x0, float y0, float x1, float y1, uint32_t color)
{
   const float p[6][4] = {{x0, y0, 0, 0}, {x1, y0, 1, 0}, {x1, y1, 1, 1},
                          {x0, y0, 0, 0}, {x1, y1, 1, 1}, {x0, y1, 0, 1}};
   for (int i = 0; i < 6; ++i) {
      v[i] = {};
      v[i].position[0] = p[i][0];
      v[i].position[1] = p[i][1];
      v[i].texCoord[0] = p[i][2];
      v[i].texCoord[1] = p[i][3];
      v[i].color = color;
   }
}


// ---- settings panel, frame counter ------------------------------------------

constexpr const char *kFontName = "dark.font";

void provide_font()
{
   if (g_ui.fontProvided)
      return;
   std::vector<uint8_t> rgba(size_t(rtfont::kWidth) * rtfont::kHeight * 4);
   for (int i = 0; i < rtfont::kWidth * rtfont::kHeight; ++i) {
      const uint8_t nib = (rtfont::kAlpha4[i / 2] >> ((i & 1) * 4)) & 15;
      rgba[size_t(i) * 4 + 0] = rgba[size_t(i) * 4 + 1] = rgba[size_t(i) * 4 + 2] = 255;
      rgba[size_t(i) * 4 + 3] = uint8_t(nib * 17);
   }
   auto details = RgOriginalTextureDetailsEXT{
      .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_DETAILS_EXT,
      .pNext = nullptr, .flags = 0, .format = RG_FORMAT_R8G8B8A8_UNORM,
   };
   auto info = RgOriginalTextureInfo{
      .sType = RG_STRUCTURE_TYPE_ORIGINAL_TEXTURE_INFO,
      .pNext = &details,
      .pTextureName = kFontName,
      .pPixels = rgba.data(),
      .size = {uint32_t(rtfont::kWidth), uint32_t(rtfont::kHeight)},
      .filter = RG_SAMPLER_FILTER_LINEAR,
      .addressModeU = RG_SAMPLER_ADDRESS_MODE_CLAMP,
      .addressModeV = RG_SAMPLER_ADDRESS_MODE_CLAMP,
   };
   g_ui.fontProvided = rt.rgProvideOriginalTexture(&info) == RG_RESULT_SUCCESS;
}

// Text in window pixels; '\x7f' is an arrow. Returns the advance.
float text(std::vector<RgPrimitiveVertex> &out, float x, float y, float px, const char *s,
           uint32_t color)
{
   const float cw = px * rtfont::kCellW / rtfont::kCellH;
   const float x0 = x;
   for (; *s; ++s) {
      const int c = (unsigned char)*s;
      if (c > 32 && c <= 127) {
         const int i = c - 32;
         const float u0 = float((i % rtfont::kCols) * rtfont::kCellW) / rtfont::kWidth;
         const float v0 = float((i / rtfont::kCols) * rtfont::kCellH) / rtfont::kHeight;
         const float u1 = u0 + float(rtfont::kCellW) / rtfont::kWidth;
         const float v1 = v0 + float(rtfont::kCellH) / rtfont::kHeight;
         RgPrimitiveVertex q[6];
         quad(q, x, y, x + cw, y + px, color);
         const float uv[6][2] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v0}, {u1, v1}, {u0, v1}};
         for (int k = 0; k < 6; ++k) {
            q[k].texCoord[0] = uv[k][0];
            q[k].texCoord[1] = uv[k][1];
         }
         out.insert(out.end(), q, q + 6);
      }
      x += cw;
   }
   return x - x0;
}

float text_width(float px, const char *s)
{
   return px * rtfont::kCellW / rtfont::kCellH * float(strlen(s));
}

// The size the scene is traced at.
#if defined(__APPLE__)
// The frame's size: the screen's own pixels, or fewer (g_cfg.outputHeight)
// with the system scaling the frame up to the window -- as Blood RT's 1800p.
// The upscaler's output, and everything done at the output's size (bloom,
// tone mapping, the 2D overlay), shrink with it.
struct RtCGSize { double width, height; };
void apply_output_size()
{
   if (!g_metalView || !g_sdlWindow)
      return;
   using SelFn = void *(*)(const char *);
   static SelFn sel = reinterpret_cast<SelFn>(dlsym(RTLD_DEFAULT, "sel_registerName"));
   static void *msg = dlsym(RTLD_DEFAULT, "objc_msgSend");
   if (!sel || !msg)
      return;
   void *layer = SDL_Metal_GetLayer(g_metalView);
   int pw = 0, ph = 0, nw = 0, nh = 0;
   SDL_GetWindowSize(g_sdlWindow, &pw, &ph);
   SDL_GetWindowSizeInPixels(g_sdlWindow, &nw, &nh);
   if (!layer || pw <= 0 || ph <= 0 || nh <= 0)
      return;
   double scale = double(nh) / double(ph);
   if (g_cfg.outputHeight > 0 && g_cfg.outputHeight < nh)
      scale = double(g_cfg.outputHeight) / double(ph);
   const RtCGSize want{std::floor(pw * scale), std::floor(ph * scale)};
   const RtCGSize have = reinterpret_cast<RtCGSize (*)(void *, void *)>(msg)(layer, sel("drawableSize"));
   if (std::fabs(have.width - want.width) < 1.0 && std::fabs(have.height - want.height) < 1.0)
      return;
   reinterpret_cast<void (*)(void *, void *, double)>(msg)(layer, sel("setContentsScale:"), scale);
   reinterpret_cast<void (*)(void *, void *, RtCGSize)>(msg)(layer, sel("setDrawableSize:"), want);
}
#else
void apply_output_size() {}
#endif

void render_size(int &w, int &h)
{
   float f;
   switch (g_cfg.upscale) {
   case 1: f = 1.0f / 1.5f; break;
   case 2: f = 1.0f / 1.7f; break;
   case 3: f = 0.5f; break;
   case 4: f = 1.0f / 3.0f; break;
   case 5: f = std::clamp(g_cfg.scale, 0.34f, 1.0f); break;
   default: f = std::clamp(g_cfg.scale, 0.25f, 1.0f); break;
   }
   w = std::max(1, int(g_drawableW * f));
   h = std::max(1, int(g_drawableH * f));
}


enum UiRow {
   kRowPreset, kRowUpscale, kRowRayRecon, kRowScale, kRowOutput, kRowDynres, kRowBounces, kRowReach, kRowLights, kRowLightFade, kRowCandidates, kRowNeighbours, kRowLightCull, kRowResponse, kRowFlicker, kRowVolumetric, kRowShafts, kRowFog, kRowFogLit, kRowFogQuality, kRowSmoke, kRowPlayerBody, kRowPlayerLegs, kRowShadowAlert, kRowTestMirror, kRowBloom, kRowVsync, kRowFrameCap,
   kRowFps, kRowDetection, kRowGemScale, kRowGemMatch, kRowGemEase, kRowLight, kRowExposure, kRowDarkAdapt, kRowContrast, kRowAmbient, kRowAmbientFollow, kRowShadowCool, kRowSkySeen, kRowSky, kRowMoon, kRowMoonDir, kRowMoonHeight, kRowSun, kRowSunHalf, kRowLightSize, kRowRough, kRowSmooth, kRowSteady, kRowReuseModels, kRowFixtures, kRowFixtureLight, kRowSmallLamps, kRowLightFix, kRowGlow, kRowFlameGlow, kRowLavaGlow, kRowEffects, kRowMaterials, kRowBump, kRowCrevice, kRowTexDetail, kRowParallax, kRowPolish, kRowWater, kRowUnderwater, kRowTracedSound, kRowHrtf,
   kRowDebug, kRowThinSeeThrough, kRowFreeze, kRowTraceTest, kRowBackFaces, kRowReuse, kRowBlink, kRowPerf, kRowInspect, kRowSkipMission, kRowReset, kRowDev, kRowCount
};

const char *kRowLabels[kRowCount] = {
   "Quality preset", "Upscaler", "  Ray Reconstruction (DLSS)", "Render resolution", "Output resolution", "Dynamic resolution", "Bounce light", "Light reach", "Lights traced",
   "Lights coming into range", "Lights tried per pixel", "  Lights shared with neighbours", "Lights behind walls", "Light changes", "Light flicker",
   "God rays (volumetric)", "  God ray strength", "Mission fog", "  Fog lit by the lamps", "  Lit fog quality", "Smoke and steam", "Garrett's shadow and reflection", "  Garrett himself seen", "  Guards notice his shadow", "  Test mirror", "Bloom", "VSync", "Frame rate limit", "FPS counter", "Light gem and guards", "  Light gem brightness", "  Light gem falloff", "  Light gem response", "Light brightness", "Darkest exposure", "  Eyes adjust to the dark", "  Deep shadows (display)", "Ambient light", "  Follows the game's light", "  Shadow colour", "Sky brightness (as seen)", "Sky light (on the level)", "Moonlight", "  Moon direction", "  Moon height", "Sunlight (Thief 2 missions)", "  Its shadows",
   "Light size (soft shadows)", "Surface roughness", "Model shading", "Model faces", "  Still models drawn once", "Torches and lamps", "Lamp and torch light", "Lamp reach", "Lights in walls", "Lamp glow", "Flame glow", "Lava glow", "Effect lights (spells, crystals...)", "Materials", "Bumps", "Crevices", "Texture detail", "Parallax depth", "Polished reflections", "Water", "  Under water: brighter", "Traced sound (Steam Audio)", "  Headphone 3D sound (HRTF)",
   "Debug view", "See-through faces for the rays", "Freeze scene (test)", "Tracing layout (test)", "Back faces (test)", "Light sampling (test)", "Blink nearest light (test)", "Performance log", "Inspect centre of view", "Skip to next mission (test)", "Reset to defaults", "Developer settings",
};

// The panel: the main settings, then "Developer settings" -- every other one,
// the finer and the technical, shown when it is opened
const int kMainRows[] = {
   kRowPreset, kRowUpscale, kRowRayRecon, kRowOutput, kRowDynres, kRowFrameCap, kRowVsync, kRowFps,
   kRowLight, kRowAmbient, kRowExposure, kRowDarkAdapt, kRowContrast,
   kRowVolumetric, kRowFog, kRowBloom, kRowWater, kRowPlayerBody,
   kRowTracedSound, kRowHrtf, kRowReset, kRowDev,
};
bool g_devRows = false;   // "Developer settings" open (not kept)

std::vector<int> visible_rows()
{
   std::vector<int> rows(std::begin(kMainRows), std::end(kMainRows));
   if (g_devRows) {
      for (int r = 0; r < kRowCount; ++r)
         if (std::find(std::begin(kMainRows), std::end(kMainRows), r) == std::end(kMainRows) &&
             !(g_shipping && r == kRowPerf))
            rows.push_back(r);
   }
#if defined(__APPLE__)
   // (DLSS's: not on a Mac)
   rows.erase(std::remove(rows.begin(), rows.end(), int(kRowRayRecon)), rows.end());
#endif
   return rows;
}

// rows that do something when chosen rather than having a value
bool row_is_action(int row) { return row == kRowInspect || row == kRowSkipMission || row == kRowReset || row == kRowDev; }
bool g_skipMission = false;   // (RenderRTTakeSkipMission)

std::string row_value(int row)
{
   char buf[96];
   int w, h;
   switch (row) {
   case kRowPreset: {
      const int p = current_preset();
      return p >= 0 ? kPresets[p].name : "Custom";
   }
   case kRowDev: return g_devRows ? "Hide" : "Show more ...";
   case kRowUpscale: return upscale_name();
   case kRowRayRecon:
      if (g_cfg.upscale == 0 || g_cfg.upscaler != 0)
         return g_cfg.rayRecon ? "On (with DLSS only)" : "Off";
      return g_cfg.rayRecon ? "On" : "Off";
   case kRowScale:
      render_size(w, h);
      if (g_cfg.upscale >= 1 && g_cfg.upscale <= 4)
         snprintf(buf, sizeof(buf), "%dx%d (preset)", w, h);
      else
         snprintf(buf, sizeof(buf), "%d%%  %dx%d", int(std::lround(g_cfg.scale * 100)), w, h);
      return buf;
   case kRowOutput:
      if (g_cfg.outputHeight <= 0)
         snprintf(buf, sizeof(buf), "Screen's own  %dx%d", g_drawableW, g_drawableH);
      else
         snprintf(buf, sizeof(buf), "%dp  %dx%d", g_cfg.outputHeight, g_drawableW, g_drawableH);
      return buf;
   case kRowDynres:
      if (g_cfg.dynres <= 0) return "Off";
      snprintf(buf, sizeof(buf), "aim for %d fps", g_cfg.dynres);
      return buf;
   case kRowBounces:
      return g_cfg.gi == 0 ? "2, half rate" : g_cfg.gi == 1 ? "1" : g_cfg.gi == 2 ? "2" : "1, half rate";
   case kRowReach:
      if (g_cfg.reach <= 0) return "Off (nearest lights)";
      snprintf(buf, sizeof(buf), "%d m walk, fading", g_cfg.reach);
      return buf;
   case kRowLights:
      if (g_cfg.maxLights <= 0) return "All";
      snprintf(buf, sizeof(buf), "%d strongest", g_cfg.maxLights);
      return buf;
   case kRowLightCull: return g_cfg.lightCull ? "Skipped" : "Traced";
   case kRowLightFade: return g_cfg.lightFade ? "Fade in" : "Appear at once";
   case kRowCandidates: snprintf(buf, sizeof(buf), "%d", g_cfg.candidates); return buf;
   case kRowNeighbours:
      snprintf(buf, sizeof(buf), "%d pixels round each%s", g_cfg.neighbours,
               g_cfg.neighbours >= 8 ? " (least noise, slowest)" : g_cfg.neighbours <= 3 ? " (fastest, more noise)" : "");
      return buf;
   case kRowResponse: return g_cfg.response == 0 ? "Smooth (steadier)" : g_cfg.response == 2 ? "Instant (noisier)" : "Quick";
   case kRowFlicker: return g_cfg.flicker == 1 ? "As the game" : g_cfg.flicker == 2 ? "Nearly steady" : "Smoothed";
   case kRowVolumetric:
      return g_cfg.volumetric ? "Every light (costly)" : g_cfg.moonShafts ? (sky_light_on() ? "Moonlight shafts (cheap)" : "Moonlight shafts (moon off)") : "Off";
   case kRowShafts: snprintf(buf, sizeof(buf), "%.2fx", g_cfg.shafts); return buf;
   case kRowMoon:
      if (g_cfg.moon <= 0.0f) return "Off";
      snprintf(buf, sizeof(buf), "%.2fx", g_cfg.moon);
      return buf;
   case kRowMoonDir: {
      if (g_cfg.moonAzimuth < 0) {
         float d[3];
         return SkyRendererGetCelestialDir(d) ? "Where the sky's moon is" : "The sky's moon (none: 225 deg)";
      }
      static const char *kDirs[] = {"+x", "+x +y", "+y", "-x +y", "-x", "-x -y", "-y", "+x -y"};
      snprintf(buf, sizeof(buf), "%d deg (from %s)", g_cfg.moonAzimuth, kDirs[((g_cfg.moonAzimuth + 22) / 45) % 8]);
      return buf;
   }
   case kRowMoonHeight:
      if (g_cfg.moonAzimuth < 0) {
         float d[3];
         if (SkyRendererGetCelestialDir(d))
            return "As the sky's moon";
      }
      snprintf(buf, sizeof(buf), "%d deg up", g_cfg.moonHeight);
      return buf;
   case kRowSunHalf:
      return g_cfg.sunShadows == 1 ? "Half size, smoothed (cheaper)"
           : g_cfg.sunShadows == 2 ? "Every other frame (flickers)" : "Every pixel";
   case kRowSun:
      if (g_cfg.sun <= 0.0f) return "Off";
      if (!g_sun.on) {
         snprintf(buf, sizeof(buf), "%.2fx (this mission has no sun)", g_cfg.sun);
         return buf;
      }
      snprintf(buf, sizeof(buf), "%.2fx (the mission's sun, brightness %.0f)", g_cfg.sun, g_sun.bright);
      return buf;
   case kRowPlayerBody:
      return g_cfg.playerBody == 2 ? "Shown ahead of you (test)" : g_cfg.playerBody ? "On" : "Off (as the game)";
   case kRowPlayerLegs:
      if (g_cfg.playerBody != 1) return "Off (needs his shadow on)";
      return g_cfg.playerLegs ? "On (legs looking down; in mirrors and water)" : "Off (his shadow only)";
   case kRowShadowAlert:
      return g_cfg.shadowAlert ? "On (suspicious; searching when near)" : "Off (as the game)";
   case kRowTestMirror:
      if (!g_cfg.testMirror) return "Off";
      snprintf(buf, sizeof(buf), "On: inspect a wall to mirror it (%zu mirrored)", g_mirrorTextures.size());
      return buf;
   case kRowSmoke:
      if (g_cfg.smoke <= 0.0f) return "Flat sprites (as the game)";
      snprintf(buf, sizeof(buf), "Volumetric, %d%% density", int(g_cfg.smoke * 100.0f + 0.5f));
      return buf;
   case kRowFog:
      return g_cfg.fog == 0 ? "Off" : g_cfg.fog == 1 ? "Light" : g_cfg.fog == 3 ? "Thick" : "As the mission";
   case kRowFogLit:
      return g_cfg.fogLit ? "On (glows round the lamps)" : "Off (flat, as the game's)";
   case kRowFogQuality:
      return g_cfg.fogQuality >= 3 ? "Highest (least grain, slowest)" : g_cfg.fogQuality == 2 ? "High (finer grain)" : "Normal";
   case kRowBloom: return g_cfg.bloom ? "On" : "Off";
   case kRowVsync: return g_cfg.vsync ? "On" : frame_gen_on() ? "On (for frame generation)" : "Off";
   case kRowFps: return g_cfg.fps ? "On" : "Off";
   case kRowLight: snprintf(buf, sizeof(buf), "%.2fx", g_cfg.light); return buf;
   case kRowDetection: return g_cfg.rtDetection ? "See the ray-traced light" : "Original lighting";
   case kRowGemScale:
      // with what it reads now (and what the game's own lighting would say)
      if (g_noteTraced >= 0 && g_cfg.rtDetection)
         snprintf(buf, sizeof(buf), "%.2fx  (now %.2f, game %.2f)", g_cfg.gemScale, g_noteTraced, g_noteOriginal);
      else
         snprintf(buf, sizeof(buf), "%.2fx%s", g_cfg.gemScale, g_cfg.rtDetection ? "" : "  (needs the row above)");
      return buf;
   case kRowGemMatch:
      if (g_cfg.gemMatch <= 0.0f) return "As the game (1/distance)";
      snprintf(buf, sizeof(buf), "as the screen past %.0f ft", g_cfg.gemMatch);
      return buf;
   case kRowGemEase:
      if (g_cfg.gemEase <= 0.0f) return "Instant";
      snprintf(buf, sizeof(buf), "%.2f s", g_cfg.gemEase);
      return buf;
   case kRowDarkAdapt:
      if (g_cfg.darkAdapt <= 0) return "Off";
      snprintf(buf, sizeof(buf), "Up to %dx brighter (now %.1fx)", 1 << g_cfg.darkAdapt, std::exp2(g_darkAdapted));
      return buf;
   case kRowContrast:
      if (g_cfg.contrast <= 0.1f + 1e-3f) return "As made (0.1)";
      snprintf(buf, sizeof(buf), "%.1f: darker shadows, for a display with grey blacks", g_cfg.contrast);
      return buf;
   case kRowExposure:
      snprintf(buf, sizeof(buf), "EV %d%s", g_cfg.evMin, g_cfg.evMin == 3 ? " (default)" : g_cfg.evMin == 0 ? " (brightest)" : g_cfg.evMin == 7 ? " (darkest)" : "");
      return buf;
   case kRowAmbientFollow:
      if (g_cfg.ambientFollow <= 0.0f) return "Off (even everywhere)";
      snprintf(buf, sizeof(buf), "%d%%: dimmer where the light gem says dark%s", int(g_cfg.ambientFollow * 100.0f + 0.5f),
               game_light_status());
      return buf;
   case kRowShadowCool:
      if (g_cfg.shadowCool <= 0.0f) return "Off (the surfaces' own colour)";
      snprintf(buf, sizeof(buf), "%d%%: cool and grey in the dark", int(g_cfg.shadowCool * 100.0f + 0.5f));
      return buf;
   case kRowAmbient:
      if (g_cfg.ambient <= 0.0f) return "Off";
      snprintf(buf, sizeof(buf), "%.2fx the level's", g_cfg.ambient);
      return buf;
   case kRowSky: snprintf(buf, sizeof(buf), "%.2fx", g_cfg.sky); return buf;
   case kRowSkySeen:
      if (!sky_ready()) return "(the mission's sky only)";
      snprintf(buf, sizeof(buf), "%.1fx", g_cfg.skySeen);
      return buf;
   case kRowLightSize: snprintf(buf, sizeof(buf), "%.2f m", g_cfg.lightSize); return buf;
   case kRowSmooth: return g_cfg.smoothModels ? "Smooth" : "Flat (steady)";
   case kRowLightFix: return g_cfg.lightFix ? "Moved out" : "Left as placed";
   case kRowSteady: return g_cfg.steadyFaces ? "Steady (all seen)" : "As the game draws them";
   case kRowReuseModels:
      if (!g_cfg.steadyFaces) return "Off (needs steady model faces)";
      return g_cfg.reuseModels ? "On (the game skips redrawing them: faster)" : "Off (all redrawn every frame)";
   case kRowFixtures: return g_cfg.fixturesPass ? "Let their light out" : "Block their own light";
   case kRowFreeze: {
      static const char *kModes[] = {"Off", "Models and lights", "Models only", "Lights only"};
      return kModes[std::clamp(g_freezeMode, 0, 3)];
   }
   case kRowTraceTest: return kTraceTestNames[std::clamp(g_traceTest, 0, 5)];
   case kRowThinSeeThrough:
      return g_cfg.thinSeeThrough ? "Thinned (faster)" : "As drawn";
   case kRowBackFaces: return g_dropBackFaces ? "Dropped" : "Shadows only";
   case kRowBlink: return g_blinkTest ? "On" : "Off";
   case kRowFrameCap:
      snprintf(buf, sizeof(buf), "%d fps%s%s", g_cfg.frameCap, g_cfg.frameCap == 60 ? " (as the game)" : "",
               frame_gen_on() ? " shown" : "");
      return buf;
   case kRowPerf: return g_cfg.perfLog ? "On: logs/perf.log" : "Off";
   case kRowReuse: {
      static const char *kReuse[] = {"Normal", "No spatial reuse", "No reuse", "8 shadow rays"};
      return kReuse[std::clamp(g_reuseTest, 0, 3)];
   }
   case kRowDebug: {
      static const char *kViews[] = {"Off", "Shadows only", "Direct light only", "Glossy only",
                                     "Bounce light only", "Change detection"};
      return kViews[std::clamp(g_cfg.debugView, 0, 5)];
   }
   case kRowRough:
      snprintf(buf, sizeof(buf), g_cfg.minRoughness >= 0.999f ? "%.2f (matte)" : "at least %.2f",
               g_cfg.minRoughness);
      return buf;
   case kRowSmallLamps:
      snprintf(buf, sizeof(buf), "%.2fx", g_cfg.smallLamps);
      return buf;
   case kRowFixtureLight:
      snprintf(buf, sizeof(buf), "%.2fx", g_cfg.fixtureLight);
      return buf;
   case kRowGlow:
      if (g_cfg.glow <= 0.0f) return "Off";
      snprintf(buf, sizeof(buf), "%.2f", g_cfg.glow);
      return buf;
   case kRowLavaGlow:
      if (g_cfg.lavaGlow <= 0.0f) return "Off";
      snprintf(buf, sizeof(buf), "%.2f", g_cfg.lavaGlow);
      return buf;
   case kRowEffects: return g_cfg.effects ? "On" : "Off";
   case kRowFlameGlow:
      if (g_cfg.spriteGlow <= 0.0f) return "Off";
      snprintf(buf, sizeof(buf), "%.2f", g_cfg.spriteGlow);
      return buf;
   case kRowMaterials: return g_cfg.materials ? "Made from the textures" : "Off (flat)";
   case kRowBump:
      if (g_cfg.bump <= 0.0f) return "Off";
      snprintf(buf, sizeof(buf), "%.2fx", g_cfg.bump);
      return buf;
   case kRowTexDetail: {
      static const char *kDetail[] = {"Sharpest (noisier)", "Balanced", "Steady (softer)"};
      return kDetail[std::clamp(g_cfg.texDetail, 0, 2)];
   }
   case kRowCrevice:
      if (g_cfg.crevice <= 0.0f) return "Off";
      snprintf(buf, sizeof(buf), "%.1f", g_cfg.crevice);
      return buf;
   case kRowParallax:
      if (g_cfg.parallax <= 0.0f) return "Off";
      snprintf(buf, sizeof(buf), "%.3f", g_cfg.parallax);
      return buf;
   case kRowPolish: return g_cfg.polish ? "Mirror (sharp)" : "Off";
   case kRowWater:
      return g_cfg.water == 1 ? "Reflective (RTGL1)" : g_cfg.water == 2 ? "Opaque" : "Translucent";
   case kRowUnderwater:
      if (g_cfg.underwaterLift <= 0.0f) return "Off (as dark as the water makes it)";
      snprintf(buf, sizeof(buf), "%.1fx brighter (+%.1f stops), and clearer", std::exp2(g_cfg.underwaterLift), g_cfg.underwaterLift);
      return buf;
   case kRowTracedSound: return Acoustics_Status();
   case kRowHrtf: {
      static const char *const kModes[] = {"Automatic", "Always", "Never"};
      snprintf(buf, sizeof(buf), "%s: %s", kModes[std::clamp(Acoustics_HrtfMode(), 0, 2)], OpenALHrtfStatus());
      return buf;
   }
   default: return "";
   }
}

float step_mul(float v, int dir, float lo, float hi)
{
   // multiplicative steps that land on round numbers: 1, 1.25, 1.5, 2, 2.5, 3, 4 ...
   static const float steps[] = {0.05f, 0.1f, 0.15f, 0.2f, 0.25f, 0.33f, 0.5f, 0.6f, 0.75f,
                                 0.85f, 1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f, 4.0f,
                                 5.0f, 6.0f, 8.0f, 10.0f, 15.0f, 20.0f};
   const int n = int(sizeof(steps) / sizeof(steps[0]));
   int i = 0;
   while (i < n - 1 && steps[i] < v - 1e-3f)
      ++i;
   if (dir > 0 && steps[i] <= v + 1e-3f) ++i;
   if (dir < 0) --i;
   return std::clamp(steps[std::clamp(i, 0, n - 1)], lo, hi);
}

extern "C" int ObjAnimLightDescribe(int light_index, char *buf, int n);
extern "C" int ObjAnimLightOwner(int light_index);
extern "C" int ObjAnimLightMode(int light_index);
extern "C" void SetSimTimePassing(int passing);
extern "C" int IsSimTimePassing(void);
void inspect_view();

void change_row(int row, int dir)
{
   static const int kDynres[] = {0, 30, 40, 50, 60, 72, 90, 120};
   switch (row) {
   case kRowPreset: {
      // Low .. Ultra; from Custom, the nearest way from High
      const int p = current_preset();
      const int next = p < 0 ? (dir > 0 ? kPresetHigh : kPresetHigh - 1) : p + dir;
      apply_preset(std::clamp(next, 0, kPresetCount - 1));
      break;
   }
   case kRowDev: g_devRows = !g_devRows; return;   // not saved
#if defined(__APPLE__)
   case kRowUpscale: g_cfg.upscale = (g_cfg.upscale + dir + 6) % 6; break;
#else
   case kRowUpscale: {
      // Off, DLSS Quality .. Custom, FSR 2 Quality .. Custom
      int i = g_cfg.upscale == 0 ? 0 : 1 + std::clamp(g_cfg.upscaler, 0, 1) * 5 + g_cfg.upscale - 1;
      i = (i + dir + 11) % 11;
      g_cfg.upscale = i == 0 ? 0 : 1 + (i - 1) % 5;
      if (i)
         g_cfg.upscaler = (i - 1) / 5;
      break;
   }
#endif
   case kRowRayRecon: g_cfg.rayRecon = !g_cfg.rayRecon; break;
   case kRowScale: {
      if (g_cfg.upscale >= 1 && g_cfg.upscale <= 4) {
         // leave the preset for a custom scale starting where the preset was
         int w, h;
         render_size(w, h);
         g_cfg.scale = float(w) / float(std::max(g_drawableW, 1));
         g_cfg.upscale = 5;
      }
      const float lo = g_cfg.upscale == 5 ? 0.35f : 0.25f;
      const float s = std::round(g_cfg.scale * 20.0f) / 20.0f + 0.05f * dir;
      g_cfg.scale = std::clamp(s, lo, 1.0f);
      break;
   }
   case kRowOutput: {
      static const int kHeights[] = {0, 2160, 1800, 1600, 1440, 1200, 1080, 900};
      constexpr int n = int(sizeof(kHeights) / sizeof(kHeights[0]));
      int i = 0;
      while (i < n && kHeights[i] != g_cfg.outputHeight)
         ++i;
      g_cfg.outputHeight = kHeights[((i < n ? i : 0) + dir + n) % n];
      break;
   }
   case kRowDynres: {
      const int n = int(sizeof(kDynres) / sizeof(kDynres[0]));
      int i = 0;
      while (i < n - 1 && kDynres[i] < g_cfg.dynres)
         ++i;
      g_cfg.dynres = kDynres[(i + dir + n) % n];
      break;
   }
   case kRowBounces: g_cfg.gi = (g_cfg.gi + dir + 4) % 4; break;
   case kRowReach: {
      static const int kSteps[] = {0, 20, 30, 40, 60, 90};
      int i = 0;
      while (i < 5 && kSteps[i] < g_cfg.reach)
         ++i;
      g_cfg.reach = kSteps[(i + dir + 6) % 6];
      break;
   }
   case kRowLights: {
      static const int kSteps[] = {16, 32, 48, 64, 96, 128, 256, 0};
      const int n = int(sizeof(kSteps) / sizeof(kSteps[0]));
      int i = 0;
      while (i < n - 1 && kSteps[i] != g_cfg.maxLights)
         ++i;
      g_cfg.maxLights = kSteps[(i + dir + n) % n];
      break;
   }
   case kRowLightCull: g_cfg.lightCull = !g_cfg.lightCull; break;
   case kRowSmooth: g_cfg.smoothModels = !g_cfg.smoothModels; break;
   case kRowFixtures: g_cfg.fixturesPass = !g_cfg.fixturesPass; break;
   case kRowSteady: g_cfg.steadyFaces = !g_cfg.steadyFaces; break;
   case kRowReuseModels: g_cfg.reuseModels = !g_cfg.reuseModels; break;
   case kRowLightFix: g_cfg.lightFix = !g_cfg.lightFix; g_lightFixes.clear(); break;
   case kRowLightFade: g_cfg.lightFade = !g_cfg.lightFade; break;
   case kRowNeighbours: {
      static const int kSteps[] = {3, 5, 8};
      int i = 0;
      while (i < 2 && kSteps[i] < g_cfg.neighbours)
         ++i;
      g_cfg.neighbours = kSteps[std::clamp(i + dir, 0, 2)];
      break;
   }
   case kRowCandidates: {
      static const int kSteps[] = {8, 12, 16, 24, 32};
      int i = 0;
      while (i < 4 && kSteps[i] < g_cfg.candidates)
         ++i;
      g_cfg.candidates = kSteps[std::clamp(i + dir, 0, 4)];
      break;
   }
   case kRowResponse: g_cfg.response = (g_cfg.response + dir + 3) % 3; break;
   case kRowFlicker: g_cfg.flicker = (g_cfg.flicker + dir + 3) % 3; break;
   case kRowVolumetric: {
      // off -> moonlight shafts -> every light
      int m = g_cfg.volumetric ? 2 : g_cfg.moonShafts ? 1 : 0;
      m = (m + dir + 3) % 3;
      g_cfg.volumetric = m == 2;
      g_cfg.moonShafts = m == 1;
      break;
   }
   case kRowShafts: g_cfg.shafts = step_mul(g_cfg.shafts, dir, 0.25f, 8.0f); break;
   case kRowMoon: g_cfg.moon = g_cfg.moon <= 0.0f && dir > 0 ? 0.25f
                               : (g_cfg.moon <= 0.25f && dir < 0 ? 0.0f : step_mul(g_cfg.moon, dir, 0.25f, 8.0f));
      break;
   case kRowMoonDir: {
      // the sky's moon, then 0, 15 ... 345 degrees
      int i = g_cfg.moonAzimuth < 0 ? 0 : g_cfg.moonAzimuth / 15 + 1;
      i = (i + dir + 25) % 25;
      g_cfg.moonAzimuth = i == 0 ? -1 : (i - 1) * 15;
      break;
   }
   case kRowMoonHeight: g_cfg.moonHeight = std::clamp((g_cfg.moonHeight / 5) * 5 + 5 * dir, 10, 90); break;
   case kRowSun: g_cfg.sun = g_cfg.sun <= 0.0f && dir > 0 ? 0.25f
                             : (g_cfg.sun <= 0.25f && dir < 0 ? 0.0f : step_mul(g_cfg.sun, dir, 0.25f, 4.0f));
      break;
   case kRowSunHalf: g_cfg.sunShadows = (g_cfg.sunShadows + dir + 3) % 3; break;
   case kRowFog: g_cfg.fog = (g_cfg.fog + dir + 4) % 4; break;
   case kRowFogLit: g_cfg.fogLit = !g_cfg.fogLit; break;
   case kRowFogQuality: g_cfg.fogQuality = (g_cfg.fogQuality - 1 + dir + 3) % 3 + 1; break;
   case kRowPlayerBody: g_cfg.playerBody = (g_cfg.playerBody + dir + 3) % 3; break;
   case kRowPlayerLegs: g_cfg.playerLegs = !g_cfg.playerLegs; break;
   case kRowShadowAlert:
      g_cfg.shadowAlert = !g_cfg.shadowAlert;
      g_PlayerShadowAlert = g_cfg.shadowAlert;
      break;
   case kRowTestMirror:
      g_cfg.testMirror = !g_cfg.testMirror;
      if (!g_cfg.testMirror)
         mirror_textures_clear();
      break;
   case kRowSmoke: {
      static const float steps[] = {0.0f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f};
      int i = 0;
      while (i < 6 && steps[i] < g_cfg.smoke - 0.01f)
         ++i;
      g_cfg.smoke = steps[std::clamp(i + dir, 0, 6)];
      break;
   }
   case kRowBloom: g_cfg.bloom = !g_cfg.bloom; break;
   case kRowVsync: g_cfg.vsync = !g_cfg.vsync; break;
   case kRowFps: g_cfg.fps = !g_cfg.fps; break;
   case kRowLight: g_cfg.light = step_mul(g_cfg.light, dir, 0.05f, 20.0f); break;
   case kRowDetection: g_cfg.rtDetection = !g_cfg.rtDetection; break;
   case kRowGemScale:
      // fine steps, for matching the gem to what the screen shows
      g_cfg.gemScale = std::clamp(std::round(g_cfg.gemScale * 20.0f) / 20.0f + 0.05f * dir, 0.1f, 4.0f);
      break;
   case kRowGemMatch:
      g_cfg.gemMatch = std::clamp(std::round(g_cfg.gemMatch / 2.0f) * 2.0f + 2.0f * dir, 0.0f, 60.0f);
      break;
   case kRowGemEase:
      g_cfg.gemEase = std::clamp(std::round(g_cfg.gemEase * 20.0f) / 20.0f + 0.05f * dir, 0.0f, 1.0f);
      break;
   case kRowExposure: g_cfg.evMin = std::clamp(g_cfg.evMin + dir, 0, 7); break;
   case kRowDarkAdapt: g_cfg.darkAdapt = std::clamp(g_cfg.darkAdapt + dir, 0, 3); break;
   case kRowContrast: g_cfg.contrast = std::clamp(std::round((g_cfg.contrast + 0.1f * dir) * 10.0f) / 10.0f, 0.1f, 0.8f); break;
   case kRowAmbientFollow: g_cfg.ambientFollow = std::clamp(std::round((g_cfg.ambientFollow + 0.1f * dir) * 10.0f) / 10.0f, 0.0f, 1.0f); break;
   case kRowShadowCool: g_cfg.shadowCool = std::clamp(std::round((g_cfg.shadowCool + 0.1f * dir) * 10.0f) / 10.0f, 0.0f, 1.0f); break;
   case kRowAmbient: g_cfg.ambient = g_cfg.ambient <= 0.0f && dir > 0 ? 0.25f
                                    : (g_cfg.ambient <= 0.25f && dir < 0 ? 0.0f
                                                                         : step_mul(g_cfg.ambient, dir, 0.25f, 20.0f));
      break;
   case kRowSkySeen: g_cfg.skySeen = step_mul(g_cfg.skySeen, dir, 0.25f, 100.0f); break;
   case kRowSky: g_cfg.sky = g_cfg.sky <= 0.0f && dir > 0 ? 0.05f
                             : (g_cfg.sky <= 0.05f && dir < 0 ? 0.0f
                                                              : step_mul(g_cfg.sky, dir, 0.05f, 20.0f));
      break;
   case kRowLightSize:
      g_cfg.lightSize = std::clamp(std::round(g_cfg.lightSize * 20.0f) / 20.0f + 0.05f * dir,
                                   0.05f, 1.5f);
      break;
   case kRowDebug: g_cfg.debugView = (g_cfg.debugView + dir + 6) % 6; return;   // not saved
   case kRowBackFaces: g_dropBackFaces = !g_dropBackFaces; return;   // not saved
   case kRowReuse: g_reuseTest = (g_reuseTest + dir + 4) % 4; return;   // not saved
   case kRowBlink: g_blinkTest = !g_blinkTest; g_blinkId = ~0u; return;   // not saved
   case kRowPerf: g_cfg.perfLog = !g_cfg.perfLog; break;
   case kRowFrameCap: {
      static const int kCaps[] = {60, 100, 120};
      int i = 0;
      while (i < 3 && kCaps[i] != g_cfg.frameCap)
         ++i;
      g_cfg.frameCap = kCaps[((i < 3 ? i : 0) + dir + 3) % 3];
      break;
   }
   case kRowTraceTest:
      set_trace_test((g_traceTest + dir + 6) % 6);
      return;   // not saved
   case kRowThinSeeThrough: g_cfg.thinSeeThrough = !g_cfg.thinSeeThrough; break;
   case kRowFreeze: {
      g_freezeMode = (g_freezeMode + dir + 4) % 4;
      g_freeze = g_freezeMode == 1 || g_freezeMode == 2;
      const bool lights = g_freezeMode == 1 || g_freezeMode == 3;
      if (lights && !g_freezeLights)
         g_frozenLights = g_lastLights;
      g_freezeLights = lights;
      return;   // not saved
   }
   case kRowRough:
      g_cfg.minRoughness = std::clamp(std::round(g_cfg.minRoughness * 20.0f) / 20.0f + 0.05f * dir,
                                      0.0f, 1.0f);
      break;
   case kRowGlow:
      g_cfg.glow = std::clamp(std::round(g_cfg.glow * 4.0f) / 4.0f + 0.25f * dir, 0.0f, 5.0f);
      break;
   case kRowLavaGlow:
      g_cfg.lavaGlow = std::clamp(std::round(g_cfg.lavaGlow * 4.0f) / 4.0f + 0.25f * dir, 0.0f, 4.0f);
      break;
   case kRowEffects: g_cfg.effects = !g_cfg.effects; break;
   case kRowSmallLamps:
      g_cfg.smallLamps = std::clamp(std::round(g_cfg.smallLamps * 4.0f) / 4.0f + 0.25f * dir, 1.0f, 6.0f);
      break;
   case kRowFixtureLight:
      g_cfg.fixtureLight = std::clamp(std::round(g_cfg.fixtureLight * 4.0f) / 4.0f + 0.25f * dir, 0.25f, 6.0f);
      break;
   case kRowFlameGlow:
      g_cfg.spriteGlow = std::clamp(std::round(g_cfg.spriteGlow * 4.0f) / 4.0f + 0.25f * dir, 0.0f, 1.0f);
      break;
   case kRowMaterials:
      g_cfg.materials = !g_cfg.materials;
      // every texture named again (with or without its maps)
      for (RtTexture &t : g_textures)
         if (!t.rgba.empty())
            t.dirty = true;
      break;
   case kRowBump:
      g_cfg.bump = std::clamp(std::round(g_cfg.bump * 4.0f) / 4.0f + 0.25f * dir, 0.0f, 4.0f);
      break;
   case kRowTexDetail: g_cfg.texDetail = std::clamp(g_cfg.texDetail + dir, 0, 2); break;
   case kRowCrevice:
      g_cfg.crevice = std::clamp(std::round(g_cfg.crevice * 10.0f) / 10.0f + 0.1f * dir, 0.0f, 1.0f);
      // every texture with crevices (a class with bumps; one not classed
      // yet too) given again with them -- a few a frame (texture_name)
      for (RtTexture &t : g_textures)
         if (!t.rgba.empty() && (!t.cls || t.cls->bump > 0))
            t.restyle = true;
      break;
   case kRowParallax:
      g_cfg.parallax = std::clamp(std::round(g_cfg.parallax * 200.0f) / 200.0f + 0.005f * dir, 0.0f, 0.1f);
      break;
   case kRowPolish: g_cfg.polish = !g_cfg.polish; break;
   case kRowWater: g_cfg.water = (g_cfg.water + dir + 3) % 3; break;
   case kRowUnderwater: g_cfg.underwaterLift = std::clamp(g_cfg.underwaterLift + 0.5f * dir, 0.0f, 3.0f); break;
   case kRowTracedSound: Acoustics_SetEnabled(!Acoustics_Enabled()); break;
   case kRowHrtf: Acoustics_SetHrtfMode((Acoustics_HrtfMode() + dir + 3) % 3); break;
   case kRowInspect: inspect_view(); return;
   case kRowSkipMission:
      g_skipMission = true;
      fprintf(stderr, "RT panel: skip to the next mission\n");
      return;
   case kRowReset: {
      const bool debug = g_cfg.debug, flip = g_cfg.flip;
      g_cfg = kDefaults;
      g_cfg.debug = debug;
      g_cfg.flip = flip;
      break;
   }
   default: break;
   }
   save_settings();
}

// ---- performance log: logs/perf.log ----------------------------------------
// Every 2 seconds while on: frame times (average, median, 95th percentile,
// worst), where a frame's time goes (the engine's loop clients, the ray
// tracer's capture and preparations, submitting, waiting for the GPU), the
// scene's size and the settings that matter. The GPU's own time per pass
// goes to logs/thief.log (RTGL1_METAL_PROFILE) when the log was on at start.
std::string logs_dir();
struct Perf {
   bool wasOn = false;
   double start = 0, last = 0, windowStart = 0;
   std::vector<double> frames;   // ms
   double wait = 0, draw = 0, capture = 0, prep = 0;
   std::map<std::string, double> clients;   // seconds in the window
   std::unordered_map<const char *, std::string> names;
   uint64_t models = 0, prims = 0, tris = 0, kept = 0, lights = 0;
   uint64_t overlays = 0, overlayTris = 0;   // 2D draws after the view (lgd3d's), and their triangles
   double lastWait = 0, lastDraw = 0, lastCapture = 0, lastPrep = 0;
} g_perf;

// this frame's engine loop clients (for a slow frame's line in perf.log)
std::vector<std::pair<const char *, double>> g_frameClients;

void perf_client_time(const char *client, unsigned, double seconds)
{
   auto it = g_perf.names.find(client);
   if (it == g_perf.names.end())
      it = g_perf.names.emplace(client, client ? client : "?").first;
   g_perf.clients[it->second] += seconds;
   bool found = false;
   for (auto &c : g_frameClients)
      if (c.first == it->second.c_str()) {
         c.second += seconds;
         found = true;
      }
   if (!found)
      g_frameClients.emplace_back(it->second.c_str(), seconds);
}

} // namespace
extern "C" void (*g_LoopClientTimeHook)(const char *client, unsigned message, double seconds);
extern "C" double g_ResImageReadSeconds;   // (namedres: reading PNG and DDS images)
extern "C" double g_SoundPartMs[6];   // (sound: where the sound client's time went this frame)
extern "C" char g_SoundSlowStart[64];
extern "C" double g_SoundSlowStartMs;
// (the 32-bit script modules' emulation: time in their code, calls into it,
// and what they hold -- weak, for builds without it)
extern "C" __attribute__((weak)) double g_Osm32Seconds;
// (the game's view, portal.c: where its frame goes)
extern "C" double g_PortalPartSeconds[6];
extern "C" __attribute__((weak)) unsigned long g_Osm32Calls;
extern "C" __attribute__((weak)) long g_Osm32HeapBlocks;
extern "C" __attribute__((weak)) long g_Osm32LinkQueries;
extern "C" __attribute__((weak)) long g_Osm32Proxies;
namespace {

void perf_frame(double t)
{
   if (!g_cfg.perfLog) {
      if (g_perf.wasOn) {
         g_LoopClientTimeHook = nullptr;
         g_perf.wasOn = false;
      }
      return;
   }
   if (!g_perf.wasOn) {
      g_perf = Perf{};
      g_capParts = CaptureParts{};
      g_uploadLibrarySecs = 0;
      g_perf.wasOn = true;
      g_perf.start = g_perf.windowStart = g_perf.last = t;
      g_perf.lastWait = g_ui.waitSum; g_perf.lastDraw = g_ui.drawSum;
      g_perf.lastCapture = g_ui.captureSum; g_perf.lastPrep = g_ui.prepSum;
      g_LoopClientTimeHook = perf_client_time;
      if (FILE *f = fopen((logs_dir() + "/perf.log").c_str(), "a")) {
         time_t now = time(nullptr);
         char when[64];
         strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", localtime(&now));
         fprintf(f, "\n==== performance log started %s ====\n", when);
         fclose(f);
      }
      return;
   }
   // this frame: its time and the ray tracer's sums since the last frame
   // (count_frame's window resets them, so differences are taken carefully)
   auto delta = [](double now, double &last) {
      const double d = now >= last ? now - last : now;
      last = now;
      return d;
   };
   const double frameMs = (t - g_perf.last) * 1000.0;
   g_perf.frames.push_back(frameMs);
   g_perf.last = t;
   static double scriptSecsLast = 0, scriptSecsWindow = 0;
   static unsigned long scriptCallsLast = 0, scriptCallsWindow = 0;
   double scriptFrameSecs = 0;
   if (&g_Osm32Seconds && &g_Osm32Calls) {
      scriptFrameSecs = g_Osm32Seconds - scriptSecsLast;
      scriptSecsWindow += scriptFrameSecs;
      scriptCallsWindow += g_Osm32Calls - scriptCallsLast;
      scriptSecsLast = g_Osm32Seconds;
      scriptCallsLast = g_Osm32Calls;
   }
   // a hitch: where its time went (in play, not loading: under 2 s)
   if (frameMs > 35.0 && frameMs < 2000.0)
      if (FILE *f = fopen((logs_dir() + "/perf.log").c_str(), "a")) {
         fprintf(f, "  slow frame at %.1f s: %.0f ms; images read %.1f ms; ray tracer's textures: %d given, %d mapped at once, %.1f ms; clients:",
                 t - g_perf.start, frameMs, g_ResImageReadSeconds * 1000.0, g_frameTexGiven, g_frameMapsInline,
                 g_frameTexSeconds * 1000.0);
         if (g_frameTexGiven > 0 && g_frameTexGiven < 200)
            fprintf(f, " (textures%s)", g_frameTexNames.c_str());
         std::sort(g_frameClients.begin(), g_frameClients.end(),
                   [](const auto &a, const auto &b) { return a.second > b.second; });
         for (size_t i = 0; i < g_frameClients.size() && i < 4; ++i)
            fprintf(f, " %s %.1f", g_frameClients[i].first, g_frameClients[i].second * 1000.0);
         if (scriptFrameSecs > 0.0005)
            fprintf(f, "; script modules' code %.1f", scriptFrameSecs * 1000.0);
         double sound = 0;
         for (double ms : g_SoundPartMs)
            sound += ms;
         if (sound > 5.0)
            fprintf(f, "; sound: ambient %.1f, mixer %.1f, sounds %.1f, schemas %.1f, starts %.1f (slowest \"%s\" %.1f), frame end %.1f",
                    g_SoundPartMs[0], g_SoundPartMs[1], g_SoundPartMs[2], g_SoundPartMs[3], g_SoundPartMs[4],
                    g_SoundSlowStart, g_SoundSlowStartMs, g_SoundPartMs[5]);
         fprintf(f, "\n");
         fclose(f);
      }
   g_frameClients.clear();
   for (double &ms : g_SoundPartMs)
      ms = 0;
   g_SoundSlowStartMs = 0;
   g_SoundSlowStart[0] = 0;
   g_ResImageReadSeconds = 0;
   g_frameTexSeconds = 0;
   g_frameRestyles = 0;
   g_frameTexGiven = g_frameMapsInline = 0;
   g_frameTexNames.clear();
   g_perf.wait += delta(g_ui.waitSum, g_perf.lastWait);
   g_perf.draw += delta(g_ui.drawSum, g_perf.lastDraw);
   g_perf.capture += delta(g_ui.captureSum, g_perf.lastCapture);
   g_perf.prep += delta(g_ui.prepSum, g_perf.lastPrep);
   g_perf.models += g_perfModels;
   g_perf.prims += g_perfPrims;
   g_perf.tris += g_perfTris;
   g_perf.kept += g_cachedDrawn;
   g_perf.lights += g_frameLightsShown;
   if (t - g_perf.windowStart < 2.0 || g_perf.frames.empty())
      return;

   FILE *f = fopen((logs_dir() + "/perf.log").c_str(), "a");
   if (f) {
      const double n = double(g_perf.frames.size());
      std::vector<double> sorted = g_perf.frames;
      std::sort(sorted.begin(), sorted.end());
      double sum = 0;
      for (double ms : sorted)
         sum += ms;
      const double avg = sum / n;
      auto pct = [&](double p) { return sorted[std::min(sorted.size() - 1, size_t(p * (n - 1) + 0.5))]; };
      const double ms = 1000.0 / n;   // seconds summed over the window -> ms per frame
      const double wait = g_perf.wait * ms, draw = g_perf.draw * ms, capture = g_perf.capture * ms,
                   prep = g_perf.prep * ms;
      const double game = std::max(0.0, avg - wait - draw);
      const RgFloat3D cam = to_rt(g_camera.pos);
      int rw, rh;
      render_size(rw, rh);
      static const char *kGi[] = {"2 half rate", "1", "2", "1 half rate"};
      fprintf(f, "[%7.1f s] camera (%.1f %.1f %.1f) m  traced %dx%d -> output %dx%d  %s%s  bounces %s  reach %d m  lights tried %d  bloom %d  vsync %d  limit %d fps%s%s\n",
              t - g_perf.start, cam.data[0], cam.data[1], cam.data[2], rw, rh, g_drawableW, g_drawableH,
#if defined(__APPLE__)
              upscale_name().c_str(), g_cfg.dynres > 0 ? " (dynamic)" : "",
#else
              upscale_name().c_str(), "",
#endif
              kGi[std::clamp(g_cfg.gi, 0, 3)], g_cfg.reach, g_cfg.candidates, int(g_cfg.bloom), int(g_vsync), g_cfg.frameCap,
              g_traceTest ? "  TRACING TEST: " : "", g_traceTest ? kTraceTestNames[std::clamp(g_traceTest, 0, 5)] : "");
      fprintf(f, "  %.1f fps  frame avg %.1f ms  median %.1f  95%% %.1f  worst %.1f\n", n / (t - g_perf.windowStart),
              avg, pct(0.5), pct(0.95), sorted.back());
      fprintf(f, "  per frame: game %.1f ms (of it: rt capture+upload %.1f, rt prep %.1f)  rt submit %.1f  gpu wait %.1f\n",
              game, capture, prep, draw, wait);
      // the engine's loop clients, busiest first
      std::vector<std::pair<double, std::string>> clients;
      double clientsSum = 0;
      for (const auto &c : g_perf.clients) {
         clients.push_back({c.second * ms, c.first});
         clientsSum += c.second * ms;
      }
      std::sort(clients.rbegin(), clients.rend());
      fprintf(f, "  engine loop clients (ms per frame, %.1f in all):", clientsSum);
      int shown = 0;
      for (const auto &c : clients) {
         if (shown >= 14 || c.first < 0.05)
            break;
         fprintf(f, "%s %s %.2f", shown ? "," : "", c.second.c_str(), c.first);
         ++shown;
      }
      fprintf(f, "\n  scene per frame: %.0f models (%.0f kept out of view), %.0f primitives, %.0fk model triangles; world %u of %zu pieces traced (%u of them given again as they were); %.0f lights traced of %u\n",
              g_perf.models / n, g_perf.kept / n, g_perf.prims / n, g_perf.tris / n / 1000.0,
              g_worldShownGroups, g_world.size(), g_worldRepeated, g_perf.lights / n, g_lightsTotal);
      {
         // the screen's own draws (HUD, inventory pictures), and how warm the Mac
         // is: when it is too warm, or saving power, its GPU runs slower and
         // every pass of the frame takes longer, for the same scene
         static const char *kThermal[] = {"normal", "fair (warm)", "serious (slowed for heat)", "critical"};
         long thermal = -1;
         bool lowPower = false;
#ifdef __APPLE__
         using Msg = void *(*)(void *, void *);
         void *cls = objc_getClass("NSProcessInfo");
         void *pi = cls ? reinterpret_cast<Msg>(objc_msgSend)(cls, sel_registerName("processInfo")) : nullptr;
         if (pi) {
            thermal = reinterpret_cast<long (*)(void *, void *)>(objc_msgSend)(pi, sel_registerName("thermalState"));
            lowPower = reinterpret_cast<bool (*)(void *, void *)>(objc_msgSend)(pi, sel_registerName("isLowPowerModeEnabled"));
         }
#endif
         fprintf(f, "  2D after the view per frame: %.0f draws, %.1fk triangles; Mac's heat: %s%s\n",
                 g_perf.overlays / n, g_perf.overlayTris / n / 1000.0,
                 thermal >= 0 && thermal <= 3 ? kThermal[thermal] : "unknown",
                 lowPower ? "; Low Power Mode on" : "");
      }
      const CaptureParts &cp = g_capParts;
      fprintf(f, "  capture parts (ms per frame): draws %.2f (%.0f calls), models' ends %.2f, given to the path tracer: lights %.2f, world %.2f, models %.2f; "
                 "of these, faces made steady %.2f, matched to last frame %.2f (%.0f models captured anew; %.1f taken as unchanged to within 2 mm; %.0f not drawn again, as they were, %.0f of them far moving ones every other frame)\n",
              cp.draws * ms, cp.drawCalls / n, cp.ends * ms, cp.lights * ms, cp.world * ms, cp.models * ms,
              cp.faces * ms, cp.match * ms, cp.fresh / n, cp.nearSame / n, cp.reused / n, cp.halfRate / n);
      if (cp.endsAwayModels > 0)
         fprintf(f, "  models made ready by other threads (ms per frame): %.2f of work, %.1f models; waited for them %.2f\n",
                 cp.endsAway * ms, cp.endsAwayModels / n, cp.endsWait * ms);
      fprintf(f, "  more parts (ms per frame): inside the path tracer's library %.2f; models' ends hashing %.2f; "
                 "rt prep: world %.2f, lights found %.2f, their reach %.2f, objects' lights %.2f, models out of view %.2f "
                 "(finding them %.2f, drawing them %.2f: %.1f a frame, %.1f never captured and %.1f moved, %.1f not asked for, "
                 "empty a moment ago; Garrett's body double %.2f)\n",
              g_uploadLibrarySecs * 1000.0 / n, cp.hashes * ms, cp.prep[0] * ms, cp.prep[1] * ms, cp.prep[2] * ms,
              cp.prep[3] * ms, (cp.prep[4] + cp.prep[5] + cp.prep[6]) * ms, cp.prep[5] * ms, cp.prep[4] * ms,
              (cp.outNew + cp.outMoved) / n, cp.outNew / n, cp.outMoved / n, cp.outEmpty / n, cp.prep[6] * ms);
      fprintf(f, "  see-through faces of models captured (triangles a frame): %s; twins given for their shadow left out %.0f, "
                 "traced as solid %.0f, wholly clear left out %.0f, asked of their texture %.0f\n",
              g_cfg.thinSeeThrough ? "thinned" : "as drawn", g_thin.twins / n, g_thin.opaque / n, g_thin.clear / n,
              g_thin.mixed / n);
      // when the models cost a lot: which
      if ((cp.ends + cp.faces + cp.match) * ms > 4.0 && !g_objCost.empty()) {
         std::vector<std::pair<double, uint32_t>> top;
         for (const auto &e : g_objCost)
            top.push_back({e.second.secs, e.first});
         std::sort(top.rbegin(), top.rend());
         fprintf(f, "  costliest models (ms per frame; captures and captures anew per frame; vertices):");
         for (size_t i = 0; i < top.size() && i < 8; ++i) {
            const ObjCost &k = g_objCost[top[i].second];
            char nm[128];
            RenderRTGameObjectName(top[i].second, nm, sizeof(nm));
            auto co = g_objects.find(top[i].second);
            fprintf(f, "%s %u \"%s\" %.2f (%.1f, %.1f; %zu%s)", i ? "," : "", top[i].second, nm, k.secs * ms,
                    k.ends / n, k.fresh / n, k.verts,
                    co == g_objects.end() ? "" : co->second.whole ? ", whole" : ", in pieces");
         }
         double all = 0;
         for (const auto &e : top)
            all += e.first;
         fprintf(f, "; %zu models, %.2f in all\n", top.size(), all * ms);
      }
      {
         // the graphics card's passes (one frame sampled every 2 s, averaged)
         std::lock_guard<std::mutex> hold(g_gpuPasses.lock);
         if (g_gpuPasses.frames > 0) {
            const double k = 1.0 / g_gpuPasses.frames;
            std::vector<std::pair<double, std::string>> passes;
            for (const auto &e : g_gpuPasses.ms)
               passes.push_back({e.second * k, e.first});
            std::sort(passes.rbegin(), passes.rend());
            fprintf(f, "  graphics card (ms in a frame, %d sampled%s%s): %.2f from start to end, %.2f busy;",
                    g_gpuPasses.frames, g_gpuPasses.resolution.empty() ? "" : ", traced at ",
                    g_gpuPasses.resolution.c_str(), g_gpuPasses.total * k, g_gpuPasses.busy * k);
            int shown = 0;
            for (const auto &e : passes) {
               if (e.first < 0.05 || shown >= 18)
                  break;
               fprintf(f, "%s %s %.2f", shown ? "," : "", e.second.c_str(), e.first);
               ++shown;
            }
            fprintf(f, "\n");
         }
         g_gpuPasses.ms.clear();
         g_gpuPasses.total = g_gpuPasses.busy = 0;
         g_gpuPasses.frames = 0;
      }
      fprintf(f, "  the game's view (ms per frame): finding the cells in view %.2f, sorting them and finding their objects %.2f, "
                 "their light maps %.2f, their objects drawn %.2f, after them (see-through objects, particles, overlays) %.2f, "
                 "objects out of view drawn for their shadows %.2f\n",
              g_PortalPartSeconds[0] * ms, g_PortalPartSeconds[1] * ms, g_PortalPartSeconds[2] * ms,
              g_PortalPartSeconds[3] * ms, g_PortalPartSeconds[4] * ms, g_PortalPartSeconds[5] * ms);
      if (&g_Osm32Seconds && scriptCallsWindow)
         fprintf(f, "  script modules (32-bit, emulated): their code %.2f ms per frame, %.0f calls into them per frame; "
                    "they hold %ld allocations, %ld link queries, %ld interfaces\n",
                 scriptSecsWindow * ms, scriptCallsWindow / n, &g_Osm32HeapBlocks ? g_Osm32HeapBlocks : 0L,
                 &g_Osm32LinkQueries ? g_Osm32LinkQueries : 0L, &g_Osm32Proxies ? g_Osm32Proxies : 0L);
      fclose(f);
   }
   scriptSecsWindow = 0;
   scriptCallsWindow = 0;
   for (double &s : g_PortalPartSeconds)
      s = 0;
   g_perf.frames.clear();
   g_perf.clients.clear();
   g_perf.wait = g_perf.draw = g_perf.capture = g_perf.prep = 0;
   g_capParts = CaptureParts{};
   g_thin = ThinStats{};
   g_objCost.clear();
   g_uploadLibrarySecs = 0;
   g_perf.models = g_perf.prims = g_perf.tris = g_perf.kept = g_perf.lights = 0;
   g_perf.overlays = g_perf.overlayTris = 0;
   g_perf.windowStart = t;
}

// The watchdog (with the performance log on): a frame that takes over a
// quarter of a second has the main thread's stack written to the log
// (logs/thief.log, "Watchdog:") -- a hitch at 250 ms, and a freeze again
// every 2 s, 6 times at most -- so a stall says where the game was.
std::atomic<int64_t> g_wdBeat{0};       // steady-clock ns of the last frame
std::atomic<bool> g_wdScene{false};     // that frame showed the 3D view
pthread_t g_wdMain;
void *g_wdFrames[48];
std::atomic<int> g_wdCount{-1};
int64_t wd_now()
{
   return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}
void wd_signal(int)
{
   const int saved = errno;
   g_wdCount.store(backtrace(g_wdFrames, 48));
   errno = saved;
}
void wd_report(int64_t stallMs, int sample)
{
   const int n = g_wdCount.load();
   if (n <= 0)
      return;
   fprintf(stderr, "Watchdog: the main thread %lld ms into a frame (sample %d), at:\n", (long long)stallMs, sample);
   // (0 the handler, 1 the signal's trampoline)
   for (int i = 2; i < n && i < 40; ++i) {
      Dl_info info{};
      const char *image = "?";
      unsigned long long off = 0;
      if (dladdr(g_wdFrames[i], &info) && info.dli_fname) {
         image = strrchr(info.dli_fname, '/') ? strrchr(info.dli_fname, '/') + 1 : info.dli_fname;
         off = (unsigned long long)((const char *)g_wdFrames[i] - (const char *)info.dli_fbase);
      }
      const char *sym = info.dli_sname ? info.dli_sname : "";
      const unsigned long long symOff =
         info.dli_saddr ? (unsigned long long)((const char *)g_wdFrames[i] - (const char *)info.dli_saddr) : 0;
      fprintf(stderr, "Watchdog:   %2d %s+0x%llx %s+%llu\n", i - 2, image, off, sym, symOff);
   }
   fflush(stderr);
}
void wd_start()
{
   static bool started = false;
   if (started)
      return;
   started = true;
#if defined(__MINGW32__)
   // (no signals to sample the main thread with on Windows)
#else
   g_wdMain = pthread_self();
   struct sigaction sa {};
   sa.sa_handler = wd_signal;
   sigemptyset(&sa.sa_mask);
   sa.sa_flags = SA_RESTART;
   sigaction(SIGUSR2, &sa, nullptr);
   std::thread([] {
      int64_t beat = 0, nextMs = 0;
      int samples = 0;
      for (;;) {
         std::this_thread::sleep_for(std::chrono::milliseconds(50));
         const int64_t b = g_wdBeat.load();
         if (b == 0 || !g_cfg.perfLog)
            continue;
         if (b != beat) {
            beat = b;
            samples = 0;
            nextMs = 250;
         }
         const int64_t stallMs = (wd_now() - b) / 1000000;
         // (in play: a frame of the 3D view before it; loading is not a stall)
         if (!g_wdScene.load() || samples >= 6 || stallMs < nextMs)
            continue;
         g_wdCount.store(-1);
         if (pthread_kill(g_wdMain, SIGUSR2) != 0)
            continue;
         for (int i = 0; i < 40 && g_wdCount.load() < 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
         if (g_wdBeat.load() != b)
            continue;   // (the frame ended meanwhile: not where it stalled)
         wd_report(stallMs, ++samples);
         nextMs = samples < 3 ? stallMs + 250 : stallMs + 2000;
      }
   }).detach();
#endif
}

void count_frame(bool scene)
{
   g_wdBeat.store(wd_now());
   g_wdScene.store(scene);
   const double t = now_seconds();
   if (g_ui.lastPresent > 0) {
      const double ms = (t - g_ui.lastPresent) * 1000.0;
      g_ui.windowWorst = std::max(g_ui.windowWorst, ms);
   }
   g_ui.lastPresent = t;
   if (g_ui.windowStart <= 0)
      g_ui.windowStart = t;
   ++g_ui.windowFrames;
   if (t - g_ui.windowStart >= 0.5) {
      g_ui.fps = g_ui.windowFrames / (t - g_ui.windowStart);
      g_ui.frameMs = 1000.0 / std::max(g_ui.fps, 1e-3);
      g_ui.worstMs = g_ui.windowWorst;
      g_ui.waitMs = g_ui.waitSum * 1000.0 / g_ui.windowFrames;
      g_ui.drawMs = g_ui.drawSum * 1000.0 / g_ui.windowFrames;
      g_ui.captureMs = g_ui.captureSum * 1000.0 / g_ui.windowFrames;
      g_ui.prepMs = g_ui.prepSum * 1000.0 / g_ui.windowFrames;
      g_ui.waitSum = g_ui.drawSum = g_ui.captureSum = g_ui.prepSum = 0;
      g_ui.windowStart = t;
      g_ui.windowFrames = 0;
      g_ui.windowWorst = 0;
   }
   if (scene && g_ui.hintUntil < 0)
      g_ui.hintUntil = t + 8.0;
   perf_frame(t);
}

void draw_ui(bool scene)
{
   const bool hint = scene && g_ui.hintUntil > now_seconds();
   const bool note = !g_ui.status.empty() && now_seconds() < g_ui.statusUntil;
   if (!g_cfg.fps && !g_ui.open && !hint && !note)
      return;
   provide_font();
   if (!g_ui.fontProvided)
      return;
   const darkrt::Rect full{0, 0, float(g_drawableW), float(g_drawableH)};
   const float px = std::max(14.0f, std::round(g_drawableH / 42.0f));
   const float pad = std::round(px * 0.5f);
   const uint32_t white = pack_color(1, 1, 1, 1);
   const uint32_t dim = pack_color(0.75f, 0.75f, 0.72f, 1);
   const uint32_t gold = pack_color(1.0f, 0.82f, 0.45f, 1);
   std::vector<RgPrimitiveVertex> bg, fg;
   auto panel = [&](float x0, float y0, float x1, float y1, float a) {
      RgPrimitiveVertex q[6];
      quad(q, x0, y0, x1, y1, pack_color(0.02f, 0.02f, 0.03f, a));
      bg.insert(bg.end(), q, q + 6);
   };

   if (g_cfg.fps && g_shipping) {
      char line[64];
      snprintf(line, sizeof(line), "%3.0f fps  %5.1f ms", g_ui.fps, g_ui.frameMs);
      const float s = std::round(px * 0.8f);
      panel(0, 0, text_width(s, line) + 2 * pad, s + pad, 0.6f);
      text(fg, pad, pad * 0.5f, s, line, white);
   } else if (g_cfg.fps) {
      int w, h;
      render_size(w, h);
      char line[128], line2[192];
      const char *fgTag = frame_gen_on() ? " drawn (x2 shown)" : "";
#if defined(__APPLE__)
      const bool dynShown = g_cfg.dynres > 0 && !frame_gen_on();
#else
      const bool dynShown = false;   // (the Metal backend's alone)
#endif
      if (dynShown)
         snprintf(line, sizeof(line), "%3.0f fps  %5.1f ms (worst %5.1f)  dynamic \x7f%dx%d",
                  g_ui.fps, g_ui.frameMs, g_ui.worstMs, g_drawableW, g_drawableH);
      else
         snprintf(line, sizeof(line), "%3.0f fps%s  %5.1f ms (worst %5.1f)  %dx%d\x7f%dx%d",
                  g_ui.fps, fgTag, g_ui.frameMs, g_ui.worstMs, w, h, g_drawableW, g_drawableH);
      // waiting in rgStartFrame is the GPU still busy with earlier frames
      const double game = std::max(0.0, g_ui.frameMs - g_ui.waitMs - g_ui.drawMs);
      char seen[48] = "";
      if (g_noteTraced >= 0)
         snprintf(seen, sizeof(seen), "  lit %d (game %d)", int(std::lround(g_noteTraced * 100)),
                  int(std::lround(g_noteOriginal * 100)));
      snprintf(line2, sizeof(line2), "game %4.1f ms (capture %4.1f, rt prep %4.1f)  rt submit %4.1f ms  gpu wait %4.1f ms  lights %u/%u/%u%s",
               game, g_ui.captureMs, g_ui.prepMs, g_ui.drawMs, g_ui.waitMs, g_frameLightsShown, g_lightsReaching, g_lightsTotal, seen);
      const float s = std::round(px * 0.8f);
      const float tw = std::max(text_width(s, line), text_width(s, line2));
      panel(0, 0, tw + 2 * pad, 2 * s + pad * 1.5f, 0.6f);
      text(fg, pad, pad * 0.5f, s, line, white);
      text(fg, pad, pad * 0.5f + s * 1.1f, s, line2, dim);
   }

   if (hint && !g_ui.open) {
      const char *msg = "Cmd+,  or  F10: ray tracing settings";
      const float s = std::round(px * 0.8f);
      const float tw = text_width(s, msg);
      const float x = (g_drawableW - tw) * 0.5f, y = g_drawableH - s * 3.0f;
      panel(x - pad, y - pad * 0.5f, x + tw + pad, y + s + pad * 0.5f, 0.55f);
      text(fg, x, y, s, msg, dim);
   }

   // The inspector's note (what it looked at) shows even with the panel shut.
   const bool statusShown = !g_ui.status.empty() && now_seconds() < g_ui.statusUntil;
   if (statusShown && !g_ui.open) {
      const float s = std::round(px * 0.8f);
      const float tw = text_width(s, g_ui.status.c_str());
      const float x = std::round((g_drawableW - tw) * 0.5f), y = std::round(g_drawableH * 0.62f);
      panel(x - pad, y - pad * 0.5f, x + tw + pad, y + s + pad * 0.5f, 0.7f);
      text(fg, x, y, s, g_ui.status.c_str(), gold);
   }

   if (g_ui.open) {
      const float rowH = px * 1.5f;
      const float labelW = text_width(px, "Light size (soft shadows)") + px * 2.0f;
      const float valueW = text_width(px, "< MetalFX (not on this Mac) >") + px;
      const float w = labelW + valueW + 4 * pad + px * 2.0f;
      // As many rows as fit the window; the list scrolls with the selection.
      const float chrome = rowH * 6.5f + 2 * pad;   // title, more-lines, help, note
      const int fit = std::max(4, int((g_drawableH * 0.94f - chrome) / rowH));
      const std::vector<int> rows = visible_rows();
      const int count = int(rows.size());
      g_ui.row = std::clamp(g_ui.row, 0, count - 1);
      const int shown = std::min<int>(count, fit);
      if (g_ui.row < g_ui.scroll)
         g_ui.scroll = g_ui.row;
      if (g_ui.row >= g_ui.scroll + shown)
         g_ui.scroll = g_ui.row - shown + 1;
      g_ui.scroll = std::clamp(g_ui.scroll, 0, count - shown);
      const float h = rowH * (shown + 6.5f) + 2 * pad;
      const float x0 = std::round((g_drawableW - w) * 0.5f);
      const float y0 = std::round((g_drawableH - h) * 0.5f);
      panel(x0, y0, x0 + w, y0 + h, 0.82f);
      float y = y0 + pad + rowH * 0.25f;
      text(fg, x0 + 2 * pad, y, px, "Ray tracing settings", gold);
      if (shown < count) {
         char where[32];
         snprintf(where, sizeof(where), "%d / %d", g_ui.row + 1, count);
         const float ss = std::round(px * 0.75f);
         text(fg, x0 + w - 2 * pad - text_width(ss, where), y + (px - ss), ss, where, dim);
      }
      y += rowH * 1.25f;
      const float ms = std::round(px * 0.7f);
      if (g_ui.scroll > 0)
         text(fg, x0 + 2 * pad, y, ms, "... more above (Up / Page Up)", dim);
      y += rowH;
      for (int i = g_ui.scroll; i < g_ui.scroll + shown; ++i) {
         const int r = rows[i];
         const bool sel = i == g_ui.row;
         if (sel)
            panel(x0 + pad, y - rowH * 0.18f, x0 + w - pad, y + px + rowH * 0.18f, 0.9f);
         const uint32_t c = sel ? white : r == kRowDev ? gold : dim;
         text(fg, x0 + 2 * pad, y, px, kRowLabels[r], c);
         std::string v = row_value(r);
         if (sel && !row_is_action(r))
            v = "< " + v + " >";
         text(fg, x0 + 2 * pad + labelW, y, px, v.c_str(), sel ? gold : c);
         y += rowH;
      }
      if (g_ui.scroll + shown < count)
         text(fg, x0 + 2 * pad, y, ms, "... more below (Down / Page Down)", dim);
      y += rowH * 1.25f;
      const float s = std::round(px * 0.75f);
      text(fg, x0 + 2 * pad, y, s, "Up/Down: choose  Left/Right: change  Esc: close  Cmd+I: inspect", dim);
      if (statusShown)
         text(fg, x0 + 2 * pad, y + rowH, s, g_ui.status.c_str(), gold);
   }

   upload_2d(0x2ffffff10ull, bg.data(), uint32_t(bg.size()), nullptr, true, g_drawableW,
             g_drawableH, full);
   if (!fg.empty())
      upload_2d(0x2ffffff11ull, fg.data(), uint32_t(fg.size()), kFontName, true, g_drawableW,
                g_drawableH, full);
}

// The eyes getting used to the dark, by what the view shows. When for two
// seconds running more than 70% of it is darker than the eye adaptation's
// darkest exposure takes in ("Darkest exposure": the share of the frame's
// pixels below it, from the path tracer's own luminance histogram,
// rgThiefSeenLight), that limit is let down -- the darker the view, the
// quicker: up to 0.36 stops a second -- until no more than 70% is that dark;
// with less than half of it that dark, it comes back, quickly (in a second or
// two). (It began at half the view, at once: a lit room of dark wood and
// carpet, a moment's look into a corner, was enough.) What is seen loses a
// little colour with it, evenly (the reds going first tinted it purple).
// (A library without the histogram: by the light on the player, as the light
// gem has it.)
struct GemPart;
float gem_value(const float pos[3], std::vector<GemPart> *parts);
std::vector<float> sample_view_light();
void update_dark_adapt(bool sceneDrawn)
{
   static auto s_t = std::chrono::steady_clock::now();
   const auto now = std::chrono::steady_clock::now();
   const float dt = std::min(std::chrono::duration<float>(now - s_t).count(), 0.25f);
   s_t = now;
   // under water: brighter for play, over half a second each way
   {
      // (a script's water, a colour laid over the view, the more: over a pit
      // as dark as The Tarnished Mirror's, the colour was all there was to see)
      const bool scripts = g_scriptWaterAt >= 0 && now_seconds() - g_scriptWaterAt < 0.2;
      const float lift = g_cfg.underwaterLift > 0.0f ? g_cfg.underwaterLift + (scripts ? 1.0f : 0.0f) : 0.0f;
      const float target = (g_underwater || scripts) && g_worldValid ? lift : 0.0f;
      g_underwaterLifted += (target - g_underwaterLifted) * (1.0f - std::exp(-dt / 0.5f));
   }
   if (g_cfg.darkAdapt <= 0 || !g_worldValid) {
      g_darkAdapted = 0.0f;
      return;
   }
   if (!sceneDrawn)
      return;
   const float most = float(g_cfg.darkAdapt);
   // How lit is what the player looks at -- in the game's own light, not the
   // picture's: fifteen lines from the eye over the view to the walls, and
   // the light gem's reckoning of the light at each place they meet (the
   // lamps, their reach and the walls' shadows). The library's measure of
   // the picture could not tell: its histogram starts at the darkest
   // exposure allowed, so a view darker than that read as just that dark,
   // however black (the "Eyes:" log: the view's average pinned at 4.0, the
   // floor, standing in the pitch black). Seven tenths of the view under
   // 0.14 (the light gem's scale: a hidden thief is under about 0.10) for a
   // second: the eyes get used to the dark, at up to 0.8 stops a second,
   // the darker the quicker; seven tenths over 0.24 (a lit corner in sight,
   // a lamp's pool), back, at a stop a second. A small shadow in a lit
   // room: the room around it is in view, lit. (Under 0.08 for 1.5 s it
   // was: most dim views, 0.05 to 0.2 -- nearly too dark to see in, the gem
   // not quite black -- never set it going.)
   static float s_view = 1.0f;   // the 70th of the view's lights, lowest first
   static uint32_t s_viewAt = 0;
   if (g_frameNumber - s_viewAt >= 8 || s_viewAt > g_frameNumber) {
      s_viewAt = g_frameNumber;
      std::vector<float> seen = sample_view_light();
      std::sort(seen.begin(), seen.end());
      s_view = seen[size_t(0.7f * float(seen.size() - 1) + 0.5f)];
   }
   {
      static float s_darkFor = 0.0f;
      s_darkFor = s_view < 0.14f ? s_darkFor + dt : 0.0f;
      float rate = 0.0f;   // stops a second
      if (s_darkFor > 1.0f)
         rate = 0.8f * std::clamp(0.4f + (0.14f - s_view) / 0.14f, 0.0f, 1.0f);
      else if (s_view > 0.24f)
         rate = -1.0f;
      g_darkAdapted = std::clamp(g_darkAdapted + rate * dt, 0.0f, most);
      static uint32_t s_logged = 0;
      if (g_frameNumber - s_logged >= 600 || s_logged > g_frameNumber) {
         s_logged = g_frameNumber;
         fprintf(stderr, "Eyes: the view lit %.2f (seven tenths of it under that; dark under 0.14, lit over 0.24); used to the dark by %.1f stops (up to %.0f)\n",
                 s_view, g_darkAdapted, most);
      }
   }
}

void draw_frame(bool sceneDrawn)
{
   update_dark_adapt(sceneDrawn);
   // (time since start: RTGL1 keeps it as a 32-bit float)
   static const double s_start = now_seconds();
   double current = now_seconds() - s_start;
   // Thief's skies are night skies. RTGL1's default sky colour is a bright
   // grey that lit every outdoor surface like daylight. Linking this struct
   // Under water, the camera's medium absorbs by waterColor per metre
   // (RTGL1 Media.h): the murky 0.22/0.42/0.38 let 1-7% through at 3 m, a
   // black soup. The view under water: to 5% at 28 m (red) to 40 m (green)
   // -- clear, for play -- and the water's own haze (the volume below)
   // where it fades.
   RgFloat3D waterColor = {{0.22f, 0.42f, 0.38f}};
   if (g_underwater) {
      const float reach[3] = {28.0f, 40.0f, 36.0f};
      for (int i = 0; i < 3; ++i)
         waterColor.data[i] = std::pow(0.05f, 1.0f / (reach[i] * g_cfg.underwaterClarity));
   }
   // replaces all of RTGL1's sky defaults, so every field is set.
   // RTGL1 uses its defaults only for a struct that is not linked, so the
   // linked ones repeat its defaults (DrawFrameInfo.h) and change only ours.
   auto refl = RgDrawFrameReflectRefractParams{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_REFLECT_REFRACT_PARAMS,
      .pNext = nullptr,
      .maxReflectRefractDepth = 2,
      .typeOfMediaAroundCamera = g_underwater ? RG_MEDIA_TYPE_WATER : RG_MEDIA_TYPE_VACUUM,
      .indexOfRefractionGlass = 1.52f,
      .indexOfRefractionWater = 1.33f,
      .thinMediaWidth = 0.1f,
      .waterWaveSpeed = 0.4f,
      .waterWaveNormalStrength = 0.6f,
      // Thief's water: a murky green-blue (clearer seen from in it)
      .waterColor = waterColor,
      .acidColor = {{0.0f, 0.66f, 0.55f}},
      .acidDensity = 10.0f,
      .waterWaveTextureDerivativesMultiplier = 1.0f,
      .waterTextureAreaScale = 1.0f,
      .portalNormalTwirl = false,
      .stylizedWaterStrength = 0.0f,
      .stylizedWaterCaustic = 1.5f,
      .stylizedWaterReflMax = 0.75f,
      .stylizedWaterRoughness = 0.10f,
      .stylizedWaterGlow = 0.04f,
      .stylizedWaterVeinRef = 0.1f,
      .stylizedLiquidTint = {{{1 / 255.f, 1 / 255.f, 15 / 255.f}},
                             {{1 / 255.f, 5 / 255.f, 1 / 255.f}},
                             {{9 / 255.f, 3 / 255.f, 1 / 255.f}},
                             {{20 / 255.f, 1 / 255.f, 1 / 255.f}}},
      .stylizedLiquidCrest = {{{0.55f, 0.80f, 1.00f}},
                              {{50 / 255.f, 150 / 255.f, 50 / 255.f}},
                              {{120 / 255.f, 78 / 255.f, 38 / 255.f}},
                              {{1.00f, 0.45f, 0.40f}}},
      .stylizedLiquidRelief = {0.0f, 0.0f, 1.0f, 1.0f},
      .stylizedLiquidFlow = {0.0f, 0.0f, 0.0f, 1.0f},
      .stylizedLiquidRefl = {1.0f, 1.0f, 0.0f, 1.0f},
      .stylizedLiquidRough = {0.0f, 0.0f, 0.80f, 0.0f},
      .liquidNoSplit = 0.0f,
      .stylizedLiquidCaustics = {1.0f, 0.0f, 0.0f, 0.0f},
      .liquidFlowSpeed = 0.5f,
      .liquidFlowScale = 6.0f,
      .liquidFlowAspect = 3.0f,
      .liquidFlowDebug = 0.0f,
      .lavaEmisBoost = 6.0f,
      .lavaFlowStrength = 0.45f,
      .lavaFlowSpeed = 0.03f,
      .lavaFlowScale = 0.12f,
      .lavaFlowPixel = 0.25f,
      .lavaPulse = 0.10f,
      .lavaPulseSpeed = 0.35f,
      .lavaGiBoost = 1.0f,
      .lavaDebug = 0.0f,
      .lavaTint = {{1.0f, 0.55f, 0.30f}},
      .stylizedWaterDebug = 0.0f,
      .stylizedWaterReflMin = 0.1f,
      .waterCausticGain = 1.2f,
      .waterCausticScale = 0.8f,
      .waterCausticSpeed = 0.35f,
      .waterCausticDist = 6.0f,
      .waterCausticRise = 2.0f,
      .waterCausticSlant = 0.6f,
      .waterCausticWallBoost = 4.0f,
   };
   // The mission's fog, in the volume Raze RT's haze uses: one medium
   // between the camera and everything, lit by the lamps it hangs around,
   // its own colour the glow it has unlit. The game's fog is linear, clear
   // at the eye and opaque at its distance; the volume's is exponential, so
   // its density rises along the view (a fifth near, the rest far), which
   // keeps near things clear the way the game's fog does. Its reach is the
   // fog's distance: what lies beyond is fog.
   const bool fogOn = g_cfg.fog > 0 && g_fogDistFt > 0;
   // The fog flat, as the game draws it (unless it is to be lit by the
   // lamps): by depth alone, its colour fading in over the distance --
   // smooth. Lit by every lamp, each of the volume's cells has one light
   // sample a frame, and the fog was a blotchy grain that swarmed as the
   // view moved (Malazar's Tower). It takes the volume: the volumetric
   // option's lamp-lit haze and moon shafts wait outside the fog.
   const bool flatFog = fogOn && !g_cfg.fogLit;
   float volFar = 40.0f, volNear = 0.3f, volFarDens = 0.3f;
   RgFloat3D volAmbient = {{0.004f, 0.005f, 0.008f}};
   if (fogOn) {
      const float D = g_fogDistFt * 0.3048f;
      const float thick = g_cfg.fog == 1 ? 0.5f : g_cfg.fog == 3 ? 1.8f : 1.0f;
      volFar = std::clamp(D, 12.0f, 300.0f);
      // optical depth over the reach (~3 at the fog's distance: 95% fog);
      // the volume puts 0.001 x density in each of its 64 slices
      const float tau = 3.0f * thick * volFar / D;
      volNear = 0.4f * tau / 0.064f;
      volFarDens = 1.6f * tau / 0.064f;
      auto lin = [](float c) {
         c = std::clamp(c / 255.0f, 0.0f, 1.0f);
         return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
      };
      // as bright as the sky it is usually matched to
      for (int i = 0; i < 3; ++i)
         volAmbient.data[i] = lin(g_fogRgb[i]) * g_cfg.sky;
   }
   // Under water: the water itself as a haze, teal, thickening with
   // distance (to 63% at 20 m), so the far side of a pool fades into water,
   // not into black. By depth alone (RTGL1's simple volume): lit by the
   // lamps, its few light samples a pixel were blotches the denoiser smeared
   // across the view.
   const bool waterHaze = g_underwater && g_cfg.underwaterHaze > 0.0f && !fogOn;
   if (flatFog) {
      // the game's fog is opaque at its distance; here 95% (e^-3) at it,
      // the simple volume's density being this x 0.00005 a metre
      const float D = g_fogDistFt * 0.3048f;
      const float thick = g_cfg.fog == 1 ? 0.5f : g_cfg.fog == 3 ? 1.8f : 1.0f;
      volNear = (3.0f * thick / std::max(D, 1.0f)) / 0.00005f;
   }
   // god rays: the haze lit by the moon, where it comes in through the sky
   const bool moonHaze = g_cfg.moonShafts && sky_light_on() && !waterHaze;
   if (moonHaze && !fogOn && !g_cfg.volumetric) {
      // a night's thin haze, enough for a shaft under a window to show
      // (6% scattered over the volume's 40 m), the rest of the view clear
      volNear = volFarDens = 1.0f;
   }
   if (waterHaze) {
      const float perMetre = 1.0f / (20.0f * g_cfg.underwaterClarity);
      volNear = perMetre / 0.00005f;   // (the simple volume's density is this x 0.00005)
      const float teal[3] = {0.012f, 0.032f, 0.030f};
      for (int i = 0; i < 3; ++i)
         volAmbient.data[i] = teal[i] * g_cfg.underwaterHaze;
   }
   // Heat haze (Raze RT 0172, shader 0018): the air over a torch, a brazier,
   // a fire shimmers. The shimmer is the screen's waves effect, turned to
   // this by the shared shaders; where the heat is goes with the smoke puffs,
   // at the end of their list, each marked by a density of -1e6: its middle,
   // and its radius, the height of its column of hot air and its strength in
   // the albedo's place. The fires: the flames' lights (not a candle's).
   static RgFloat4D s_heatPos[RG_MAX_SMOKE_PUFFS], s_heatAlb[RG_MAX_SMOKE_PUFFS], s_heatShape[RG_MAX_SMOKE_PUFFS];
   uint32_t heatCount = 0;
   // the smoke and steam particles' puffs first (smoke_from_sprite), the
   // heat haze's markers after them
   uint32_t smokeCount = 0;
   if (sceneDrawn && !waterHaze)
      merge_smoke_puffs(g_smokePuffs, kSmokeBudget);
   if (sceneDrawn && !waterHaze)
      for (const SmokePuff &p : g_smokePuffs) {
         if (smokeCount >= kSmokeBudget)
            break;
         s_heatPos[smokeCount] = RgFloat4D{{p.pos[0], p.pos[1], p.pos[2], p.radius}};
         s_heatAlb[smokeCount] = RgFloat4D{{p.albedo[0], p.albedo[1], p.albedo[2], p.density}};
         s_heatShape[smokeCount] = RgFloat4D{{p.radius, 0, 0, 0}};
         ++smokeCount;
      }
   {
      static uint32_t s_logFrame = 0, s_most = 0;
      s_most = std::max(s_most, smokeCount);
      if (++s_logFrame % 600 == 0 && (s_most > 0 || g_smokeKeptSprites > 0)) {
         fprintf(stderr, "Smoke: %u puffs this frame (the most lately %u), %u smoke particles left as sprites (too small for the volume, or too far)\n",
                 smokeCount, s_most, g_smokeKeptSprites);
         s_most = 0;
      }
   }
   if (sceneDrawn && g_cfg.heatHaze > 0.0f) {
      const RgFloat3D cam = to_rt(g_camera.pos);
      std::vector<std::pair<float, const PendingLight *>> fires;
      for (const PendingLight &L : g_lastLights) {
         if (!g_flameLights.count(L.id) || L.peak < 20.0f)
            continue;
         auto k = g_lightOwnerKind.find(L.id);
         if (k != g_lightOwnerKind.end() && k->second == 3)
            continue;   // a candle
         const RgFloat3D p = to_rt(L.pos);
         const float dx = p.data[0] - cam.data[0], dy = p.data[1] - cam.data[1], dz = p.data[2] - cam.data[2];
         const float d2 = dx * dx + dy * dy + dz * dz;
         if (d2 < 25.0f * 25.0f)
            fires.push_back({d2, &L});
      }
      std::sort(fires.begin(), fires.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
      for (const auto &f : fires) {
         if (heatCount >= 12)
            break;
         const uint32_t at = smokeCount + heatCount;
         const PendingLight &L = *f.second;
         const RgFloat3D p = to_rt(L.pos);
         // (a little below the light: from the flame's middle)
         s_heatPos[at] = RgFloat4D{{p.data[0], p.data[1], p.data[2] - 0.05f, 0.0f}};
         s_heatAlb[at] = RgFloat4D{{0.16f, 0.9f, std::clamp(L.peak / 90.0f, 0.5f, 1.3f), -1e6f}};
         s_heatShape[at] = RgFloat4D{{0, 0, 0, 0}};
         ++heatCount;
      }
   }
   auto smoke = RgDrawFrameSmokeParams{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_SMOKE_PARAMS,
      .pNext = &refl,
      .puffCount = smokeCount + heatCount,
      .pPuffs = s_heatPos,
      .pAlbedoDensity = s_heatAlb,
      .pShape = s_heatShape,
      // the smoke: lit by every lamp near it (each cell with smoke runs the
      // whole light estimate, the rest of the volume does not), a torch's
      // flame not flooding the smoke right over it, and the room's ambient
      // light in it, as on the walls round it
      .lightNearFade = smokeCount ? 0.4f : 0.0f,
      .illumBlend = smokeCount ? 0.12f : 0.05f,
      .allLights = smokeCount > 0,
      .lightFarFade = smokeCount ? 20.0f : 0.0f,
      .samplesPerCell = smokeCount ? 2u : 1u,
      .maxLight = smokeCount ? 4.0f : 0.0f,
      .debugMode = 0,
      .stylize = 0.0f,
      .stylizeSteps = 4,
      .stylizeGrid = 0.0f,
      .selfAmbient = smokeCount ? 0.8f * ambient_emissive() : 0.0f,
      .tintBias = 0.0f,
      .absorb = 0.0f,
   };
   // Smoke with no haze or fog: the volume on for the smoke alone, clear
   // everywhere else, and shorter (its slices thinner, so smaller puffs
   // are seen) -- smoke beyond it stays the game's sprites.
   const bool otherVolume = g_cfg.volumetric || moonHaze || fogOn || waterHaze;
   const bool smokeOnly = smokeCount > 0 && !otherVolume;
   if (smokeOnly) {
      volFar = kSmokeOnlyFar;
      volNear = volFarDens = 0.0f;
      volAmbient = {{0, 0, 0}};
   }
   {
      const float reach = otherVolume ? volFar : kSmokeOnlyFar;
      g_smokeSlice = reach / 64.0f;
      // (the flat fog has no volume to put smoke in: the smoke stays the
      // game's sprites)
      g_smokeReach = flatFog ? 0.0f : 0.85f * reach;
   }
   // the haze lit throughout by every lamp: the mission's fog, or the
   // volumetric option's "every light"
   const bool lampHaze = (fogOn && !flatFog) || g_cfg.volumetric;
   // ...its cells given three samples of the lamps a frame, not one: the
   // lit fog's grain, seen as the view moves, a good deal finer (the
   // volume's lighting pass about twice its cost); five or seven at the
   // higher qualities. The shaders read the count as 8 x (fog samples - 1)
   // / 2 + smoke samples (RTGL1 holds it to 32).
   if (lampHaze)
      smoke.samplesPerCell += 8u * unsigned(std::clamp(g_cfg.fogQuality, 1, 3));
   auto volumetric = RgDrawFrameVolumetricParams{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_VOLUMETRIC_PARAMS,
      .pNext = &smoke,
      // RTGL1's default is on, with a bright ambient haze: costly, and it
      // greyed Thief's darkness. Optional, lit by the lamps when on.
      .enable = otherVolume || smokeOnly,
      // (lit by the lamps: a longer memory -- its light changes slowly, and
      // one sample a cell a frame is grain)
      .maxHistoryLength = lampHaze ? 16.0f : 8.0f,
      .useSimpleDepthBased = waterHaze || flatFog,
      .volumetricFar = volFar,
      .ambientColor = volAmbient,
      .scaterring = volNear,
      // Forward scattering (the glow toward a light ahead) -- for the moon's
      // shafts, one light from one side. In a haze lit by every lamp, the
      // light each cell is lit by is a different lamp each frame, picked at
      // random, and its direction weighed the cell's (smoothed) light by
      // up to 16x, each frame anew: the haze's light, steady, came out as a
      // swarming blotchy grain as the view moved (Malazar's Tower's fog).
      // Even every way there: the light as smooth as its history makes it.
      .assymetry = lampHaze ? 0.0f : 0.6f,
      .useIlluminationVolume = false,
      .fallbackSourceColor = {{0, 0, 0}},
      .fallbackSourceDirection = {{0, 0, -1}},
      .lightMultiplier = g_cfg.volumetric || moonHaze ? g_cfg.shafts : 1.0f,
      // God rays from the moon alone: the stock volume, one light (the
      // directional one) and one shadow ray a cell -- the cheap way. Every
      // light (or the mission's fog, lit by its lamps) runs each cell's
      // whole light estimate.
      .illuminateFromAllLights = !smokeOnly && !(moonHaze && !g_cfg.volumetric && !fogOn),
      .mediaColor = {{1.0f, 1.0f, 1.0f}},
      .mediaColorFar = {{1.0f, 1.0f, 1.0f}},
      .farScattering = volFarDens,
      .densityCurve = 1.0f,
      .occludeEmission = false,
      // Each pixel reads the volume a random way off (Raze RT's 5 cells, for
      // its smoke and moon shafts): in a haze lit throughout by every lamp
      // that drew a white grain of the cells' differing light, swarming as
      // the view moved (Malazar's Tower's fog) -- 1.5 cells there, the grid's
      // steps still broken, the grain gone
      .ditherRadius = lampHaze ? 1.5f : 5.0f,
      .ditherRadiusZ = 1.0f,
      .spatialBlur = 1.0f,
      // (and the haze's cells right by a lamp, lit by inverse square, the
      // grain's brightest specks: faded out within a metre of it)
      .lightNearFade = lampHaze ? 1.0f : 0.3f,
      // Raze RT's: each light's haze skips the cells behind what is seen
      // (shader 0015 runs only with the gate on), the saving that made
      // volumetric light affordable there
      .depthGate = 1.0f,
      .depthGateBias = 0.0f,
      .depthGateFeather = 1.0f,
      .depthGateTaps = 5,
   };
   const bool lightEvent = g_lightEventFrames > 0;
   if (g_lightEventFrames > 0)
      --g_lightEventFrames;
   int renderW = 0, renderH = 0;
   render_size(renderW, renderH);
   const bool sunPass = sun_shadow_pass(sky_light_on() && g_cfg.sunShadows == 1);
   auto illum = RgDrawFrameIlluminationParams{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_ILLUMINATION_PARAMS,
      .pNext = &volumetric,
      .maxBounceShadows = 2,
      .indirectBounces = (g_cfg.gi == 1 || g_cfg.gi == 3) ? 1u : 2u,
      .indirectLegacyBounceWeight = true,
      // (unread by RTGL1's own shaders: +2 asks RtRaygenDirect for the sky
      // light's shadow rays every other frame, in 8x8 tiles; +4 to read them
      // from the half-size pass -- the moon's 3.4 ms at Reflections in Red's pond)
      // (+4: RtRaygenDirect reads the moon's shadow from the half-size pass)
      .cellWorldSize = 1.0f + (sky_light_on() && g_cfg.sunShadows == 2 ? 2.0f : 0.0f) + (sunPass ? 4.0f : 0.0f),
      // How strongly the denoiser throws away what it has gathered where the
      // lighting changed. It notices a change for one frame only (after that
      // the place is dark and there is nothing to compare); at Blood RT's
      // values that frame removed only part of the old light, and the rest
      // faded at 1% a frame -- a doused torch took seconds to go dark.
      // (Blood RT's values; for the few frames after a light is put out or
      // lit in the game, everything at once, so the torch goes dark at once)
      .directDiffuseSensitivityToChange = (g_cfg.response == 0 && !lightEvent) ? 0.5f : 1.0f,
      .indirectDiffuseSensitivityToChange = lightEvent || g_cfg.response == 2 ? 1.0f : g_cfg.response == 1 ? 0.6f : 0.2f,
      .specularSensitivityToChange = lightEvent || g_cfg.response == 2 ? 1.0f : g_cfg.response == 1 ? 0.8f : 0.3f,
      // The sky as seen, apart from its light, the mission's own sky only (the
      // plain colour stays as it was): rt/bin/shaders storeSky takes it from
      // this field, which nothing else reads (no shader; the Metal backend
      // only copies it), times this.
      .polygonalLightSpotlightFactor = sky_ready() ? std::clamp(g_cfg.skySeen / std::max(g_cfg.sky, 0.05f), 0.01f, 2000.0f) : 1.0f,
      .lightUniqueIdIgnoreFirstPersonViewerShadows = nullptr,
      .enableRrTemporalPrefilter = false,
      .rrFireflyThreshold = 0.0f,
      .rrFireflyMinLum = 0.01f,
      .restirBlueNoise = true,
      .shadowSamples = g_reuseTest == 3 ? 8u : 1u,
      .debugRestirM = 0,
      // the panel's debug view: which part of the lighting is what
      .debugVisibility = g_cfg.debugView == 1 ? 1u : 0u,
      .debugShowFlags = getenv("THIEF_RT_DEBUG_FLAGS") ? uint32_t(atoi(getenv("THIEF_RT_DEBUG_FLAGS")))
                        : g_cfg.debugView == 2 ? 32u : g_cfg.debugView == 3 ? 64u
                        : g_cfg.debugView == 4 ? 128u : g_cfg.debugView == 5 ? 2u : 0u,
      .restirTemporalJitter = g_reuseTest == 2 ? 0.0f : 2.0f,
      .rrSpecularHitDistance = true,
      .directSamples = g_reuseTest == 3 ? 4u : 1u,
      // 0: bounce light traced for half of the pixels each frame
      .indirectSamples = (g_cfg.gi == 0 || g_cfg.gi == 3) ? 0u : 1u,
      // more candidate lights per pixel (no extra rays): Thief has many small lights
      .restirInitialSamples = uint32_t(g_cfg.candidates),
      // (8, RTGL1's: most of the GPU's direct light pass -- 8 ms at a fan
      // mission's castle vista -- is each pixel weighing again what its
      // neighbours chose; 5 by default, with the frame before's reuse)
      .restirSpatialSamples = (g_reuseTest == 1 || g_reuseTest == 2) ? 0u : uint32_t(std::clamp(g_cfg.neighbours, 0, 8)),
      // in pixels: 30 at ~1150 wide (Blood RT's), wider at higher resolutions so
      // neighbours are taken from as far across the surface as there
      .restirSpatialRadius = 30.0f,   // (as Blood RT)
      .restirTemporalMCap = g_reuseTest == 2 ? 1u : 20u,
      .rrGuideMin = 0.01f,
      .rrGuideMode = 1,
      .restirIndirAntilag = 1,
      .rrPreExposure = true,
      .rrPreExposureDebug = false,
      // A light that goes out counts as a change for the denoiser, and the
      // bounce light keeps at most ~1 s of history (RTGL1's own is 256 frames,
      // and it held on to bright bounce on purpose): a doused torch's glow on
      // the walls goes with it instead of lingering for seconds.
      // RTGL1's own (as Blood RT) but for the frames after a light event
      .svgfFpGrad = lightEvent,
      .svgfIndirMaxHist = lightEvent ? 16.0f : 0.0f,
      .svgfIndirAntilag = lightEvent,
   };
   // No surface glossier than 0.7 (Blood RT's rt_min_roughness): a glossy
   // surface's reflection is one noisy sample per pixel, the crawling.
   auto textures = RgDrawFrameTexturesParams{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_TEXTURES_PARAMS,
      .pNext = &illum,
      .dynamicSamplerFilter = RG_SAMPLER_FILTER_LINEAR,
      // RTGL1 samples textures 1-2 mips sharper than the render resolution
      // (the upscaler's guidance: log2(render / output) - 1): the bump maps
      // made from Thief's textures then turn from pixel to pixel and from
      // frame to frame as the view jitters, which the denoiser takes for noise
      // -- the crawl on bumpy, creviced walls. Balanced gives back half a mip,
      // Steady a whole one (the upscaler's sharpening keeps the edges).
      .mipLodBiasOffset = g_cfg.texDetail == 0 ? 0.0f : g_cfg.texDetail == 1 ? 0.5f : 1.0f,
      .normalMapStrength = g_cfg.materials ? g_cfg.bump : 0.0f,
      .emissionMapBoost = 50.0f,   // (as Blood RT)
      .emissionMaxScreenColor = 1.5f,
      .minRoughness = g_cfg.minRoughness,
      .heightMapDepth = g_cfg.materials ? g_cfg.parallax : 0.0f,
      // the material maps' roughness and metal (rt_materials.h): RTGL1's
      // defaults for these leave every surface a plain matte dielectric
      .forceNonMetallic = false,
      .metallicMax = 0.75f,
      .metallicRoughCut = 0.7f,
      .metallicRoughBand = 0.3f,
      .spritePbr = 0.35f,
      .spriteMetallicMax = 0.9f,
      .spriteRoughMin = 0.0f,
      .spriteNormalStrength = 1.0f,
      .worldPbr = g_cfg.materials ? 1.0f : 0.0f,
      .albedoFilterMode = 0,
   };
   // Blood RT's eye adaptation: a dark place is not brightened up to 32 times
   // (RTGL1's own range starts at EV 0), its noise with it
   auto bloom = RgDrawFrameBloomParams{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_BLOOM_PARAMS,
      .pNext = &textures,
      .inputEV = 6.0f,
      .inputThreshold = 16.0f,
      .bloomIntensity = g_cfg.bloom ? 1.0f : -1.0f,   // (negative: the pass is skipped)
      .lensDirtIntensity = 1.0f,
   };
   auto tonemap = RgDrawFrameTonemappingParams{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_TONEMAPPING_PARAMS,
      .pNext = &bloom,
      .disableEyeAdaptation = false,
      // (let down as the eyes get used to the dark: update_dark_adapt)
      // (and opened up more under water, for play)
      .ev100Min = std::max(float(g_cfg.evMin) - g_darkAdapted - g_underwaterLifted, -1.0f - g_underwaterLifted),
      .ev100Max = std::max(float(g_cfg.evMin) + 0.1f, 7.7f),
      .luminanceWhitePoint = 3.0f,
      // night sight: a little less colour, evenly (a sixth gone when fully used to the dark)
      .saturation = {{-0.08f * g_darkAdapted, -0.08f * g_darkAdapted, -0.08f * g_darkAdapted}},
      .crosstalk = {{1.0f, 1.0f, 1.0f / 16.0f}},
      // (more for a display whose blacks are grey -- an LCD: "Deep shadows")
      .contrast = g_cfg.contrast,
      .hdrBrightness = 1.0f,
      .hdrContrast = 0.1f,
      .hdrSaturation = {{0.25f, 0.25f, 0.25f}},
   };
   auto sky = RgDrawFrameSkyParams{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_SKY_PARAMS,
      .pNext = &tonemap,
      // the mission's enhanced sky, once all six faces have been drawn
      .skyType = sky_ready() ? RG_SKY_TYPE_RASTERIZED_GEOMETRY : RG_SKY_TYPE_COLOR,
      .skyColorDefault = {{0.035f, 0.045f, 0.075f}},
      .skyColorMultiplier = g_cfg.sky,
      .skyColorSaturation = 1.0f,
      .skyViewerPosition = {{0, 0, 0}},
      .pSkyCubemapTextureName = nullptr,
      .skyCubemapRotationTransform = {},
      // the moon's light only where its ray reaches the sky (upload_world),
      // and shaded on its own -- a faint light drawn by lot among the lamps
      // won few pixels, its shadows sparse and smeared (RgDrawFrameSkyParams)
      .sunRequireSky = sky_light_on() ? 1.0f : 0.0f,
      .sunLeakDebug = 0.0f,
      // (Raze's shaders read this for their debug views of the lights and
      // their glass reflection cap: kept as it was)
      .sunLeakDebugMul = 1.0f,
      .sunSkyProbeMaxDist = 10000.0f,
      .sunSplit = sky_light_on() ? 1.0f : 0.0f,
   };
   // the heat haze's shimmer (on while there are fires to shimmer over)
   RgPostEffectWaves heatHaze{};
   heatHaze.isActive = heatCount > 0;
   heatHaze.transitionDurationIn = 0.3f;
   heatHaze.transitionDurationOut = 0.3f;
   heatHaze.amplitude = std::clamp(g_cfg.heatHaze, 0.0f, 3.0f);
   heatHaze.speed = 1.0f;
   heatHaze.xMultiplier = 1.0f;
   RgDrawFramePostEffectsParams post{};
   post.sType = RG_STRUCTURE_TYPE_DRAW_FRAME_POST_EFFECTS_PARAMS;
   post.pNext = &sky;
   post.pWaves = heatHaze.amplitude > 0.0f ? &heatHaze : nullptr;
   auto info = RgDrawFrameInfo{
      .sType = RG_STRUCTURE_TYPE_DRAW_FRAME_INFO,
      .pNext = &post,
      .rayLength = 2000.0f,
      .disableRayTracedGeometry = sceneDrawn ? 0u : 1u,
      .disableRasterization = false,
      .presentPrevFrame = false,
      .resetHistory = false,
      .currentTime = current,
   };
   if (!sceneDrawn) {
      // RTGL1 wants a camera every frame
      auto cam = RgCameraInfo{
         .sType = RG_STRUCTURE_TYPE_CAMERA_INFO,
         .pNext = nullptr,
         .flags = 0,
         .position = {{0, 0, 0}},
         .up = {{0, 0, 1}},
         .right = {{0, -1, 0}},
         .fovYRadians = 1.2f,
         .aspect = float(g_drawableW) / float(std::max(g_drawableH, 1)),
         .cameraNear = 0.05f,
         .cameraFar = 1000.0f,
         .pView = nullptr,
      };
      rt.rgUploadCamera(&cam);
   }
   const double t0 = now_seconds();
   RgResult r = rt.rgDrawFrame(&info);
   g_ui.drawSum += now_seconds() - t0;
   if (r != RG_RESULT_SUCCESS) {
      static int warned = 0;
      if (warned++ < 5)
         fprintf(stderr, "RT: rgDrawFrame failed: %s\n",
                 rt.rgUtilGetResultDescription ? rt.rgUtilGetResultDescription(r) : "?");
   }
   g_frameStarted = false;

   if (g_cfg.debug) {
      static double last = 0;
      if (current - last > 2.0) {
         last = current;
         fprintf(stderr, "RT: %u primitives, %u dropped, %u lights, scene %d, world %zu groups\n",
                 g_framePrims, g_frameDropped, g_frameLights, int(sceneDrawn), g_world.size());
      }
   }
}

} // namespace

namespace darkrt {

bool FrameInProgress() { return g_active && g_frameStarted; }

void Present(int drawableWidth, int drawableHeight, bool vsync)
{
   if (!g_active)
      return;
   // (frame generation shows its frame between two by a timed present, which
   // needs the display's sync: without it the presents backed up -- the CPU
   // waited 300-500 ms a frame for a drawable, single-digit frame rates)
   g_vsync = (vsync && g_cfg.vsync) || frame_gen_on();
   g_drawableW = std::max(drawableWidth, 1);
   g_drawableH = std::max(drawableHeight, 1);
   start_frame();
   if (!g_frameStarted) {
      g_overlays.clear();
      return;
   }
   const bool scene = g_cameraUploaded;
   count_frame(scene);
   {
      // (diagnosis: the HUD missing for a frame or two -- its icons blinking)
      static size_t s_n[2] = {0, 0};
      static bool s_scene[2] = {false, false};
      static int s_told = 0;
      // (by triangles: a picture missing may leave the number of draws as it was)
      size_t n = 0;
      for (const Overlay &o : g_overlays)
         n += o.verts.size() / 3;
      if (scene && s_scene[0] && s_scene[1] && s_n[1] >= 12 && s_n[0] * 10 <= s_n[1] * 8 && n * 10 >= s_n[1] * 9 && s_told < 30) {
         ++s_told;
         fprintf(stderr, "RT: the HUD's 2D triangles dipped for a frame: %zu, then %zu, then %zu (frame %u)\n", s_n[1], s_n[0], n,
                 g_frameNumber);
      }
      s_n[1] = s_n[0];
      s_n[0] = n;
      s_scene[1] = s_scene[0];
      s_scene[0] = scene;
   }

   // lgd3d's 2D draws after the main view
   sort_overlay_models(g_overlays);
   uint64_t id = 0x200000000ull;
   g_perf.overlays += g_overlays.size();
   for (Overlay &o : g_overlays) {
      g_perf.overlayTris += o.verts.size() / 3;
      upload_2d(id++, o.verts.data(), uint32_t(o.verts.size()), texture_name(o.texture),
                o.blend != kRenderBackendBlendOpaque || (o.texture && o.texture->hasAlpha),
                o.canvasW, o.canvasH, o.viewport);
   }
   g_overlays.clear();

   if (g_canvas.valid) {
      const Rect &vp = g_canvas.viewport;
      // black around the canvas: the scene is traced across the whole window
      RgPrimitiveVertex bars[24];
      const uint32_t black = pack_color(0, 0, 0, 1);
      const Rect full{0, 0, float(g_drawableW), float(g_drawableH)};
      // in window pixels, projected with the window as the "canvas"
      quad(bars + 0, 0, 0, full.w, vp.y, black);
      quad(bars + 6, 0, vp.y + vp.h, full.w, full.h, black);
      quad(bars + 12, 0, vp.y, vp.x, vp.y + vp.h, black);
      quad(bars + 18, vp.x + vp.w, vp.y, full.w, vp.y + vp.h, black);
      upload_2d(0x2ffffff00ull, bars, 24, nullptr, false, g_drawableW, g_drawableH, full);

      if (g_canvasTex.dirty || !g_canvasTex.provided)
         g_canvasTex.upload();
      RgPrimitiveVertex q[6];
      quad(q, 0, 0, float(g_canvas.width), float(g_canvas.height), pack_color(1, 1, 1, 1));
      upload_2d(0x2ffffff01ull, q, 6, g_canvasTex.provided ? g_canvasTex.name : nullptr,
                g_canvas.scene, g_canvas.width, g_canvas.height, vp);
   }
   if (scene) {
      // the subtitles, the reticle: over the view and its canvas, under the panel
      const double t = now_seconds();
      const Rect full{0, 0, float(g_drawableW), float(g_drawableH)};
      for (int i = 0; i < 4; ++i) {
         HudLayer &l = g_hud[i];
         if (l.touched < 0 || t - l.touched > 0.2 || l.tex.rgba.empty())
            continue;
         if (l.tex.dirty || !l.tex.provided)
            l.tex.upload();
         if (!l.tex.provided)
            continue;
         RgPrimitiveVertex q[6];
         quad(q, l.x, l.y, l.x + l.w, l.y + l.h, pack_color(1, 1, 1, 1));
         upload_2d(0x2ffffff20ull + uint64_t(i), q, 6, l.tex.name, true, g_drawableW, g_drawableH, full);
      }
   }
   draw_ui(scene);
   draw_frame(scene);
   g_canvas.valid = false;
}

void SetScriptWater() { g_scriptWaterAt = now_seconds(); }

void SetHudLayer(int slot, const void *rgba, int pw, int ph, float x, float y, float w, float h,
                 unsigned serial)
{
   if (slot < 0 || slot >= 4)
      return;
   HudLayer &l = g_hud[slot];
   if (!rgba || pw <= 0 || ph <= 0) {
      l.touched = -1.0;
      return;
   }
   l.x = x, l.y = y, l.w = w, l.h = h;
   l.touched = now_seconds();
   if (serial == l.serial && l.tex.width == pw && l.tex.height == ph)
      return;
   l.serial = serial;
   l.tex.width = pw, l.tex.height = ph;
   l.tex.filter = RG_SAMPLER_FILTER_LINEAR;
   l.tex.rgba.assign(static_cast<const uint8_t *>(rgba), static_cast<const uint8_t *>(rgba) + size_t(pw) * ph * 4);
   l.tex.dirty = true;
}

} // namespace darkrt

namespace {

// ---- inspector: what is at the centre of the view, written to logs/ --------

bool ray_triangle(const float o[3], const float d[3], const float *a, const float *b,
                  const float *c, float &t)
{
   const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
   const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
   const float p[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2],
                       d[0] * e2[1] - d[1] * e2[0]};
   const float det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
   if (std::fabs(det) < 1e-9f)
      return false;
   const float inv = 1.0f / det;
   const float s[3] = {o[0] - a[0], o[1] - a[1], o[2] - a[2]};
   const float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * inv;
   if (u < 0 || u > 1)
      return false;
   const float q[3] = {s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2],
                       s[0] * e1[1] - s[1] * e1[0]};
   const float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * inv;
   if (v < 0 || u + v > 1)
      return false;
   t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv;
   return t > 0.01f;
}

std::string logs_dir()
{
   return g_rtDir.empty() ? std::string("logs") : g_rtDir + "/../logs";
}

// The texture as seen by the ray tracer, as a PPM and its alpha as a PGM.
void dump_texture(const RtTexture *t, const std::string &base)
{
   if (!t || t->rgba.empty())
      return;
   FILE *f = fopen((base + ".ppm").c_str(), "wb");
   FILE *a = fopen((base + "-alpha.pgm").c_str(), "wb");
   if (f) fprintf(f, "P6\n%d %d\n255\n", t->width, t->height);
   if (a) fprintf(a, "P5\n%d %d\n255\n", t->width, t->height);
   for (size_t i = 0; i < size_t(t->width) * t->height; ++i) {
      if (f) fwrite(&t->rgba[i * 4], 1, 3, f);
      if (a) fwrite(&t->rgba[i * 4 + 3], 1, 1, a);
   }
   if (f) fclose(f);
   if (a) fclose(a);
}

// the light gem's light, light by light (RenderRTPointLighting; the inspector)
struct GemPart { uint32_t id; float value, dist; int blocked; };
constexpr uint32_t kGemSunId = 0xfffffff0u;   // (the mission's sun, in a GemPart)
float gem_value(const float pos[3], std::vector<GemPart> *parts);
float g_gemPos[3] = {0, 0, 0};
bool g_gemPosValid = false;

void inspect_view()
{
   ends_wait();
   const RgFloat3D o3 = to_rt(g_camera.pos);
   const float o[3] = {o3.data[0], o3.data[1], o3.data[2]};
   float d[3] = {g_camera.fwd[0], g_camera.fwd[1], g_camera.fwd[2]};
   const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
   for (float &x : d)
      x /= std::max(len, 1e-6f);

   float best = 1e30f;
   uint32_t bestObj = 0;
   size_t bestPrim = 0, bestGroup = SIZE_MAX;
   for (const auto &e : g_objects) {
      // (not Garrett's body double, nor what it holds: the camera is in it)
      if (e.first && (e.first == g_viewerObj || e.first == g_viewerItem))
         continue;
      for (size_t i = 0; i < e.second.prims.size(); ++i) {
         const auto &v = e.second.prims[i].verts;
         for (size_t k = 0; k + 2 < v.size(); k += 3) {
            float t;
            if (ray_triangle(o, d, v[k].position, v[k + 1].position, v[k + 2].position, t) &&
                t < best) {
               best = t, bestObj = e.first, bestPrim = i, bestGroup = SIZE_MAX;
            }
         }
      }
   }
   for (size_t g = 0; g < g_world.size(); ++g) {
      const WorldGroup &w = g_world[g];
      for (size_t k = 0; k + 2 < w.indices.size(); k += 3) {
         float t;
         if (ray_triangle(o, d, w.verts[w.indices[k]].position, w.verts[w.indices[k + 1]].position,
                          w.verts[w.indices[k + 2]].position, t) &&
             t < best) {
            best = t, bestObj = 0, bestGroup = g;
         }
      }
   }

   static int n = 0;
   ++n;
   const std::string dir = logs_dir();
   mkdir(dir.c_str(), 0755);
   FILE *log = fopen((dir + "/rt-inspect.txt").c_str(), "a");
   auto out = [&](const char *fmt, ...) {
      char buf[512];
      va_list ap;
      va_start(ap, fmt);
      vsnprintf(buf, sizeof(buf), fmt, ap);
      va_end(ap);
      fputs(buf, stderr);
      if (log)
         fputs(buf, log);
   };
   out("\n=== RT inspect #%d: camera (%.2f %.2f %.2f) m, looking (%.3f %.3f %.3f)\n", n, o[0], o[1],
       o[2], d[0], d[1], d[2]);
   {
      // every triangle of the models within 10 m of the camera, as given to
      // the path tracer: two of these from different places show whether the
      // shadow-casting geometry changes with where you stand
      char gpath[64];
      snprintf(gpath, sizeof(gpath), "/inspect-%d-geometry.txt", n);
      if (FILE *g = fopen((dir + gpath).c_str(), "w")) {
         fprintf(g, "camera %.3f %.3f %.3f frame %u\n", o[0], o[1], o[2], g_frameNumber);
         for (const auto &e : g_objects) {
            const CachedObject &c = e.second;
            const float dx = c.center[0] - o[0], dy = c.center[1] - o[1], dz = c.center[2] - o[2];
            if (dx * dx + dy * dy + dz * dz > 100.0f)
               continue;
            char name[128];
            RenderRTGameObjectName(e.first, name, sizeof(name));
            fprintf(g, "object %u \"%s\" drawn %u whole %d pass %d\n", e.first, name, c.frame,
                    int(c.whole), int(c.passLight));
            for (const CapturedPrim &p : c.prims) {
               if (p.sprite)
                  continue;
               for (size_t t = 0; t + 2 < p.verts.size(); t += 3) {
                  fprintf(g, "%c", (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) ? 'S'
                                   : (p.flags & RG_MESH_PRIMITIVE_NO_SHADOW) ? 'N' : 'V');
                  for (int k = 0; k < 3; ++k)
                     fprintf(g, " %.3f %.3f %.3f", p.verts[t + k].position[0],
                             p.verts[t + k].position[1], p.verts[t + k].position[2]);
                  fprintf(g, " %s\n", p.texture.c_str());
               }
            }
         }
         fclose(g);
      }
   }
   char what[160];
   if (best >= 1e29f) {
      out("nothing hit\n");
      snprintf(what, sizeof(what), "Inspect: nothing at the centre");
   } else if (bestObj) {
      char name[128];
      RenderRTGameObjectName(bestObj, name, sizeof(name));
      const CachedObject &c = g_objects[bestObj];
      out("object %u \"%s\" at %.2f m: %zu primitives, whole %d, drawn frame %u (now %u); "
          "its glowing parts at %.2f of their glow (its light now / at its brightest)%s\n",
          bestObj, name, best, c.prims.size(), int(c.whole), c.frame, g_frameNumber, c.glowGiven,
          c.highlightGiven > 0.0f ? "; highlit by the game (in reach and usable: the whole model lit up)" : "");
      for (size_t i = 0; i < c.prims.size() && i < 64; ++i) {
         const CapturedPrim &p = c.prims[i];
         const RtTexture *t = (p.tex && p.tex->serial == p.texSerial) ? p.tex : nullptr;
         out("  %s[%zu] %zu verts, texture \"%s\" %dx%d%s%s, flags 0x%x, emissive %.2f, blend %d, "
             "alphatest %d, sprite %d, game colour %.2f %.2f %.2f a %.2f\n",
             i == bestPrim ? "*" : " ", i, p.verts.size(), p.texture.c_str(), t ? t->width : 0,
             t ? t->height : 0, t && t->white ? " white" : "", t && t->hasAlpha ? " alpha" : "",
             unsigned(p.flags), p.emissive, p.blend, int(p.alphaTest), int(p.sprite),
             p.avgColor[0], p.avgColor[1], p.avgColor[2], p.avgColor[3]);
         if (i == bestPrim && t) {
            char base[64];
            snprintf(base, sizeof(base), "/inspect-%d-%s", n, t->name);
            dump_texture(t, dir + base);
            out("    texture saved as logs%s.ppm\n", base);
         }
      }
      snprintf(what, sizeof(what), "Inspect: %s (object %u) logged", name, bestObj);
      {
         // its faces as the game tests them, the next few times it is drawn
         // (thief.log: "RT inspect: object ..."), captured again for it
         g_mdDebugObj = int(bestObj);
         g_mdDebugLeft = 600;
         g_objects.erase(bestObj);
      }
   } else {
      const WorldGroup &w = g_world[bestGroup];
      auto found = g_worldTextures.find(w.textureId);
      const RtTexture *t = found == g_worldTextures.end() ? nullptr : found->second;
      out("world surface at %.2f m: texture id %d, flags 0x%x, texture %s %dx%d%s\n", best,
          w.textureId, w.flags, t ? t->name : "-", t ? t->width : 0, t ? t->height : 0,
          t && t->hasAlpha ? " alpha" : "");
      if (t) {
         char base[64];
         snprintf(base, sizeof(base), "/inspect-%d-%s", n, t->name);
         dump_texture(t, dir + base);
         out("    texture saved as logs%s.ppm\n", base);
      }
      snprintf(what, sizeof(what), "Inspect: world texture %d logged", w.textureId);
      if (g_cfg.testMirror) {
         const bool on = !g_mirrorTextures.count(w.textureId);
         if (on)
            g_mirrorTextures.insert(w.textureId);
         else
            g_mirrorTextures.erase(w.textureId);
         mirror_world_regive(w.textureId);
         out("test mirror: world texture %d %s\n", w.textureId, on ? "made a mirror" : "back as it was");
         snprintf(what, sizeof(what), "Test mirror: world texture %d %s", w.textureId,
                  on ? "is a mirror" : "back as it was");
      }
   }
   auto list_models = [&](const float *at, float radius, const char *title) {
      out("%s:\n", title);
      for (const auto &e : g_objects) {
         const CachedObject &c = e.second;
         const float dx = c.center[0] - at[0], dy = c.center[1] - at[1], dz = c.center[2] - at[2];
         if (dx * dx + dy * dy + dz * dz > radius * radius)
            continue;
         size_t tris = 0, shadowTris = 0;
         unsigned allFlags = 0;
         for (const CapturedPrim &p : c.prims) {
            allFlags |= unsigned(p.flags);
            tris += p.verts.size() / 3;
            if (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY)
               shadowTris += p.verts.size() / 3;
         }
         char name[128];
         RenderRTGameObjectName(e.first, name, sizeof(name));
         out("  object %u \"%s\": %zu triangles (%zu shadow-only) in %zu primitives, whole %d, "
             "drawn frame %u (now %u), posed %d, flags 0x%x%s\n",
             e.first, name, tris, shadowTris, c.prims.size(), int(c.whole), c.frame, g_frameNumber,
             int(c.posed), allFlags,
             c.passLight ? (c.flameInside && g_cfg.torchShadows ? ", lets its flame's light out round it (the rest casts shadows)"
                                                                : ", lets its light out")
                         : "");
      }
   };
   if (best < 1e29f) {
      // what lights and shadows the point: the lights given to the path
      // tracer last frame near it, and the models near it
      const float hit[3] = {o[0] + d[0] * best, o[1] + d[1] * best, o[2] + d[2] * best};
      out("hit point (%.2f %.2f %.2f) m; lights traced last frame within 12 m (of %u in the mission):\n",
          hit[0], hit[1], hit[2], g_lightsTotal);
      for (const PendingLight &L : g_lastLights) {
         const RgFloat3D p = to_rt(L.pos);
         const float dx = p.data[0] - hit[0], dy = p.data[1] - hit[1], dz = p.data[2] - hit[2];
         const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
         if (dist > 12.0f)
            continue;
         char fixed[96] = "";
         for (const auto &f : g_lightFixes)
            if ((f.first >> 40) == L.id && f.second.done) {
               const float m = std::sqrt(f.second.offset[0] * f.second.offset[0] +
                                         f.second.offset[1] * f.second.offset[1] +
                                         f.second.offset[2] * f.second.offset[2]);
               snprintf(fixed, sizeof(fixed), "; %.0f cm from the nearest wall%s", f.second.before * 100,
                        m > 0.001f ? "" : " (left there)");
               if (m > 0.001f)
                  snprintf(fixed + strlen(fixed), sizeof(fixed) - strlen(fixed), ", moved out %.0f cm",
                           m * 100);
            }
         out("  light %u at (%.2f %.2f %.2f), %.2f m away: rgb %.0f %.0f %.0f, radius %.1f ft, "
             "%s inner %.3f outer %.3f dir (%.2f %.2f %.2f)%s\n",
             L.id, p.data[0], p.data[1], p.data[2], dist, L.rgb[0], L.rgb[1], L.rgb[2], L.radius,
             L.inner >= 0 ? "spot" : "point", L.inner, L.outer, L.dir[0], L.dir[1], L.dir[2], fixed);
         {
            const auto g = g_lightGiven.find(L.id);
            if (g != g_lightGiven.end())
               out("    traced as a %s of %.0f lumens, %.2f m across%s%s%s\n", g->second.sphere ? "sphere" : "spot",
                   g->second.lumens, 2.0f * g->second.radius, g->second.fixture ? "; a lamp's (fixture)" : "",
                   g->second.flame ? ", a flame's" : "", g->second.lampSpot ? ", its spot made a sphere falling off as the game's" : "");
         }
         char anim[256];
         if (L.id < 0x10000u && ObjAnimLightDescribe(int(L.id), anim, sizeof(anim)))
            out("    %s\n", anim);
         else if (L.id < 0x10000u)
            out("    (no anim light drives it: a static light)\n");
      }
      // and the ones near it that were NOT traced, with why
      for (const PendingLight &L : g_lastOffered) {
         const RgFloat3D p = to_rt(L.pos);
         const float dx = p.data[0] - hit[0], dy = p.data[1] - hit[1], dz = p.data[2] - hit[2];
         const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
         if (dist > 12.0f)
            continue;
         bool traced = false;
         for (const PendingLight &T : g_lastLights)
            traced = traced || T.id == L.id;
         if (!traced)
            out("  NOT traced: light %u at (%.2f %.2f %.2f), %.2f m away: rgb %.0f %.0f %.0f, %s\n",
                L.id, p.data[0], p.data[1], p.data[2], dist, L.rgb[0], L.rgb[1], L.rgb[2],
                L.reaches ? "not among the nearest" : "behind walls (level's lists)");
      }
      for (const PendingLight &L : g_lastDim) {
         const RgFloat3D p = to_rt(L.pos);
         const float dx = p.data[0] - hit[0], dy = p.data[1] - hit[1], dz = p.data[2] - hit[2];
         const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
         if (dist <= 12.0f)
            out("  OFF: light %u at (%.2f %.2f %.2f), %.2f m away: brightness %.2f %.2f %.2f\n",
                L.id, p.data[0], p.data[1], p.data[2], dist, L.rgb[0], L.rgb[1], L.rgb[2]);
      }
      list_models(hit, 4.0f, "models within 4 m of the hit point");
   }
   {
      const RgFloat3D cam = to_rt(g_camera.pos);
      list_models(cam.data, 8.0f, "models within 8 m of the camera");
   }
   {
      // the game's own view of what is near: objects the ray tracer may not
      // have (a creature never drawn, an object not loaded)
      out("the game's objects within 8 m of the camera:\n");
      struct Sink { FILE *log; };
      Sink sink{log};
      RenderRTGameDescribeNearby(g_camera.pos, 8.0f / 0.3048f, [](const char *text, void *ctx) {
         fputs(text, stderr);
         if (FILE *f = static_cast<Sink *>(ctx)->log)
            fputs(text, f);
      }, &sink);
   }
   out("model draws so far that captured nothing: %u; drawn only in pieces (the whole model kept): %u\n",
       g_emptyCaptures, g_pieceCaptures);
   // the models hit by earlier inspections: where they are now, if anywhere
   static std::vector<uint32_t> s_inspected;
   if (bestObj && std::find(s_inspected.begin(), s_inspected.end(), bestObj) == s_inspected.end())
      s_inspected.push_back(bestObj);
   if (s_inspected.size() > 8)
      s_inspected.erase(s_inspected.begin());
   for (uint32_t id : s_inspected) {
      char name[128];
      RenderRTGameObjectName(id, name, sizeof(name));
      auto it = g_objects.find(id);
      if (it == g_objects.end()) {
         out("earlier inspected object %u \"%s\": not known to the ray tracer now\n", id, name);
         continue;
      }
      const CachedObject &c = it->second;
      size_t tris = 0, shadow = 0;
      for (const CapturedPrim &p : c.prims) {
         tris += p.verts.size() / 3;
         if (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY)
            shadow += p.verts.size() / 3;
      }
      out("earlier inspected object %u \"%s\": at (%.2f %.2f %.2f), %zu triangles (%zu shadow-only) in %zu "
          "primitives, whole %d, drawn frame %u, given frame %u (now %u)\n",
          id, name, c.center[0], c.center[1], c.center[2], tris, shadow, c.prims.size(), int(c.whole),
          c.frame, c.givenFrame, g_frameNumber);
   }
   if (!g_droppedObjects.empty()) {
      out("models recently dropped (not drawn by the game and moved or gone):\n");
      for (const DroppedObject &d : g_droppedObjects) {
         char name[128];
         RenderRTGameObjectName(d.obj, name, sizeof(name));
         out("  object %u \"%s\" at frame %u (now %u): %s\n", d.obj, name, d.frame, g_frameNumber,
             d.why);
      }
   }
   if (g_gemPosValid) {
      // what lights the player for the light gem and the guards (when the
      // path tracer decides it): each light's share, and where it is
      std::vector<GemPart> parts;
      const float v = gem_value(g_gemPos, &parts);
      std::sort(parts.begin(), parts.end(), [](const GemPart &a, const GemPart &b) { return a.value > b.value; });
      out("light gem: %.1f from the lights (the game's own: %.1f; %s decides)\n", v, g_noteOriginal,
          g_cfg.rtDetection ? "the path tracer's" : "the game's");
      const RgFloat3D me = to_rt(g_gemPos);
      for (size_t i = 0; i < parts.size() && i < 8; ++i) {
         const GemPart &p = parts[i];
         if (p.id == kGemSunId) {
            out("  the mission's sun (moon): %.1f, %d of 9 lines to the sky in shadow\n", p.value, p.blocked);
            continue;
         }
         const PendingLight *L = nullptr;
         for (const PendingLight &x : g_lastLights)
            if (x.id == p.id) {
               L = &x;
               break;
            }
         char owner[128] = "";
         if (p.id < 0x10000u)
            if (const int o = ObjAnimLightOwner(int(p.id)))
               RenderRTGameObjectName(uint32_t(o), owner, sizeof(owner));
         const RgFloat3D lp = L ? to_rt(L->pos) : me;
         out("  light %u%s%s%s: %.1f, %.1f m away at (%.2f %.2f %.2f), %d of 9 lines to it in shadow (walls or solid objects)%s\n", p.id,
             owner[0] ? " (" : "", owner, owner[0] ? ")" : "", p.value, p.dist, lp.data[0], lp.data[1], lp.data[2],
             p.blocked, L && L->inner >= 0.0f ? ", a spot" : "");
      }
   }
   if (log)
      fclose(log);
   g_ui.status = std::string(what) + " to logs/rt-inspect.txt";
   g_ui.statusUntil = now_seconds() + 8.0;
}

} // namespace

namespace darkrt {

// The game stands still while the ray tracer's panel is open (its time
// stops, as the game's own menus stop it): guards walked on and could kill
// you while you were changing a setting.
void panel_pause(bool open)
{
   static bool s_paused = false;
   static int s_was = 1;
   if (open && !s_paused && g_inScene) {
      s_was = IsSimTimePassing();
      SetSimTimePassing(0);
      s_paused = true;
   } else if (!open && s_paused) {
      SetSimTimePassing(s_was);
      s_paused = false;
   }
}

// The panel's rows for the Remastered's option pages (a "Thief RT" page of
// them): the rows shown, their names and values, a step either way (saved).
int PanelRowCount()
{
   return int(visible_rows().size());
}

const char *PanelRowLabel(int i)
{
   const std::vector<int> rows = visible_rows();
   return i >= 0 && i < int(rows.size()) ? kRowLabels[rows[size_t(i)]] : "";
}

const char *PanelRowValue(int i)
{
   static std::string text;
   const std::vector<int> rows = visible_rows();
   if (i < 0 || i >= int(rows.size()))
      return "";
   text = row_is_action(rows[size_t(i)]) && rows[size_t(i)] != kRowDev ? std::string("Choose") : row_value(rows[size_t(i)]);
   return text.c_str();
}

void PanelRowChange(int i, int dir)
{
   const std::vector<int> rows = visible_rows();
   if (i < 0 || i >= int(rows.size()))
      return;
   change_row(rows[size_t(i)], dir);
   save_settings();
}

bool HandleKey(int scancode, int mods, bool down, bool repeat)
{
   if (!g_active)
      return false;
   const bool toggle = scancode == SDL_SCANCODE_F10 ||
                       (scancode == SDL_SCANCODE_COMMA && (mods & KMOD_GUI));
   if (toggle) {
      if (down && !repeat) {
         g_ui.open = !g_ui.open;
         panel_pause(g_ui.open);
         g_ui.hintUntil = 0;
      }
      return true;
   }
   // Cmd+I: inspect what is at the centre of the view without the panel
   // (which covers the centre) being open.
   if (scancode == SDL_SCANCODE_I && (mods & KMOD_GUI)) {
      if (down && !repeat)
         inspect_view();
      return true;
   }
   if (!g_ui.open || !down)
      return false;   // key releases always reach the game: no stuck keys
   const std::vector<int> rows = visible_rows();
   const int count = int(rows.size());
   g_ui.row = std::clamp(g_ui.row, 0, count - 1);
   switch (scancode) {
   case SDL_SCANCODE_ESCAPE:
      if (!repeat) {
         g_ui.open = false;
         panel_pause(false);
      }
      break;
   case SDL_SCANCODE_UP: g_ui.row = (g_ui.row + count - 1) % count; break;
   case SDL_SCANCODE_DOWN: g_ui.row = (g_ui.row + 1) % count; break;
   case SDL_SCANCODE_PAGEUP: g_ui.row = std::max(g_ui.row - 10, 0); break;
   case SDL_SCANCODE_PAGEDOWN: g_ui.row = std::min(g_ui.row + 10, count - 1); break;
   case SDL_SCANCODE_HOME: g_ui.row = 0; break;
   case SDL_SCANCODE_END: g_ui.row = count - 1; break;
   case SDL_SCANCODE_LEFT: change_row(rows[g_ui.row], -1); break;
   case SDL_SCANCODE_RIGHT:
   case SDL_SCANCODE_RETURN:
   case SDL_SCANCODE_SPACE: change_row(rows[g_ui.row], 1); break;
   default: break;
   }
   return true;   // the game doesn't see keys pressed while the panel is open
}

bool MovieFrame(const void *rgba, int width, int height, int rowBytes, const Rect &viewport,
                int drawableWidth, int drawableHeight)
{
   if (!g_active || !rgba || width <= 0 || height <= 0)
      return false;
   g_drawableW = std::max(drawableWidth, 1);
   g_drawableH = std::max(drawableHeight, 1);
   start_frame();
   if (!g_frameStarted)
      return false;
   FrameTexture &t = g_movieTex;
   t.width = width;
   t.height = height;
   t.rgba.resize(size_t(width) * height * 4);
   for (int y = 0; y < height; ++y)
      memcpy(t.rgba.data() + size_t(y) * width * 4,
             static_cast<const uint8_t *>(rgba) + size_t(y) * rowBytes, size_t(width) * 4);
   t.upload();
   RgPrimitiveVertex q[6];
   quad(q, 0, 0, float(width), float(height), pack_color(1, 1, 1, 1));
   upload_2d(0x2fffffe00ull, q, 6, t.provided ? t.name : nullptr, false, width, height, viewport);
   g_overlays.clear();
   draw_frame(false);
   return true;
}

} // namespace darkrt

// ============================================================================
// How lit the player is, by the path tracer's lights: for the light gem and
// the guards' eyes (the game's own estimate is its baked lighting, which the
// ray-traced picture does not match). The lights as given to the path tracer
// this frame, their brightness falling off as RTGL1's do, each one shadowed
// or not by rays from the player's body to it against the level's walls (a
// tree of boxes over their triangles) and the models given this frame. No
// bounce light. Scaled so a light 3 m away counts as in the game.

namespace {

struct Bvh {
   struct Node {
      float mn[3], mx[3];
      int left = -1, right = -1, start = 0, count = 0;
   };
   std::vector<Node> nodes;
   std::vector<float> tris;   // 9 floats each
   std::vector<int> order;
   uint32_t serial = ~0u;

   void build(std::vector<float> &&t)
   {
      tris = std::move(t);
      const int n = int(tris.size() / 9);
      order.resize(size_t(n));
      for (int i = 0; i < n; ++i)
         order[size_t(i)] = i;
      nodes.clear();
      nodes.reserve(size_t(n) * 2 / 4 + 8);
      if (n)
         split(0, n);
   }
   int split(int start, int count)
   {
      const int id = int(nodes.size());
      nodes.emplace_back();
      Node nd;
      for (int k = 0; k < 3; ++k) {
         nd.mn[k] = 1e30f;
         nd.mx[k] = -1e30f;
      }
      float cmn[3] = {1e30f, 1e30f, 1e30f}, cmx[3] = {-1e30f, -1e30f, -1e30f};
      for (int i = start; i < start + count; ++i) {
         const float *t = &tris[size_t(order[size_t(i)]) * 9];
         for (int k = 0; k < 3; ++k) {
            const float c = (t[k] + t[3 + k] + t[6 + k]) / 3.0f;
            cmn[k] = std::min(cmn[k], c);
            cmx[k] = std::max(cmx[k], c);
            for (int v = 0; v < 3; ++v) {
               nd.mn[k] = std::min(nd.mn[k], t[v * 3 + k]);
               nd.mx[k] = std::max(nd.mx[k], t[v * 3 + k]);
            }
         }
      }
      if (count <= 6) {
         nd.start = start;
         nd.count = count;
         nodes[size_t(id)] = nd;
         return id;
      }
      int axis = 0;
      for (int k = 1; k < 3; ++k)
         if (cmx[k] - cmn[k] > cmx[axis] - cmn[axis])
            axis = k;
      const int mid = start + count / 2;
      std::nth_element(order.begin() + start, order.begin() + mid, order.begin() + start + count,
                       [this, axis](int a, int b) {
                          const float *x = &tris[size_t(a) * 9], *y = &tris[size_t(b) * 9];
                          return x[axis] + x[3 + axis] + x[6 + axis] < y[axis] + y[3 + axis] + y[6 + axis];
                       });
      nodes[size_t(id)] = nd;
      const int l = split(start, mid - start);
      const int r = split(mid, start + count - mid);
      nodes[size_t(id)].left = l;
      nodes[size_t(id)].right = r;
      return id;
   }
   // the nearest thing between o and o + d * len: its distance (or false)
   bool nearest(const float o[3], const float d[3], float len, float &at) const
   {
      if (nodes.empty())
         return false;
      float inv[3];
      for (int k = 0; k < 3; ++k)
         inv[k] = std::fabs(d[k]) > 1e-9f ? 1.0f / d[k] : 1e30f;
      int stack[96], sp = 0;
      stack[sp++] = 0;
      float best = len;
      bool found = false;
      while (sp) {
         const Node &nd = nodes[size_t(stack[--sp])];
         float t0 = 0.0f, t1 = best;
         bool miss = false;
         for (int k = 0; k < 3 && !miss; ++k) {
            float a = (nd.mn[k] - o[k]) * inv[k], b = (nd.mx[k] - o[k]) * inv[k];
            if (a > b)
               std::swap(a, b);
            t0 = std::max(t0, a);
            t1 = std::min(t1, b);
            miss = t0 > t1;
         }
         if (miss)
            continue;
         if (nd.left < 0) {
            for (int i = nd.start; i < nd.start + nd.count; ++i) {
               const float *t = &tris[size_t(order[size_t(i)]) * 9];
               float hit;
               if (ray_triangle(o, d, t, t + 3, t + 6, hit) && hit < best) {
                  best = hit;
                  found = true;
               }
            }
         } else if (sp + 2 <= 96) {
            stack[sp++] = nd.left;
            stack[sp++] = nd.right;
         }
      }
      at = best;
      return found;
   }
   // anything between o and o + d * len?
   bool blocked(const float o[3], const float d[3], float len) const
   {
      if (nodes.empty())
         return false;
      float inv[3];
      for (int k = 0; k < 3; ++k)
         inv[k] = std::fabs(d[k]) > 1e-9f ? 1.0f / d[k] : 1e30f;
      int stack[96], sp = 0;
      stack[sp++] = 0;
      while (sp) {
         const Node &nd = nodes[size_t(stack[--sp])];
         float t0 = 0.0f, t1 = len;
         bool miss = false;
         for (int k = 0; k < 3 && !miss; ++k) {
            float a = (nd.mn[k] - o[k]) * inv[k], b = (nd.mx[k] - o[k]) * inv[k];
            if (a > b)
               std::swap(a, b);
            t0 = std::max(t0, a);
            t1 = std::min(t1, b);
            miss = t0 > t1;
         }
         if (miss)
            continue;
         if (nd.left < 0) {
            for (int i = nd.start; i < nd.start + nd.count; ++i) {
               const float *t = &tris[size_t(order[size_t(i)]) * 9];
               float hit;
               if (ray_triangle(o, d, t, t + 3, t + 6, hit) && hit < len)
                  return true;
            }
         } else if (sp + 2 <= 96) {
            stack[sp++] = nd.left;
            stack[sp++] = nd.right;
         }
      }
      return false;
   }
};

Bvh g_worldBvh;

void ensure_world_bvh()
{
   if (g_worldBvh.serial == g_worldSerial && g_worldValid)
      return;
   std::vector<float> t;
   for (const WorldGroup &g : g_world) {
      // (see-through or not there for light: sky, water, grates)
      if (g.flags & (kRenderRTWorldSky | kRenderRTWorldWater | kRenderRTWorldTransparent))
         continue;
      for (size_t k = 0; k + 2 < g.indices.size(); k += 3)
         for (int v = 0; v < 3; ++v)
            for (int j = 0; j < 3; ++j)
               t.push_back(g.verts[g.indices[k + v]].position[j]);
   }
   g_worldBvh.build(std::move(t));
   g_worldBvh.serial = g_worldSerial;
}

// anything given this frame between a and b (metres)?
bool segment_blocked(const float a[3], const float b[3])
{
   float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
   const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
   if (len < 1e-4f)
      return false;
   for (float &x : d)
      x /= len;
   // stop short of the light: its own lamp's glass and fittings are round it
   const float reach = std::max(0.0f, len - 0.12f);
   if (g_worldBvh.blocked(a, d, reach))
      return true;
   ends_wait();
   float smn[3], smx[3];
   for (int k = 0; k < 3; ++k) {
      smn[k] = std::min(a[k], b[k]);
      smx[k] = std::max(a[k], b[k]);
   }
   for (const auto &e : g_objects) {
      const CachedObject &c = e.second;
      // (not Garrett's own body: it would shade his own light gem)
      if (c.givenFrame + 1 < g_frameNumber || c.passLight || (e.first && (e.first == g_viewerObj || e.first == g_viewerItem)))
         continue;
      bool overlap = true;
      for (int k = 0; k < 3 && overlap; ++k)
         overlap = c.bmin[k] <= smx[k] && c.bmax[k] >= smn[k];
      if (!overlap)
         continue;
      for (const CapturedPrim &p : c.prims) {
         if (p.sprite || (p.flags & (RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_NO_SHADOW)))
            continue;
         for (size_t t = 0; t + 2 < p.verts.size(); t += 3) {
            float hit;
            if (ray_triangle(a, d, p.verts[t].position, p.verts[t + 1].position, p.verts[t + 2].position,
                             hit) &&
                hit < reach)
               return true;
         }
      }
   }
   return false;
}

} // namespace

// ============================================================================
// render_rt.h: called by the engine

extern "C" {

int RenderRTActive(void) { return g_active ? 1 : 0; }

// A test script's setting ("key=value", as in the settings file; "trace=N":
// the library's tracing test N): for this run, not saved.
void RenderRTTestSet(const char *setting)
{
   int test;
   if (sscanf(setting, "trace=%d", &test) == 1) {
      set_trace_test(test);
      return;
   }
   std::string line = std::string(setting) + "\n";
   if (FILE *f = tmpfile()) {   // (no fmemopen on Windows)
      fputs(line.c_str(), f);
      rewind(f);
      int version = 2;
      read_settings(f, version);
      fclose(f);
   }
}
int RenderRTLogDetail(void) { return g_active && rt_log_detail() ? 1 : 0; }

// (with frame generation the limit is of the frames shown: half of them drawn)
int RenderRTTakeSkipMission(void)
{
   const bool skip = g_skipMission;
   g_skipMission = false;
   return skip ? 1 : 0;
}

int RenderRTFrameCap(void) { return g_active ? (frame_gen_on() ? std::max(30, g_cfg.frameCap / 2) : g_cfg.frameCap) : 0; }

int RenderRTDetectionWanted(void) { return g_active && g_cfg.rtDetection && g_frameNumber > 2 ? 1 : 0; }

static std::chrono::steady_clock::time_point s_prepStart, s_prepMark;
static int s_prepDepth = 0;
void RenderRTPrepBegin(void)
{
   if (s_prepDepth++ == 0)
      s_prepMark = s_prepStart = std::chrono::steady_clock::now();
}
void RenderRTPrepMark(int part)
{
   if (s_prepDepth <= 0 || part < 0 || part >= 8)
      return;
   const auto now = std::chrono::steady_clock::now();
   g_capParts.prep[part] += std::chrono::duration<double>(now - s_prepMark).count();
   s_prepMark = now;
}
void RenderRTPrepEnd(void)
{
   if (s_prepDepth > 0 && --s_prepDepth == 0)
      g_ui.prepSum += std::chrono::duration<double>(std::chrono::steady_clock::now() - s_prepStart).count();
}

} // extern "C"
namespace {
float lightRadius(const PendingLight &L);   // (below)
float light_gain(const PendingLight &L);    // (below)
// The light gem's light at the places the view's fifteen lines from the eye
// meet the walls (update_dark_adapt); none met: the player's own.
std::vector<float> sample_view_light()
{
   ensure_world_bvh();
   const RgFloat3D o3 = to_rt(g_camera.pos);
   const float o[3] = {o3.data[0], o3.data[1], o3.data[2]};
   std::vector<float> seen;
   for (int iy = -1; iy <= 1; ++iy)
      for (int ix = -2; ix <= 2; ++ix) {
         float d[3];
         for (int k = 0; k < 3; ++k)
            d[k] = g_camera.fwd[k] + g_camera.left[k] * (0.3f * ix) + g_camera.up[k] * (0.35f * iy);
         const float n = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
         if (n < 1e-6f)
            continue;
         for (float &x : d)
            x /= n;
         float t;
         if (!g_worldBvh.nearest(o, d, 30.0f, t))
            continue;
         const float back = std::max(t - 0.3f, 0.0f);
         float at[3];
         for (int k = 0; k < 3; ++k)
            at[k] = (o[k] + d[k] * back) / kMetersPerUnit;
         seen.push_back(gem_value(at, nullptr) * g_cfg.gemScale);
      }
   if (seen.empty())
      seen.push_back(gem_value(g_camera.pos, nullptr) * g_cfg.gemScale);
   return seen;
}

// The light gem's light at a point: the lights given to the path tracer last
// frame, each as RTGL1 spreads it (a sphere, a spot's cone), at the player's
// legs, middle and head, shadowed by the world's walls (parts: light by light)
float gem_value(const float pos[3], std::vector<GemPart> *parts)
{
   // The game's own reckoning (objlight.c compute_object_lighting: each
   // light's brightness over its distance in feet, to the edge of its reach,
   // through its spotlight's cone, at the player's place), so the light gem
   // and the guards go by what the mission was made for; with the path
   // tracer's shadows -- walls and solid models (crates, doors) between the
   // light and the player's legs, middle and head -- instead of the game's
   // baked ones. (RTGL1's own falloff, 1/distance squared, read half as lit
   // again at 4 m from a lamp and twice as lit under it.)
   ensure_world_bvh();
   const float offs[3] = {-1.6f, 0.0f, 1.3f};   // feet
   float body[3][3];
   for (int i = 0; i < 3; ++i) {
      const float q[3] = {pos[0], pos[1], pos[2] + offs[i]};
      const RgFloat3D r = to_rt(q);
      memcpy(body[i], r.data, sizeof(body[i]));
   }
   // Nine lines to the light, not three to its centre: the legs, middle and
   // head, each at the body's left, middle and right, to places spread over
   // the light's size (as RTGL1 casts its soft shadows). Three, all or
   // nothing, made the light gem jump at a shadow's edge where the screen
   // shows a soft one -- a step out from behind a curtain, or a light seen
   // through the bars of a fence, the gem going from dark to lit at once.
   constexpr int kRays = 9;
   float total = 0.0f;
   for (const PendingLight &L : g_lastLights) {
      if (L.peak <= 0.5f || L.id >= kWindowLightIds)
         continue;
      const float dx = pos[0] - L.pos[0], dy = pos[1] - L.pos[1], dz = pos[2] - L.pos[2];
      const float dFt = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (L.radius > 0.0f && dFt > L.radius)
         continue;
      float scale = 1.0f;
      if (L.inner > -0.999f) {
         // (portal_evaluate_spotlight)
         const float dl = std::sqrt(L.dir[0] * L.dir[0] + L.dir[1] * L.dir[1] + L.dir[2] * L.dir[2]);
         const float dot = (dFt > 1e-4f && dl > 1e-6f)
                              ? (dx * L.dir[0] + dy * L.dir[1] + dz * L.dir[2]) / (dFt * dl) : 1.0f;
         scale = dot >= L.inner ? 1.0f : dot <= L.outer ? 0.0f : (dot - L.outer) / std::max(L.inner - L.outer, 1e-6f);
      }
      const float bright = std::sqrt(L.rgb[0] * L.rgb[0] + L.rgb[1] * L.rgb[1] + L.rgb[2] * L.rgb[2]) / 32.0f;
      float full = scale * bright / std::max(dFt, 0.5f);
      // The game's light falls as 1/distance, the traced light -- what is
      // on screen -- as 1/distance squared: near a light they agree, further
      // off the game's still lit the player well where the screen showed
      // the light all but gone (a fill light round a corner 5 m off, the
      // gem at 0.3 in a corridor that looked black). Past the distance they
      // part (gem_match_ft, 10 ft for a light of the level's strength;
      // further for one the path tracer gives more, a lamp or a chandelier,
      // nearer for a flame's) the gem follows the traced light.
      if (g_cfg.gemMatch > 0.0f) {
         const float reachFt = g_cfg.gemMatch * light_gain(L);
         if (dFt > reachFt)
            full *= reachFt / dFt;
      }
      if (full < 0.002f)
         continue;
      const RgFloat3D lp = to_rt(L.pos);
      // across the line to the light: u level, v the other way
      float w[3] = {lp.data[0] - body[1][0], lp.data[1] - body[1][1], lp.data[2] - body[1][2]};
      const float wl = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
      for (float &x : w)
         x /= std::max(wl, 1e-4f);
      float u[3] = {-w[1], w[0], 0.0f};
      float ul = std::sqrt(u[0] * u[0] + u[1] * u[1]);
      if (ul < 1e-3f)
         u[0] = 1.0f, u[1] = 0.0f, ul = 1.0f;
      u[0] /= ul, u[1] /= ul;
      const float v[3] = {w[1] * u[2] - w[2] * u[1], w[2] * u[0] - w[0] * u[2],
                          w[0] * u[1] - w[1] * u[0]};
      const float size = lightRadius(L);
      int blocked = 0;
      for (int k = 0; k < kRays; ++k) {
         const int h = k / 3, side = k % 3 - 1;
         float a[3], b[3];
         // a turn of the golden angle for each: spread evenly over the light
         const float ang = 2.39996f * float(k), rad = size * std::sqrt((float(k) + 0.5f) / kRays);
         for (int c = 0; c < 3; ++c) {
            a[c] = body[h][c] + u[c] * 0.2f * float(side);
            b[c] = lp.data[c] + (u[c] * std::cos(ang) + v[c] * std::sin(ang)) * rad;
         }
         if (segment_blocked(a, b))
            ++blocked;
      }
      const float got = full * float(kRays - blocked) / float(kRays);
      total += got;
      if (parts)
         parts->push_back({L.id, got, dFt * 0.3048f, blocked});
   }
   // A Thief 2 mission's sun (or moon: Reflections in Red's), where the
   // player stands open to the sky in its direction: as bright for the gem as
   // the path tracer shows it -- its light on a wall facing it against a
   // lamp's 3 m off (the calibration above: a light of the level's strength
   // 3 m away counts as in the game). Left out, the gem stayed dark in the
   // moonlit courtyards the screen showed lit (lit 8, game 14). (The game's
   // own reckoning, its brightness over 125 ft, gave a moon of 128 a gem of
   // 1.4: lit as by a lamp at arm's length, all over the outdoors.)
   if (g_sun.on && g_cfg.sun > 0.0f && g_sun.bright > 0.0f) {
      // (upload_moon: its intensity, as lux on a face square to it; a sphere
      // light's, flux / distance^2; the gem's 1/distance in feet)
      const float lux = std::min(0.2f * g_sun.bright, 60.0f) * g_cfg.sun;
      const float peak = std::max({g_sun.rgb[0], g_sun.rgb[1], g_sun.rgb[2], 1e-3f});
      const float mag = std::sqrt(g_sun.rgb[0] * g_sun.rgb[0] + g_sun.rgb[1] * g_sun.rgb[1] +
                                  g_sun.rgb[2] * g_sun.rgb[2]) / peak;
      // a lamp of peak P at 3 m: flux 4P, so 4P/9 lux; the gem P*mag/32/9.84
      const float full = lux * mag * 9.0f / (4.0f * 32.0f * 9.843f);
      const float *d = g_sun.to;
      float u[3] = {-d[1], d[0], 0.0f};
      float ul = std::sqrt(u[0] * u[0] + u[1] * u[1]);
      if (ul < 1e-3f)
         u[0] = 1.0f, u[1] = 0.0f, ul = 1.0f;
      u[0] /= ul, u[1] /= ul;
      int blocked = 0;
      for (int k = 0; k < 9; ++k) {
         const int h = k / 3, side = k % 3 - 1;
         float a[3], b[3];
         for (int c = 0; c < 3; ++c) {
            a[c] = body[h][c] + u[c] * 0.2f * float(side);
            b[c] = a[c] + d[c] * 12.0f;
         }
         // the walls and roofs all the way out; solid objects near (a
         // tree, an awning, a cart), by segment_blocked's own test
         if (g_worldBvh.blocked(a, d, 400.0f) || segment_blocked(a, b))
            ++blocked;
      }
      const float got = full * float(9 - blocked) / 9.0f;
      total += got;
      if (parts)
         parts->push_back({kGemSunId, got, 0.0f, blocked});
   }
   return total;
}

// A smoke or steam particle's sprite, taken as a puff of volumetric smoke
// instead (true: it is, and the sprite is not drawn). Grey, soft, alpha
// blended particles only: a glow (added light), a flame, water (drops,
// bubbles, splashes), sparks, leaves and the like stay sprites.
struct SmokeTexture {
   bool smoke = false;
   float rgb[3] = {1, 1, 1};   // its colour on average where it is seen, 0..1
   float centreAlpha = 1.0f;   // how opaque its middle is
};

bool smoke_from_sprite(RtTexture *tex, const char *name, const sRenderBackendVertex *v,
                       const CapturedPrim &prim, int count)
{
   if (g_cfg.smoke <= 0.0f || !tex || !name || count < 3 || g_underwater ||
       g_blend == kRenderBackendBlendAdd || tex->width < 4 || tex->height < 4)
      return false;
   texture_mean(*tex);
   static std::unordered_map<uint32_t, SmokeTexture> s_known;
   auto it = s_known.find(tex->pixelHash);
   if (it == s_known.end()) {
      SmokeTexture st;
      std::string id = std::string(tex->name) + " " + tex->source;
      for (char &ch : id)
         ch = char(tolower((unsigned char)ch));
      static const char *const kNot[] = {
         "bubbl", "rain", "drop", "drip", "leaf", "leav", "spark", "blood", "splash", "snow",
         "star", "fly", "bug", "water", "glow", "flare", "halo", "fire", "flame", "ember",
         "coin", "gem", "magic", "beam", "bolt", "zap", "elec", "light", "lamp", "candl",
      };
      const char *why = nullptr;
      for (const char *w : kNot)
         if (id.find(w) != std::string::npos) {
            why = w;
            break;
         }
      // its colour where it is seen, and how opaque its middle is (a soft
      // round puff: opaque in the middle, clear at the edges)
      double sum[3] = {0, 0, 0}, wsum = 0, mid = 0, midN = 0, edge = 0, edgeN = 0;
      const int W = tex->width, H = tex->height;
      for (int y = 0; y < H; ++y)
         for (int x = 0; x < W; ++x) {
            const uint8_t *px = &tex->rgba[size_t(y * W + x) * 4];
            const double a = px[3] / 255.0;
            for (int k = 0; k < 3; ++k)
               sum[k] += px[k] / 255.0 * a;
            wsum += a;
            const double dx = (x + 0.5) / W - 0.5, dy = (y + 0.5) / H - 0.5;
            const double r2 = dx * dx + dy * dy;
            if (r2 < 0.15 * 0.15) {
               mid += a;
               ++midN;
            } else if (r2 > 0.45 * 0.45) {
               edge += a;
               ++edgeN;
            }
         }
      for (int k = 0; k < 3; ++k)
         st.rgb[k] = wsum > 0 ? float(sum[k] / wsum) : 1.0f;
      st.centreAlpha = midN > 0 ? float(mid / midN) : 1.0f;
      const float edgeAlpha = edgeN > 0 ? float(edge / edgeN) : 0.0f;
      const float hi = std::max({st.rgb[0], st.rgb[1], st.rgb[2]});
      const float lo = std::min({st.rgb[0], st.rgb[1], st.rgb[2]});
      if (!why && edgeAlpha > 0.35f)
         why = "not soft: a picture, not a puff";
      else if (!why && st.centreAlpha < 0.05f)
         why = "clear in the middle (a ring)";
      else if (!why && hi > 0.05f && hi - lo > 0.4f * hi && !g_spriteGas)
         why = "coloured";   // (a gas cloud's: smoke of its colour)
      st.smoke = !why;
      fprintf(stderr, "Smoke: %s (%s): %s%s (colour %.2f %.2f %.2f, middle %.0f%% opaque, edge %.0f%%)\n",
              tex->name, tex->source.c_str(), st.smoke ? "volumetric smoke" : "stays a sprite: ",
              why ? why : "", st.rgb[0], st.rgb[1], st.rgb[2], st.centreAlpha * 100.0f, edgeAlpha * 100.0f);
      it = s_known.emplace(tex->pixelHash, st).first;
   }
   const SmokeTexture &st = it->second;
   if (!st.smoke)
      return false;
   // its tint (the particle's colour) over the picture's: grey, or not smoke
   float c[4] = {0, 0, 0, 0};
   for (int i = 0; i < count; ++i) {
      c[0] += v[i].r / count;
      c[1] += v[i].g / count;
      c[2] += v[i].b / count;
      c[3] += v[i].a / count;
   }
   float alb[3];
   for (int k = 0; k < 3; ++k)
      alb[k] = std::clamp(c[k] * st.rgb[k], 0.02f, 0.95f);
   {
      const float hi = std::max({alb[0], alb[1], alb[2]}), lo = std::min({alb[0], alb[1], alb[2]});
      if (hi > 0.05f && hi - lo > 0.45f * hi && !g_spriteGas)
         return false;
   }
   // where it is and how big: the quad's middle, and its half width (the
   // picture's soft puff fills most of it)
   float m[3] = {0, 0, 0};
   for (const RgPrimitiveVertex &d : prim.verts)
      for (int k = 0; k < 3; ++k)
         m[k] += d.position[k] / float(prim.verts.size());
   float far2 = 0;
   for (const RgPrimitiveVertex &d : prim.verts) {
      const float dx = d.position[0] - m[0], dy = d.position[1] - m[1], dz = d.position[2] - m[2];
      far2 = std::max(far2, dx * dx + dy * dy + dz * dz);
   }
   const float r = 0.8f * std::sqrt(far2) * 0.7071f;
   const RgFloat3D cam = to_rt(g_camera.pos);
   const float dx = m[0] - cam.data[0], dy = m[1] - cam.data[1], dz = m[2] - cam.data[2];
   const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
   // the volume samples each slice once at its middle: a puff thinner than a
   // slice would flicker in and out, so it is widened to most of one (and
   // thinned to match); one that would have to grow too much stays a sprite,
   // as does one beyond the volume, or past the budget
   const float rVol = std::max(r, 0.6f * g_smokeSlice);
   if (r < 0.03f || rVol > 2.5f * r || dist + r > g_smokeReach || dist < 0.2f ||
       g_smokePuffs.size() >= 4096) {
      ++g_smokeKeptSprites;
      return false;
   }
   // as opaque through its middle as the sprite was (its middle's alpha,
   // times the particle's own, fading as it dies), at the density setting
   const float a = std::clamp(c[3] * st.centreAlpha, 0.0f, 0.95f);
   const float tau = -std::log(1.0f - a) * g_cfg.smoke;
   if (tau < 0.003f)
      return true;   // faded to nothing: nothing to draw either way
   // the volume adds 0.001 x density of optical depth per slice it samples,
   // and a ray through the middle of (1-t^2)^2 meets 16/15 of its diameter's
   // half in slices
   SmokePuff p;
   memcpy(p.pos, m, sizeof(p.pos));
   p.radius = rVol;
   memcpy(p.albedo, alb, sizeof(alb));
   p.density = tau * g_smokeSlice / (0.001f * (16.0f / 15.0f) * rVol);
   g_smokePuffs.push_back(p);
   return true;
}

// Garrett's shadow and reflection (the setting): a figure of him -- head,
// shoulders, body, arms and legs -- from the floor under the camera to just
// over its eyes, turned as the view turns, lower when he crouches, its legs
// and arms swinging as he walks. Given as RTGL1's first-person viewer:
// the camera never sees it, his shadow and his reflection do. (Thief
// Gold's own player model is a box -- "playbox" -- with a face on it: a
// block of a shadow, and a dark square on the floor under him.)
void upload_player_body()
{
   static float s_phase = 0.0f, s_swing = 0.0f, s_last[2] = {0, 0};
   static uint32_t s_lastFrame = 0;
   // his body double drawn this frame (a thief of the game's, walking):
   // that is him. One not drawn this frame goes.
   if (g_viewerObj && g_viewerFrame != g_frameNumber) {
      static int s_told = 0;
      if (s_told++ < 40)
         fprintf(stderr, "RT: Garrett's body double not drawn in frame %u (last %u) -- gone from the scene\n",
                 g_frameNumber, g_viewerFrame);
      g_objects.erase(g_viewerObj);
      g_viewerObj = 0;
   }
   if (g_viewerItem && g_viewerItemFrame != g_frameNumber) {
      g_objects.erase(g_viewerItem);
      g_viewerItem = 0;
   }
   if (g_viewerObj || !g_cfg.playerBody || g_underwater)
      return;
   ensure_world_bvh();
   const RgFloat3D cam = to_rt(g_camera.pos);
   const float down[3] = {0, 0, -1};
   float t;
   if (!g_worldBvh.nearest(cam.data, down, 2.5f, t))
      return;   // (no floor under him: on a rope, falling)
   const float floorZ = cam.data[2] - t;
   const float H = std::clamp(t + 0.1f, 0.7f, 1.95f);
   // facing: the view, level
   float f[2] = {g_camera.fwd[0], g_camera.fwd[1]};
   float fl = std::sqrt(f[0] * f[0] + f[1] * f[1]);
   if (fl < 1e-4f)
      f[0] = 1, f[1] = 0, fl = 1;
   f[0] /= fl, f[1] /= fl;
   const float l[2] = {-f[1], f[0]};
   // walking: the legs swing a stride (0.7 m) a half swing, as far as he
   // goes, more as he goes faster; still, they settle
   {
      const float dx = cam.data[0] - s_last[0], dy = cam.data[1] - s_last[1];
      const float moved = std::sqrt(dx * dx + dy * dy);
      s_last[0] = cam.data[0], s_last[1] = cam.data[1];
      const bool fresh = g_frameNumber != s_lastFrame + 1 || moved > 1.0f;
      s_lastFrame = g_frameNumber;
      if (!fresh) {
         s_phase += moved / 0.7f * 3.14159265f;
         const float want = std::clamp(moved * 60.0f / 3.0f, 0.0f, 1.0f) * 0.5f;
         s_swing += (want - s_swing) * 0.15f;
      }
   }
   const float swing = s_swing * std::sin(s_phase);
   const float base[3] = {cam.data[0] - f[0] * 0.08f, cam.data[1] - f[1] * 0.08f, floorZ};
   auto at = [&](float side, float ahead, float up, float out[3]) {
      out[0] = base[0] + l[0] * side + f[0] * ahead;
      out[1] = base[1] + l[1] * side + f[1] * ahead;
      out[2] = base[2] + up;
   };
   std::vector<RgPrimitiveVertex> v;
   const uint32_t colour = pack_color(0.07f, 0.06f, 0.05f, 1.0f);
   auto tri = [&](const float *a, const float *b, const float *c) {
      for (const float *p : {a, b, c}) {
         RgPrimitiveVertex q{};
         memcpy(q.position, p, sizeof(q.position));
         q.color = colour;
         v.push_back(q);
      }
   };
   // a capsule from a to b, radius r: eight sides, a point at each end
   auto capsule = [&](const float a[3], const float b[3], float r) {
      float ax[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
      const float len = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
      if (len < 1e-4f)
         ax[0] = 0, ax[1] = 0, ax[2] = 1;
      else
         for (float &x : ax)
            x /= len;
      float u[3] = {std::fabs(ax[2]) < 0.9f ? 0.0f : 1.0f, 0.0f, std::fabs(ax[2]) < 0.9f ? 1.0f : 0.0f};
      float p[3] = {ax[1] * u[2] - ax[2] * u[1], ax[2] * u[0] - ax[0] * u[2], ax[0] * u[1] - ax[1] * u[0]};
      float pl = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
      for (float &x : p)
         x /= pl;
      const float q[3] = {ax[1] * p[2] - ax[2] * p[1], ax[2] * p[0] - ax[0] * p[2], ax[0] * p[1] - ax[1] * p[0]};
      float ra[8][3], rb[8][3];
      for (int i = 0; i < 8; ++i) {
         const float an = float(i) * 0.785398f, cs = std::cos(an) * r, sn = std::sin(an) * r;
         for (int k = 0; k < 3; ++k) {
            ra[i][k] = a[k] + p[k] * cs + q[k] * sn;
            rb[i][k] = b[k] + p[k] * cs + q[k] * sn;
         }
      }
      const float ea[3] = {a[0] - ax[0] * r, a[1] - ax[1] * r, a[2] - ax[2] * r};
      const float eb[3] = {b[0] + ax[0] * r, b[1] + ax[1] * r, b[2] + ax[2] * r};
      for (int i = 0; i < 8; ++i) {
         const int j = (i + 1) % 8;
         tri(ra[i], rb[i], rb[j]);
         tri(ra[i], rb[j], ra[j]);
         tri(ea, ra[j], ra[i]);
         tri(eb, rb[i], rb[j]);
      }
   };
   float a[3], b[3];
   // head
   at(0, 0, H - 0.12f, a);
   at(0, 0, H - 0.10f, b);
   capsule(a, b, 0.105f);
   // body: two side by side, shoulders to hips
   const float shoulder = H * 0.81f, hip = H * 0.50f;
   for (float s : {-0.08f, 0.08f}) {
      at(s, 0, shoulder, a);
      at(s * 0.8f, 0, hip + 0.05f, b);
      capsule(a, b, 0.11f);
   }
   // legs, swinging opposite; shorter crouching is the lower H
   const float leg = hip - 0.05f;
   for (int side = 0; side < 2; ++side) {
      const float s = side ? 0.09f : -0.09f, ang = side ? swing : -swing;
      at(s, 0, hip, a);
      at(s, leg * std::sin(ang), hip - leg * std::cos(ang), b);
      capsule(a, b, 0.075f);
   }
   // arms, against the legs
   const float arm = H * 0.36f;
   for (int side = 0; side < 2; ++side) {
      const float s = side ? 0.22f : -0.22f, ang = (side ? -swing : swing) * 0.7f;
      at(s, 0, shoulder - 0.03f, a);
      at(s * 1.05f, arm * std::sin(ang), shoulder - 0.03f - arm * std::cos(ang), b);
      capsule(a, b, 0.05f);
   }
   auto prim = RgMeshPrimitiveInfo{
      .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_INFO,
      .pNext = nullptr,
      .flags = RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_FORCE_EXACT_NORMALS) |
               (g_cfg.playerLegs ? 0u : RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_SHADOW_ONLY)),
      .primitiveIndexInMesh = 0,
      .pVertices = v.data(),
      .vertexCount = uint32_t(v.size()),
      .pIndices = nullptr,
      .indexCount = 0,
      .pTextureName = nullptr,
      .textureFrame = 0,
      .color = pack_color(1, 1, 1, 1),
      .emissive = ambient_emissive(),
      .classicLight = 1.0f,
      .emissiveGi = 0.0f,
   };
   g_uploadViewer = true;
   upload(0x600000000ull, prim);
   g_uploadViewer = false;
}

} // namespace
extern "C" {

int RenderRTPointLighting(const float pos[3], float *value)
{
   if (!g_active || !value)
      return 0;
   struct PrepScope {
      PrepScope() { RenderRTPrepBegin(); }
      ~PrepScope() { RenderRTPrepEnd(); }
   } prepScope;
   // asked many times a frame (each guard): once
   static uint32_t s_frame = 0;
   static float s_pos[3] = {1e30f, 0, 0}, s_value = 0;
   if (s_frame == g_frameNumber && pos[0] == s_pos[0] && pos[1] == s_pos[1] && pos[2] == s_pos[2]) {
      *value = s_value;
      return 1;
   }
   float total = gem_value(pos, nullptr) * g_cfg.gemScale;
   {
      // (diagnosis: the gem's light swinging up and down many times a second
      // -- the gem blinking -- in the log, with the lights that make it)
      static float s_hist[48];
      static double s_histT[48];
      static int s_histN = 0, s_told = 0;
      static double s_lastTold = -10.0;
      const double t = now_seconds();
      s_hist[s_histN % 48] = total;
      s_histT[s_histN % 48] = t;
      ++s_histN;
      int turns = 0, dirPrev = 0;
      float lo = 1e9f, hi = -1e9f;
      for (int i = std::max(0, s_histN - 48) + 1; i < s_histN; ++i) {
         if (t - s_histT[i % 48] > 1.5)
            continue;
         const float d = s_hist[i % 48] - s_hist[(i - 1) % 48];
         lo = std::min(lo, s_hist[i % 48]);
         hi = std::max(hi, s_hist[i % 48]);
         if (std::fabs(d) < 0.05f)
            continue;
         const int dir = d > 0 ? 1 : -1;
         if (dirPrev && dir != dirPrev)
            ++turns;
         dirPrev = dir;
      }
      if (turns >= 4 && hi - lo > 0.15f && s_told < 20 && t - s_lastTold > 3.0) {
         ++s_told;
         s_lastTold = t;
         std::vector<GemPart> parts;
         gem_value(pos, &parts);
         fprintf(stderr, "RT: light gem swinging: %d turns in 1.5 s between %.2f and %.2f (frame %u); its lights:", turns, lo, hi, g_frameNumber);
         for (const GemPart &gp : parts)
            fprintf(stderr, " %u=%.2f@%.1fm%s", gp.id, gp.value, gp.dist, gp.blocked ? "(shadowed)" : "");
         fprintf(stderr, "\n");
      }
   }
   {
      // eased over a moment (about a fifth of a second either way), as the
      // eye takes in a change of light: stepping out of a shadow lights the
      // gem quickly but not in a single frame. A jump of place (a load, a
      // teleport) or a long pause takes the new value at once.
      static float s_eased = -1.0f;
      static float s_easedAt[3] = {0, 0, 0};
      static auto s_t = std::chrono::steady_clock::now();
      const auto now = std::chrono::steady_clock::now();
      const float dt = std::chrono::duration<float>(now - s_t).count();
      s_t = now;
      const float dx = pos[0] - s_easedAt[0], dy = pos[1] - s_easedAt[1], dz = pos[2] - s_easedAt[2];
      memcpy(s_easedAt, pos, sizeof(s_easedAt));
      if (s_eased < 0.0f || dt > 0.5f || dx * dx + dy * dy + dz * dz > 100.0f || g_cfg.gemEase <= 0.0f)
         s_eased = total;
      else
         s_eased += (total - s_eased) * std::min(1.0f, dt / g_cfg.gemEase);
      total = s_eased;
   }
   memcpy(g_gemPos, pos, sizeof(g_gemPos));
   g_gemPosValid = true;
   s_frame = g_frameNumber;
   memcpy(s_pos, pos, sizeof(s_pos));
   s_value = total;
   *value = total;
   return 1;
}

void RenderRTNoteLighting(float original, float traced)
{
   g_noteOriginal = original;
   g_noteTraced = traced;
   g_noteFrame = g_frameNumber;
}

void RenderRTSceneBegin(const float pos[3], const float fwd[3], const float left[3],
                        const float up[3], float zoom, int width, int height)
{
   if (!g_active)
      return;
   start_frame();
   if (!g_frameStarted)
      return;
   ends_wait();   // (a scene begun and never ended)
   memcpy(g_camera.pos, pos, sizeof(g_camera.pos));
   g_smokePuffs.clear();
   g_smokeKeptSprites = 0;
   memcpy(g_camera.fwd, fwd, sizeof(g_camera.fwd));
   memcpy(g_camera.left, left, sizeof(g_camera.left));
   memcpy(g_camera.up, up, sizeof(g_camera.up));
   g_camera.zoom = zoom > 0 ? zoom : 1.0f;
   g_camera.width = std::max(width, 1);
   g_camera.height = std::max(height, 1);

   // r3d: zoom 1 is 90 degrees across the canvas width, square pixels. The
   // scene is traced over the whole window with the same vertical field of
   // view; outside the game's viewport it is covered by the black bars.
   const double tanHalfX = 1.0 / g_camera.zoom;
   const double tanHalfY = tanHalfX * double(g_camera.height) / double(g_camera.width);
   const float fovY = float(2.0 * std::atan(tanHalfY));
   const float s = g_cfg.flip ? 1.0f : -1.0f;
   auto cam = RgCameraInfo{
      .sType = RG_STRUCTURE_TYPE_CAMERA_INFO,
      .pNext = nullptr,
      .flags = 0,
      .position = to_rt(pos),
      .up = {{up[0], up[1], up[2]}},
      .right = {{s * left[0], s * left[1], s * left[2]}},
      .fovYRadians = fovY,
      .aspect = float(g_drawableW) / float(std::max(g_drawableH, 1)),
      .cameraNear = 0.03f,
      .cameraFar = 2000.0f,
      .pView = nullptr,
   };
   if (getenv("DARK_TEST_CAMERA_LOG") && g_frameNumber % 120 == 0)
      fprintf(stderr, "RT: camera at (%.2f %.2f %.2f) fwd (%.3f %.3f %.3f) left (%.3f %.3f %.3f) up (%.3f %.3f %.3f) "
              "zoom %.3f canvas %dx%d fovY %.1f deg aspect %.3f drawable %dx%d\n",
              pos[0], pos[1], pos[2], fwd[0], fwd[1], fwd[2], left[0], left[1], left[2], up[0], up[1], up[2],
              zoom, width, height, fovY * 57.29578f, cam.aspect, g_drawableW, g_drawableH);
   g_cameraUploaded = rt.rgUploadCamera(&cam) == RG_RESULT_SUCCESS;
   g_inScene = g_cameraUploaded;
   g_suppress = true;
   g_RenderRTCaptureVertices = 0;
}

// the CPU time the ray tracer's own capture takes (for the frame counter)
struct CaptureTimer {
   std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
   ~CaptureTimer()
   {
      g_ui.captureSum += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
   }
};

void RenderRTSceneEnd(void)
{
   if (!g_active || !g_inScene)
      return;
   {
      // (testing: DARK_TEST_INSPECT=n -- the inspector's look at the centre
      // of the view on the scene's nth frame, as its key does; and
      // DARK_TEST_MD_OBJECT=id: that object's faces as the game tests them)
      static int s_scenes = 0, s_inspectAt = -1;
      if (s_inspectAt < 0) {
         const char *at = getenv("DARK_TEST_INSPECT");
         s_inspectAt = at ? atoi(at) : 0;
         const char *obj = getenv("DARK_TEST_MD_OBJECT");
         if (obj) {
            g_mdDebugObj = atoi(obj);
            g_mdDebugLeft = 2000;
         }
      }
      if (s_inspectAt > 0 && ++s_scenes == s_inspectAt)
         inspect_view();
   }
   CaptureTimer timer;
   {
      PartTimer t(g_capParts.lights);
      flush_lights();
   }
   {
      PartTimer t(g_capParts.world);
      upload_world();
   }
   {
      PartTimer t(g_capParts.models);
      upload_objects();
      upload_player_body();
   }
   upload_sky();
   // the material maps being made (texture_name), now and then
   if ((g_frameNumber & 63) == 0) {
      static size_t s_reported = 0;
      const size_t n = mat_pool().threads ? mat_pool().waiting() : 0;
      if (n != s_reported) {
         if (n)
            fprintf(stderr, "RT: material maps: %zu textures to go (%u threads)\n", n, mat_pool().threads);
         else
            fprintf(stderr, "RT: material maps: all made\n");
         s_reported = n;
      }
   }
   ++g_frameNumber;
   g_inScene = false;
   g_RenderRTCaptureVertices = 0;
}

int RenderRTCaptureDraws(void) { return g_inScene ? 1 : 0; }

int RenderRTSkyFaceWanted(void)
{
   if (!g_active || !g_worldValid || g_inScene)
      return -1;
   if (g_skyWorldSerial != g_worldSerial) {
      // a new mission (or its world again): its sky drawn anew, face by face
      g_skyWorldSerial = g_worldSerial;
      for (auto &f : g_skyFaces)
         f.clear();
      g_skyFacesSeen = 0;
      g_skyNextFace = 0;
      g_skyScale = 0.0f;
      for (double &x : g_skyBackSum)
         x = 0.0;
   }
   // Once the whole sky is in, a face every fourth frame: drawing one -- its
   // stars one draw each, its clouds -- was some 5% of every frame, for a
   // sky that turns slowly (its clouds and stars a cube's lap in 24 frames)
   if (g_skyFacesSeen == 0x3fu && (g_frameNumber & 3u) != 0)
      return -1;
   return g_skyNextFace;
}

int RenderRTSkyFaceSize(void) { return kSkyFaceSize; }

void RenderRTSkyPoly(int n, void **points)
{
   if (g_skyCap.face < 0 || n <= 0 || !points) {
      g_skyPolyN = 0;
      g_skyPolyPts = nullptr;
      return;
   }
   g_skyPolyN = n;
   g_skyPolyPts = points;
   g_skyPolyDone = false;
   g_skyPolyClipped = false;
}

void RenderRTSkyLayer(int layer) { g_skyLayer = layer; }

void RenderRTSkyFaceBegin(int face, const float corners[12])
{
   if (face < 0 || face > 5)
      return;
   g_skyLayer = 0;
   g_skyPolyN = 0;
   SkyCapture &c = g_skyCap;
   for (int k = 0; k < 3; ++k) {
      c.ul[k] = corners[k];
      c.right[k] = corners[3 + k] - corners[k];
      c.down[k] = corners[9 + k] - corners[k];
   }
   g_skyFaces[face].clear();
   g_skyTris = 0;
   c.face = face;
   c.x0 = c.y0 = 1e9f;
   c.x1 = c.y1 = -1e9f;
}

void RenderRTSkyFaceEnd(void)
{
   const int face = g_skyCap.face;
   g_skyCap.face = -1;
   if (face < 0)
      return;
   {
      // Screen points to directions, by the face's view pyramid. Its edges
      // where the game clipped its triangles to them -- as far as they reach
      // on it, the sky filling the face -- else where r3 puts them (-0.5, S -
      // 0.5). Two faces' clouds met at a common edge only so: a face mapped
      // half a pixel off its pyramid left a gap in the clouds along every edge
      // of the cube (dotted dark lines across the sky), whichever half pixel
      // it was taken to be.
      const SkyCapture &c = g_skyCap;
      const float S = float(kSkyFaceSize);
      float x0 = -0.5f, x1 = S - 0.5f, y0 = -0.5f, y1 = S - 0.5f;
      const bool filled = c.x1 - c.x0 > 0.9f * S && c.y1 - c.y0 > 0.9f * S &&
                          c.x0 > -3.0f && c.y0 > -3.0f && c.x1 < S + 3.0f && c.y1 < S + 3.0f;
      if (filled)
         x0 = c.x0, x1 = c.x1, y0 = c.y0, y1 = c.y1;
      static unsigned s_logged = 0;
      if (!(s_logged & (1u << face))) {
         s_logged |= 1u << face;
         fprintf(stderr, "RT: sky face %d reaches %.2f to %.2f across, %.2f to %.2f down (of %d)%s\n", face, c.x0, c.x1,
                 c.y0, c.y1, kSkyFaceSize, filled ? "" : " -- not filled: its edges taken as r3's");
      }
      // A face round the side reaches half a pixel on past its right edge and
      // its top (each edge of the cube so overlapped by one face, once): the
      // faces meeting exactly, the clouds still showed a line along every
      // edge, the rasterizer covering neither side's pixels there.
      const bool side = face < 4 && filled;
      for (SkyDraw &d : g_skyFaces[face])
         for (RgPrimitiveVertex &v : d.verts) {
            if (d.world)
               continue;   // (whole polygons: in 3D already)
            if (side) {
               if (v.position[0] >= x1 - 1e-3f)
                  v.position[0] += 0.5f;
               if (v.position[1] <= y0 + 1e-3f)
                  v.position[1] -= 0.5f;
            }
            const float a = (v.position[0] - x0) / (x1 - x0), b = (v.position[1] - y0) / (y1 - y0);
            const float z = v.position[2];
            for (int k = 0; k < 3; ++k)
               v.position[k] = (c.ul[k] + c.right[k] * a + c.down[k] * b) * z;
         }
   }
   {
      // the first face drawn sets the scale (its farthest point to 100 m)
      float far = 0.0f;
      for (const SkyDraw &d : g_skyFaces[face])
         for (const RgPrimitiveVertex &v : d.verts)
            far = std::max(far, v.position[0] * v.position[0] + v.position[1] * v.position[1] +
                                   v.position[2] * v.position[2]);
      if (g_skyScale <= 0.0f && far > 0.0f)
         g_skyScale = 100.0f / std::sqrt(far);
      for (SkyDraw &d : g_skyFaces[face])
         for (RgPrimitiveVertex &v : d.verts)
            for (float &x : v.position)
               x *= g_skyScale;
   }
   if (!(g_skyFacesSeen & (1u << face))) {
      fprintf(stderr, "RT: sky face %d: %zu draws, %zu triangles\n", face, g_skyFaces[face].size(), g_skyTris);
      if ((g_skyFacesSeen | (1u << face)) == 0x3fu)
         fprintf(stderr, "RT: the mission's sky is the path tracer's\n");
   }
   g_skyFacesSeen |= 1u << face;
   g_skyNextFace = (face + 1) % 6;
}

void RenderRTSkyBoxFace(int face, void *texture, const float xyz[12], const float uv[8])
{
   if (!g_active || face < 0 || face > 5 || !texture || !xyz || !uv)
      return;
   SkyBoxFace &b = g_skyBox[face];
   b.tex = static_cast<RtTexture *>(texture);
   b.serial = b.tex->serial;
   if (b.frame == ~0u || g_frameNumber - b.frame > 1u)
      fprintf(stderr, "RT: the old textured sky's face %d: %s\n", face, texture_name(b.tex));
   b.frame = g_frameNumber;
   // round the origin (the sky is drawn from it), well inside the backdrop
   const float R = 120.0f / 1200.0f;
   static const int order[6] = {0, 1, 2, 0, 2, 3};
   for (int i = 0; i < 6; ++i) {
      RgPrimitiveVertex &d = b.verts[i];
      d = {};
      for (int k = 0; k < 3; ++k)
         d.position[k] = xyz[order[i] * 3 + k] * R;
      d.texCoord[0] = uv[order[i] * 2];
      d.texCoord[1] = uv[order[i] * 2 + 1];
      d.color = pack_color(1, 1, 1, 1);
   }
}

int RenderRTSuppressCapture(int suppress)
{
   const int previous = g_suppress ? 1 : 0;
   g_suppress = suppress != 0;
   g_RenderRTCaptureVertices = (g_inScene && !g_suppress) ? 1 : 0;
   return previous;
}

void RenderRTDrawWorld(int primitive, const sRenderBackendVertex *v, const float *xyz,
                       int count)
{
   CaptureTimer timer;
   PartTimer partTimer(g_capParts.draws);
   g_capParts.drawCalls += 1;
   if (g_RenderRTShadowOnly && g_dropBackFaces)
      return;
   if (!g_inScene || primitive != kRenderBackendTriangles || count < 3)
      return;
   if (g_blend == kRenderBackendBlendMultiply)
      return;   // a lightmap or shadow pass over something already submitted
   RtTexture *tex = g_bound[0];
   const char *name = texture_name(tex);
   const bool sprite = g_emissiveSpriteNow || g_RenderRTEmissiveSprite;
   CapturedPrim prim;
   prim.texture = name ? name : "";
   prim.verts.resize(static_cast<size_t>(count));
   float minAlpha = 1.0f;
   bool allWhite = true;
   for (int i = 0; i < count; ++i) {
      RgPrimitiveVertex &d = prim.verts[size_t(i)];
      d = {};
      RgFloat3D p = to_rt(xyz + i * 3);
      memcpy(d.position, p.data, sizeof(d.position));
      d.texCoord[0] = v[i].u0;
      d.texCoord[1] = v[i].v0;
      minAlpha = std::min(minAlpha, v[i].a);
      if (v[i].r < 0.98f || v[i].g < 0.98f || v[i].b < 0.98f)
         allWhite = false;
      // lit polygons carry the game's baked lighting in their colour; the
      // path tracer lights them itself, so only untextured ones keep it
      // (sprites keep theirs: it is the particle's tint over an alpha texture)
      d.color = (name && !sprite) ? pack_color(1, 1, 1, v[i].a)
                                  : pack_color(v[i].r, v[i].g, v[i].b, v[i].a);
   }
   const bool softDecal = tex && tex->soft && !tex->solidSoft && g_blend == kRenderBackendBlendAlpha && !sprite;
   if (g_RenderRTShadowOnly && softDecal)
      return;   // (a soft see-through stain casts no shadow)
   if (softDecal) {
      // drawn see-through, so unlit: with the game's light on it, as the
      // game draws it (else as dark under a lamp as in the dark). A gas
      // cloud never darker than a quarter: it was black in a dark room.
      const float least = (!sprite && object_is_gas(g_currentObject)) ? 0.35f : 0.0f;
      for (int i = 0; i < count; ++i)
         prim.verts[size_t(i)].color = pack_color(std::max(v[i].r, least), std::max(v[i].g, least),
                                                  std::max(v[i].b, least), v[i].a);
   }
   if (g_RenderRTShadowOnly) {
      // a face turned away from the camera: it blocks light, but is not seen
      // (two-sided model parts are pairs of coincident opposite faces)
      prim.flags = RG_MESH_PRIMITIVE_SHADOW_ONLY |
                   ((tex && tex->cutout && g_alphaTest) ? RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_ALPHA_TESTED) : 0u);
   } else if (sprite) {
      // a glow or particle sprite, never casting shadows. Not emissive: RTGL1
      // adds a translucent primitive's emission without its texture's alpha,
      // so any glow at all turned the soft round particles into squares.
      prim.flags |= RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_NO_SHADOW |
                    RG_MESH_PRIMITIVE_NO_WATER_CAUSTICS;
      prim.emissive = 0.0f;
      // A flame (a torch's, a candle's: warm and saturated, not grey smoke)
      // glows in its colour through an emission map of its own -- black
      // outside its soft shape, so no square. Its light is the torch's own.
      g_spriteGas = object_is_gas(g_currentObject);
      if (tex && !g_spriteGas) {
         float c[3] = {0, 0, 0};
         for (int i = 0; i < count; ++i) {
            c[0] += v[i].r / count;
            c[1] += v[i].g / count;
            c[2] += v[i].b / count;
         }
         // its colour as seen: the tint times the picture's own (a white
         // tint over an orange flame picture -- the HD torches' -- is orange)
         texture_mean(*tex);
         const float m[3] = {c[0] * tex->mean[0], c[1] * tex->mean[1], c[2] * tex->mean[2]};
         const float hi = std::max({m[0], m[1], m[2]}), lo = std::min({m[0], m[1], m[2]});
         const float hc = std::max({c[0], c[1], c[2], 0.01f});
         if (hi > 0.2f && m[0] >= m[1] && m[1] >= m[2] * 0.9f && (hi - lo) > 0.25f * hi)
            if (const char *flame = flame_texture(tex, c[0] / hc, c[1] / hc, c[2] / hc)) {
               prim.texture = flame;
               // its emission map is black outside the flame's shape, so it
               // glows without the sprite's square (with none, the rasterised
               // translucent pass showed no glow at all: a dim, brown flame)
               prim.emissive = 1.5f * std::clamp(g_cfg.spriteGlow, 0.0f, 1.0f);
               // the light at a flame is a torch's (or a candle's, a brazier's)
               float m[3] = {0, 0, 0};
               for (const RgPrimitiveVertex &d : prim.verts)
                  for (int k = 0; k < 3; ++k)
                     m[k] += d.position[k] / float(prim.verts.size());
               for (size_t li = 0; li < g_lightPositions.size() && li < g_pendingLights.size(); ++li) {
                  const RgFloat3D &l = g_lightPositions[li];
                  const float dx = l.data[0] - m[0], dy = l.data[1] - m[1], dz = l.data[2] - m[2];
                  if (dx * dx + dy * dy + dz * dz < 0.6f * 0.6f) {
                     // (an electric lamp's light -- a lamp, a "light" -- is no flame's,
                     // and put out by no particles: bubbles or weed by it that the colour
                     // test took for a flame turned it off whenever none were being
                     // made: Bafford's sewers)
                     auto kind = g_lightOwnerKind.find(g_pendingLights[li].id);
                     g_fixtureLights.insert(g_pendingLights[li].id);
                     if (kind == g_lightOwnerKind.end() || kind->second != 1)
                        g_flameLights.insert(g_pendingLights[li].id);
                     if (g_currentObject && g_pendingLights[li].id < 0x10000u &&
                         (kind == g_lightOwnerKind.end() || kind->second != 1) &&
                         RenderRTGameParticleLit(g_currentObject) >= 0)
                        g_lightFlameObj[g_pendingLights[li].id] = g_currentObject;
                     break;
                  }
               }
            }
      }
   } else if (g_blend == kRenderBackendBlendAdd) {
      prim.flags |= RG_MESH_PRIMITIVE_TRANSLUCENT;
      prim.emissive = 1.0f;
   } else if (softDecal || (g_blend == kRenderBackendBlendAlpha && minAlpha < 0.99f &&
              !(tex && tex->cutout && g_alphaTest && minAlpha >= 0.45f))) {
      // (a soft-edged stain -- soot behind a torch, alpha blended and
      // alpha tested in the game -- see-through as drawn: cut out at half
      // its alpha it was a hard black blot on the wall)
      prim.flags |= RG_MESH_PRIMITIVE_TRANSLUCENT;
      // (a cut-out texture drawn alpha-tested and a little see-through --
      // a tree's leaves at 0.68: The Black Parade's T2Tree2 -- is cut out,
      // not glass: as glass, its crossed layers of leaves flickered, sorted
      // anew each frame and noisy, among the ones drawn whole; Assassins'
      // bushes, at half -- 0.498, as the game gives it -- were see-through)
   } else if (tex && tex->cutout && (g_alphaTest || g_blend == kRenderBackendBlendAlpha)) {
      prim.flags |= RG_MESH_PRIMITIVE_ALPHA_TESTED;
   }

   // A picture (a bitmap model: blood spurting from a hit, a splash) the game
   // draws at full brightness, whatever the light: see-through, so drawn
   // unlit, it shone -- a zombie's blood glowing like lava in a dark cave.
   // Given the light where it is (the light gem's reckoning, with the traced
   // shadows). Not fire's (its orange or yellow), nor a gas cloud's.
   if (!sprite && !g_RenderRTShadowOnly && g_currentObject && tex && allWhite &&
       (prim.flags & RG_MESH_PRIMITIVE_TRANSLUCENT) && g_blend == kRenderBackendBlendAlpha &&
       prim.emissive == 0.0f && RenderRTGameObjectModelType(g_currentObject) == 6 &&
       !object_is_gas(g_currentObject)) {
      texture_mean(*tex);
      const bool fiery = tex->mean[0] >= tex->mean[1] && tex->mean[1] > 0.3f && tex->mean[1] >= tex->mean[2];
      if (!fiery) {
         float c[3] = {0, 0, 0};
         for (int i = 0; i < count; ++i)
            for (int k = 0; k < 3; ++k)
               c[k] += prim.verts[size_t(i)].position[k] / float(count);
         const float lit = std::clamp(1.5f * picture_light(g_currentObject, c), 0.05f, 1.0f);
         for (int i = 0; i < count; ++i)
            prim.verts[size_t(i)].color = pack_color(lit, lit, lit, v[i].a);
      }
   }

   // an elemental crystal: solid (its added shimmer stays see-through)
   if (!sprite && g_currentObject && (prim.flags & RG_MESH_PRIMITIVE_TRANSLUCENT) &&
       g_blend != kRenderBackendBlendAdd && object_special(g_currentObject) == 2) {
      prim.flags &= ~RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_TRANSLUCENT);
      if (tex && tex->cutout)
         prim.flags |= RG_MESH_PRIMITIVE_ALPHA_TESTED;
      for (int i = 0; i < count; ++i)
         prim.verts[size_t(i)].color = pack_color(1, 1, 1, 1);
   }

   // a smoke or steam particle: a puff of the volume's smoke instead
   if (sprite && !g_RenderRTShadowOnly && prim.emissive == 0.0f &&
       smoke_from_sprite(tex, name, v, prim, count)) {
      g_currentPuffed = g_currentObject != 0;
      return;
   }

   // a polished object (a marble statue, a metal one): mirror reflections
   if (tex && tex->polished && g_cfg.polish && g_cfg.materials && !sprite && !g_RenderRTShadowOnly &&
       !(prim.flags & (RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_ALPHA_TESTED)))
      prim.flags |= RG_MESH_PRIMITIVE_POLISHED;

   // Flowing water drawn by an object (its texture's NewDark material moves
   // layers of its picture: The Tarnished Mirror's BigFlow, a river's surface
   // as a flat picture): lying flat, the path tracer's water -- reflecting,
   // refracting -- as the world's water is (render.c: g_RenderRTMaterialFlow).
   // (a picture object's only -- model type 6: a torch's flame has moving
   // layers too, and its model's flat tops were taken for water)
   if (g_RenderRTMaterialFlow && !sprite && !g_RenderRTShadowOnly && g_cfg.water == 1 && count >= 3 &&
       g_currentObject && RenderRTGameObjectModelType(g_currentObject) == 6) {
      const float *a = prim.verts[0].position, *b = prim.verts[1].position, *c = prim.verts[2].position;
      const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
      const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
      const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      if (len > 1e-8f && std::fabs(n[2]) / len > 0.8f) {
         prim.flags &= ~RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_TRANSLUCENT | RG_MESH_PRIMITIVE_ALPHA_TESTED);
         prim.flags |= RG_MESH_PRIMITIVE_WATER | RG_MESH_PRIMITIVE_NO_SHADOW;
         prim.emissive = 0.0f;
         for (RgPrimitiveVertex &d : prim.verts)
            d.color = pack_color(1, 1, 1, 1);
         static std::unordered_set<uint32_t> s_told;
         if (g_currentObject && s_told.insert(g_currentObject).second) {
            char on[128];
            RenderRTGameObjectName(g_currentObject, on, sizeof(on));
            fprintf(stderr, "RT: %s (object %u): flowing water (its material), drawn as water\n", on,
                    unsigned(g_currentObject));
         }
      }
   }

   // a camera-facing bitmap object: seen, but it must not shadow anything
   if (g_currentObject && g_currentNoShadow && !g_RenderRTShadowOnly)
      prim.flags |= RG_MESH_PRIMITIVE_NO_SHADOW;
   prim.firstPerson = g_currentObject && g_currentFirstPerson;
   prim.tex = tex;
   prim.texSerial = tex ? tex->serial : 0;
   prim.blend = g_blend;
   prim.alphaTest = g_alphaTest;
   prim.sprite = sprite;
   for (int i = 0; i < count; ++i) {
      prim.avgColor[0] += v[i].r / count;
      prim.avgColor[1] += v[i].g / count;
      prim.avgColor[2] += v[i].b / count;
      prim.avgColor[3] += v[i].a / count;
   }

   // A light fixture's bulb, flame or glass sits at the light it carries and
   // is drawn self-lit (full white): make it glow, so lamps are seen to be lit.
   // (Not a see-through face with a picture that is partly clear -- a soot
   // mark, a stain, a decal on the wall by a torch: RTGL1 adds a see-through
   // face's glow over all of it, its clear parts too, and the soot mark
   // behind a torch at Reflections in Red's cemetery gate was a glaring
   // orange block over the view whenever one came near it.)
   const bool clearGlass = (prim.flags & RG_MESH_PRIMITIVE_TRANSLUCENT) && tex && (tex->cutout || tex->soft);
   // an electric arc: a see-through electric picture on a model
   if (g_currentObject && !sprite && !g_RenderRTShadowOnly && (prim.flags & RG_MESH_PRIMITIVE_TRANSLUCENT) &&
       !g_arcObjects.count(g_currentObject)) {
      std::string n = name ? name : prim.texture;
      for (char &ch : n)
         ch = char(tolower((unsigned char)ch));
      if (n.find("elec_") != std::string::npos || n.find("/elec") != std::string::npos ||
          n.find("zap") != std::string::npos) {
         g_arcObjects.insert(g_currentObject);
         char on[128];
         RenderRTGameObjectName(g_currentObject, on, sizeof(on));
         fprintf(stderr, "RT: electric arc: %s (object %u, %s): its light blue and flashing\n", on,
                 unsigned(g_currentObject), n.c_str());
      }
   }
   if (clearGlass && g_cfg.glow > 0.0f && allWhite && name && !sprite && !g_RenderRTShadowOnly) {
      static std::unordered_set<std::string> s_told;
      if (s_told.insert(name).second)
         if (rt_log_detail())
         fprintf(stderr, "RT: lamp glow: %s (object %u) is see-through and partly clear: not made to glow\n",
                 name, unsigned(g_currentObject));
   }
   if (!sprite && !g_RenderRTShadowOnly && g_cfg.glow > 0.0f && allWhite && !clearGlass &&
       !g_lightPositions.empty() && name) {
      float c[3] = {0, 0, 0};
      for (const RgPrimitiveVertex &d : prim.verts)
         for (int k = 0; k < 3; ++k)
            c[k] += d.position[k];
      for (float &x : c)
         x /= float(prim.verts.size());
      float extent = 0;
      for (const RgPrimitiveVertex &d : prim.verts) {
         const float dx = d.position[0] - c[0], dy = d.position[1] - c[1], dz = d.position[2] - c[2];
         extent = std::max(extent, dx * dx + dy * dy + dz * dz);
      }
      // only small parts: never a wall or a whole statue near a torch
      if (extent < 0.6f * 0.6f)
         for (size_t li = 0; li < g_lightPositions.size(); ++li) {
            const RgFloat3D &l = g_lightPositions[li];
            const float dx = l.data[0] - c[0], dy = l.data[1] - c[1], dz = l.data[2] - c[2];
            if (dx * dx + dy * dy + dz * dz < 0.5f * 0.5f) {
               prim.emissive = std::max(prim.emissive, g_cfg.glow);
               {
                  static std::unordered_set<std::string> s_glowTold;
                  if (s_glowTold.insert(name).second)
                     if (rt_log_detail())
                     fprintf(stderr, "RT: lamp glow: %s (object %u, %s, %.2f m across) glows by its light\n", name,
                             unsigned(g_currentObject),
                             (prim.flags & RG_MESH_PRIMITIVE_TRANSLUCENT) ? "see-through" : "solid",
                             2.0f * std::sqrt(extent));
               }
               // the glass lets its light out: a street lamp's light sits
               // inside its lantern, and the panes kept the street dark
               prim.flags |= RG_MESH_PRIMITIVE_NO_SHADOW;
               if (g_currentObject)
                  g_lampLightAt[g_currentObject] = {l.data[0], l.data[1], l.data[2]};
               // (g_lightPositions is in the order of g_pendingLights)
               if (li < g_pendingLights.size())
                  g_fixtureLights.insert(g_pendingLights[li].id);
               break;
            }
         }
   }

   auto emit = [&](CapturedPrim &&p) {
      if (g_currentObject) {
         g_currentCapture.push_back(std::move(p));
         return;
      }
      if (g_freeze)
         return;
      compute_normals(&p, 1);
      // named by what it is (texture, where it starts, its size), not by its
      // place in this frame's drawing order: the same thing keeps its name
      // from frame to frame, and so its motion and history
      uint64_t h = 1469598103934665603ull;
      for (unsigned char ch : p.texture)
         h = (h ^ ch) * 1099511628211ull;
      for (int k = 0; k < 3 && !p.verts.empty(); ++k)
         h = (h ^ uint64_t(int64_t(std::lround(p.verts[0].position[k] * 64.0f)))) * 1099511628211ull;
      h = (h ^ p.verts.size()) * 1099511628211ull;
      uint32_t slot = uint32_t(h ^ (h >> 32)) & 0x0fffffffu;
      while (!g_primitiveCounters.emplace(slot, 1).second)
         slot = (slot + 1) & 0x0fffffffu;
      upload_captured(0x300000000ull + uint64_t(slot), p);
   };
   // A flat cut-out or see-through face of an object (a poster, a notice, a
   // stain) stood a hair off its plane, toward the side it is seen from, by
   // an amount of its own (0.15 to 9.6 mm, by the object): posters pasted
   // over one another on a wall lie in one plane, and the game draws the
   // last of them over the rest, where the rays met both at once and showed
   // a speckled mix of the two, as if see-through (The Black Parade's
   // broadsides). Never for the world's own faces, sprites or shadow casters.
   if (g_currentObject && !sprite && !g_RenderRTShadowOnly && prim.verts.size() >= 3 &&
       (prim.flags & (RG_MESH_PRIMITIVE_ALPHA_TESTED | RG_MESH_PRIMITIVE_TRANSLUCENT))) {
      const float *a = prim.verts[0].position, *b = prim.verts[1].position, *c = prim.verts[2].position;
      float n[3] = {(b[1] - a[1]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[1] - a[1]),
                    (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2]),
                    (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])};
      const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      bool flat = nl > 1e-8f;
      if (flat) {
         for (float &x : n)
            x /= nl;
         for (const RgPrimitiveVertex &v : prim.verts) {
            const float d = (v.position[0] - a[0]) * n[0] + (v.position[1] - a[1]) * n[1] +
                            (v.position[2] - a[2]) * n[2];
            if (std::fabs(d) > 0.002f) {
               flat = false;
               break;
            }
         }
      }
      if (flat) {
         const RgFloat3D cam = to_rt(g_camera.pos);
         const float side = (cam.data[0] - a[0]) * n[0] + (cam.data[1] - a[1]) * n[1] + (cam.data[2] - a[2]) * n[2];
         const uint32_t hsh = g_currentObject * 2654435761u;
         const float off = (side >= 0.0f ? 1.0f : -1.0f) * 0.00015f * float(1 + (hsh >> 26));
         for (RgPrimitiveVertex &v : prim.verts)
            for (int k = 0; k < 3; ++k)
               v.position[k] += n[k] * off;
      }
   }
   const bool solidUntextured = !name && !(prim.flags & RG_MESH_PRIMITIVE_TRANSLUCENT);
   if (!solidUntextured) {
      emit(std::move(prim));
      return;
   }
   // one primitive per material colour (taken from each triangle's first vertex)
   std::vector<std::pair<uint32_t, CapturedPrim>> parts;
   for (size_t t = 0; t + 2 < prim.verts.size(); t += 3) {
      const uint32_t c = prim.verts[t].color | 0xff000000u;
      auto it = std::find_if(parts.begin(), parts.end(),
                             [c](const auto &e) { return e.first == c; });
      if (it == parts.end()) {
         CapturedPrim p = prim;
         p.verts.clear();
         p.color = c;
         parts.emplace_back(c, std::move(p));
         it = parts.end() - 1;
      }
      it->second.verts.insert(it->second.verts.end(), prim.verts.begin() + t,
                              prim.verts.begin() + t + 3);
   }
   for (auto &e : parts)
      emit(std::move(e.second));
}

void RenderRTObjectBegin(uint32_t obj, int flags)
{
   g_currentObject = g_inScene ? obj : 0;
   g_currentWhole = (flags & kRenderRTObjectWhole) != 0;
   g_currentNoShadow = (flags & kRenderRTObjectNoShadow) != 0;
   g_currentFirstPerson = (flags & kRenderRTObjectFirstPerson) != 0;
   g_currentCapture.clear();
   g_currentPuffed = false;
   g_RenderRTCaptureCalls = g_RenderRTCaptureDropped = 0;
}

int RenderRTPlayerBodyActive(void) { return g_active ? g_cfg.playerBody : 0; }

int RenderRTPlayerBodyWanted(uint32_t obj)
{
   if (!g_inScene || !g_cfg.playerBody)
      return 0;
   if (g_viewerObj && g_viewerObj != obj) {
      ends_wait();
      g_objects.erase(g_viewerObj);
   }
   g_viewerObj = obj;
   g_viewerFrame = g_frameNumber;
   return 1;
}

int RenderRTPlayerBodyItemWanted(uint32_t obj)
{
   if (!g_inScene || !g_cfg.playerBody)
      return 0;
   if (g_viewerItem && g_viewerItem != obj) {
      ends_wait();
      g_objects.erase(g_viewerItem);
   }
   g_viewerItem = obj;
   g_viewerItemFrame = g_frameNumber;
   return 1;
}

int RenderRTFirstScene(void) { return g_worldFresh && !g_freeze ? 1 : 0; }

// (g_texturePass: the models drawn meanwhile are not kept, RenderRTObjectEnd)
void RenderRTTexturePass(int begin)
{
   static std::chrono::steady_clock::time_point s_t0;
   static size_t s_puffs = 0;
   if (begin) {
      s_puffs = g_smokePuffs.size();
      s_t0 = std::chrono::steady_clock::now();
      g_texturePass = true;
      g_preloading = g_cfg.materials && !g_rtDir.empty();
      return;
   }
   g_texturePass = g_preloading = false;
   if (g_smokePuffs.size() > s_puffs)
      g_smokePuffs.resize(s_puffs);
   std::vector<RtTexture *> started;
   for (RtTexture &t : g_textures)
      if (t.job && !t.dirty)
         started.push_back(&t);
   const auto t1 = std::chrono::steady_clock::now();
   for (RtTexture *t : started)
      while (t->job && t->job->state.load() < 2) {
         PlatformLoadProgress("textures");   // (the window answers meanwhile)
         std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
   for (RtTexture *t : started)
      texture_name(t);
   const auto t2 = std::chrono::steady_clock::now();
   fprintf(stderr, "RT: the models round the start: drawn for their textures in %.2f s, %zu textures waited for %.2f s\n",
           std::chrono::duration<double>(t1 - s_t0).count(), started.size(),
           std::chrono::duration<double>(t2 - t1).count());
}

int RenderRTObjectWanted(uint32_t obj)
{
   if (!g_inScene)
      return 0;
   auto it = g_objects.find(obj);
   if (it == g_objects.end()) {
      // (one the game drew with nothing in it -- an empty model, one it
      // bailed out of: not again for a second; asked for every frame, a few
      // such took the frame's whole budget of models out of view)
      auto e = g_emptyOut.find(obj);
      if (e != g_emptyOut.end() && g_frameNumber - e->second < 60) {
         ++g_capParts.outEmpty;
         return 0;
      }
      ++g_capParts.outNew;
      return 1;
   }
   const CachedObject &c = it->second;
   if (c.frame == g_frameNumber)
      return 0;   // drawn this frame
   float pose[6];
   if (!c.posed || !RenderRTGameObjectPose(obj, pose))
      return 1;
   bool moved = pose[3] != c.pose[3] || pose[4] != c.pose[4] || pose[5] != c.pose[5];
   for (int k = 0; k < 3; ++k)
      moved = moved || std::fabs(pose[k] - c.pose[k]) >= 0.01f;
   // One moving out of view (a character walking about behind you): drawn
   // again every third frame, not every frame -- it is there for its shadow
   // and its reflection, which may lag a frame or two. Each one drawn and
   // made ready anew every frame cost milliseconds a frame in a crowd.
   if (moved && g_frameNumber - c.frame < 3)
      return 0;
   if (moved)
      ++g_capParts.outMoved;
   return moved ? 1 : 0;
}

void RenderRTCameraMedium(int underwater) { g_underwater = underwater != 0; }

void RenderRTTextureSource(const void *bitmap) { darkrt::g_pendingSource = bitmap; }

void RenderRTFog(const float rgb[3], float distFeet)
{
   if ((distFeet > 0) != (g_fogDistFt > 0))
      fprintf(stderr, "RT: mission fog %s (%.0f %.0f %.0f, opaque at %.1f m)\n",
              distFeet > 0 ? "on" : "off", rgb[0], rgb[1], rgb[2], distFeet * 0.3048f);
   for (int i = 0; i < 3; ++i)
      g_fogRgb[i] = rgb[i];
   g_fogDistFt = distFeet > 0 ? distFeet : 0;
}

// A flat thing lying on a wall or a floor (a plaque, a poster, a scorch
// mark): in the same plane as the wall, the path tracer's rays hit the one or
// the other at random -- a grainy speckle the denoiser cannot clear (Raze RT
// 0008, with 0178/0180/0182: only what really is flush with a surface, moved
// toward the room's side). Moved 1.5 cm off it.
void wall_offset(CachedObject &c)
{
   bool same = c.wallChecked;
   for (int k = 0; k < 6 && same; ++k)
      same = c.wallPose[k] == c.pose[k];
   if (!same) {
      c.wallChecked = true;
      for (int k = 0; k < 6; ++k)
         c.wallPose[k] = c.pose[k];
      c.wallOffset[0] = c.wallOffset[1] = c.wallOffset[2] = 0.0f;
      // all of its faces in one plane?
      double sum[3] = {0, 0, 0}, mid[3] = {0, 0, 0}, area = 0;
      float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
      std::vector<std::array<float, 3>> normals;
      for (const CapturedPrim &p : c.prims) {
         if (p.sprite || (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY))
            continue;
         for (size_t t = 0; t + 2 < p.verts.size(); t += 3) {
            const float *a = p.verts[t].position, *b = p.verts[t + 1].position, *e = p.verts[t + 2].position;
            const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const float e2[3] = {e[0] - a[0], e[1] - a[1], e[2] - a[2]};
            std::array<float, 3> n = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                                      e1[0] * e2[1] - e1[1] * e2[0]};
            const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len < 1e-8f)
               continue;
            if (!normals.empty() && n[0] * normals[0][0] + n[1] * normals[0][1] + n[2] * normals[0][2] < 0)
               for (float &x : n)
                  x = -x;
            for (int k = 0; k < 3; ++k) {
               sum[k] += n[k];
               mid[k] += (a[k] + b[k] + e[k]) / 3.0 * len;
            }
            area += len;
            for (float &x : n)
               x /= len;
            normals.push_back(n);
            for (const float *v : {a, b, e})
               for (int k = 0; k < 3; ++k) {
                  lo[k] = std::min(lo[k], v[k]);
                  hi[k] = std::max(hi[k], v[k]);
               }
         }
      }
      const double sl = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
      if (normals.empty() || normals.size() > 400 || sl <= 0 || area <= 0)
         return;
      const float n[3] = {float(sum[0] / sl), float(sum[1] / sl), float(sum[2] / sl)};
      for (const auto &m : normals)
         if (std::fabs(m[0] * n[0] + m[1] * n[1] + m[2] * n[2]) < 0.97f)
            return;   // not flat
      const float m0[3] = {float(mid[0] / area), float(mid[1] / area), float(mid[2] / area)};
      // and thin: within a centimetre and a half across its plane
      float dlo = 1e30f, dhi = -1e30f;
      for (const CapturedPrim &p : c.prims)
         if (!p.sprite && !(p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY))
            for (const RgPrimitiveVertex &v : p.verts) {
               const float d = (v.position[0] - m0[0]) * n[0] + (v.position[1] - m0[1]) * n[1] +
                               (v.position[2] - m0[2]) * n[2];
               dlo = std::min(dlo, d);
               dhi = std::max(dhi, d);
            }
      if (dhi - dlo > 0.015f)
         return;
      // a wall in its plane, under it
      const RgFloat3D cam = to_rt(g_camera.pos);
      for (const WorldGroup &g : g_world) {
         bool near = true;
         for (int k = 0; k < 3 && near; ++k)
            near = g.bmax[k] >= lo[k] - 0.05f && g.bmin[k] <= hi[k] + 0.05f;
         if (!near)
            continue;
         for (size_t k = 0; k + 2 < g.indices.size(); k += 3) {
            const float *a = g.verts[g.indices[k]].position, *b = g.verts[g.indices[k + 1]].position,
                        *e = g.verts[g.indices[k + 2]].position;
            const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const float e2[3] = {e[0] - a[0], e[1] - a[1], e[2] - a[2]};
            float w[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
            const float wl = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
            if (wl < 1e-8f)
               continue;
            for (float &x : w)
               x /= wl;
            if (std::fabs(w[0] * n[0] + w[1] * n[1] + w[2] * n[2]) < 0.97f)
               continue;
            const float d = (m0[0] - a[0]) * w[0] + (m0[1] - a[1]) * w[1] + (m0[2] - a[2]) * w[2];
            if (std::fabs(d) > 0.015f)
               continue;
            // its middle over this triangle (a little slack)
            const float pp[3] = {m0[0] - d * w[0], m0[1] - d * w[1], m0[2] - d * w[2]};
            auto side = [&](const float *p0, const float *p1) {
               const float u[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
               const float q[3] = {pp[0] - p0[0], pp[1] - p0[1], pp[2] - p0[2]};
               const float x[3] = {u[1] * q[2] - u[2] * q[1], u[2] * q[0] - u[0] * q[2], u[0] * q[1] - u[1] * q[0]};
               const float ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
               return (x[0] * w[0] + x[1] * w[1] + x[2] * w[2]) / std::max(ul, 1e-6f);   // signed distance
            };
            const float s0 = side(a, b), s1 = side(b, e), s2 = side(e, a);
            const bool inside = (s0 >= -0.05f && s1 >= -0.05f && s2 >= -0.05f) ||
                                (s0 <= 0.05f && s1 <= 0.05f && s2 <= 0.05f);
            if (!inside)
               continue;
            // toward the room: the side it stands on, else the camera's
            float sign = d;
            if (std::fabs(sign) < 0.001f)
               sign = (cam.data[0] - a[0]) * w[0] + (cam.data[1] - a[1]) * w[1] + (cam.data[2] - a[2]) * w[2];
            sign = sign < 0 ? -1.0f : 1.0f;
            const float by = 0.015f - std::fabs(d);
            if (by > 0.0f)
               for (int q = 0; q < 3; ++q)
                  c.wallOffset[q] = w[q] * sign * by;
            break;
         }
         if (c.wallOffset[0] != 0 || c.wallOffset[1] != 0 || c.wallOffset[2] != 0)
            break;
      }
   }
   if (c.wallOffset[0] == 0 && c.wallOffset[1] == 0 && c.wallOffset[2] == 0)
      return;
   for (CapturedPrim &p : c.prims)
      for (RgPrimitiveVertex &v : p.verts)
         for (int k = 0; k < 3; ++k)
            v.position[k] += c.wallOffset[k];
}

// A model the game is about to draw again: unchanged for a while (its shape
// and its texture's place on it), holding still, not a creature, no sprites
// in it -- as it was, and the game need not draw it (its every vertex moved
// and lit by the processor, then captured, hashed and found the same: a
// fan mission's castle vista, 330 models, kept the frame on the processor
// near 40 ms, the graphics card waiting). Every fourth frame (each model
// on its own one; every eighth, once still a long while) it is drawn
// anyway, so that a change -- a lever's joint, a texture that animates --
// shows within a few frames; a change seen, it is drawn every frame until
// it is still again.
int RenderRTObjectReuse(uint32_t obj)
{
   if (!g_cfg.reuseModels || !g_cfg.steadyFaces || !g_inScene || g_freeze)
      return 0;
   auto it = g_objects.find(obj);
   if (it == g_objects.end())
      return 0;
   CachedObject &c = it->second;
   if (c.pending)
      ends_wait();
   // A model far off that moves or changes (a guard 40 m away, a chimney's
   // smoke): given as it was every other frame, drawn and captured on the
   // others -- each one captured, made ready and its ray-tracing structure
   // refitted every frame, the castle's guards, flags and smoke. A frame's
   // lag 25 m off is not seen. (Drawn the frame before, so never two in a row.)
   if (g_cfg.reuseModels && g_cfg.steadyFaces && c.whole && !c.prims.empty() && c.frame + 1 == g_frameNumber &&
       ((g_frameNumber + obj) & 1u) != 0) {
      const RgFloat3D cam = to_rt(g_camera.pos);
      const float dx = c.center[0] - cam.data[0], dy = c.center[1] - cam.data[1], dz = c.center[2] - cam.data[2];
      if (dx * dx + dy * dy + dz * dz > 25.0f * 25.0f) {
         c.frame = g_frameNumber;
         g_capParts.halfRate += 1;
         g_capParts.reused += 1;
         return 1;
      }
   }
   if (!c.settled || !c.whole || !c.posed || c.unchanged < 12 || c.prims.empty())
      return 0;
   // (one still a long while -- 60 captures -- every eighth frame)
   const uint32_t every = c.unchanged >= 60 ? 7u : 3u;
   if (c.frame != g_frameNumber && ((g_frameNumber + obj) & every) == 0)
      return 0;
   if (c.creature < 0)
      c.creature = RenderRTGameObjectIsCreature(obj);
   if (c.creature != 0)
      return 0;
   for (const CapturedPrim &p : c.prims)
      if (p.sprite)
         return 0;
   float pose[6];
   if (!RenderRTGameObjectPose(obj, pose))
      return 0;
   for (int k = 0; k < 3; ++k)
      if (std::fabs(pose[k] - c.pose[k]) >= 0.01f)
         return 0;
   if (pose[3] != c.pose[3] || pose[4] != c.pose[4] || pose[5] != c.pose[5])
      return 0;
   c.frame = g_frameNumber;
   g_capParts.reused += 1;
   return 1;
}

// See-through (alpha tested) faces cost the rays most of their time out of
// doors: a ray that meets one asks its texture whether it passes, and at
// Reflections in Red's pond (69 such pieces, 24000 triangles: leaves,
// bushes, grass, vines) tracing them as solid took the frame from 25 to 20 ms
// on the graphics card. Two things make them fewer, in a model's capture,
// before anything else sees it:
//  - a two-sided part is two coincident faces, one each way; the one turned
//    away from the camera is given for its shadow only -- but the rays see
//    the other from both sides already (RTGL1's faces are two-sided unless
//    said otherwise), so it only made every shadow ray through a leaf ask
//    twice. It goes. (Tree02: 532 triangles, 266 of them such twins.)
//  - each see-through face is looked at against its texture: wholly opaque
//    where it lies (a trunk, a leaf's middle) it is traced as solid; wholly
//    clear (an empty corner of a leaf card) it is left out; only the rest is
//    asked.
// (the alpha test: avg(rgb) * a + a >= 0.5 -- opaque for certain at a >= 0.5,
// clear for certain below 0.235)
namespace {
std::unordered_map<uint64_t, uint8_t> g_alphaClass;   // 0 clear, 1 opaque, 2 mixed, by texture and corners

uint8_t alpha_class(const RtTexture &tex, const RgPrimitiveVertex *v, float colorAlpha)
{
   const int w = tex.width, h = tex.height;
   if (w <= 0 || h <= 0 || tex.rgba.size() < size_t(w) * size_t(h) * 4)
      return 2;
   float px[3], py[3];
   for (int k = 0; k < 3; ++k) {
      px[k] = v[k].texCoord[0] * float(w) - 0.5f;
      py[k] = v[k].texCoord[1] * float(h) - 0.5f;
   }
   const float minx = std::min({px[0], px[1], px[2]}) - 1.5f, maxx = std::max({px[0], px[1], px[2]}) + 1.5f;
   const float miny = std::min({py[0], py[1], py[2]}) - 1.5f, maxy = std::max({py[0], py[1], py[2]}) + 1.5f;
   if (!(maxx - minx < 4096.0f && maxy - miny < 4096.0f) || (maxx - minx) * (maxy - miny) > 262144.0f)
      return 2;   // (too big a stretch of texture to look at)
   // the edges, as distances in texels (positive inside, either winding)
   float area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
   const float sgn = area < 0 ? -1.0f : 1.0f;
   float ea[3], eb[3], ec[3];
   for (int k = 0; k < 3; ++k) {
      const int k1 = (k + 1) % 3;
      float ax = px[k1] - px[k], ay = py[k1] - py[k];
      float len = std::sqrt(ax * ax + ay * ay);
      if (len < 1e-6f)
         len = 1e-6f;
      // inward normal, scaled to texels
      ea[k] = -ay * sgn / len;
      eb[k] = ax * sgn / len;
      ec[k] = -(ea[k] * px[k] + eb[k] * py[k]);
   }
   const uint8_t *rgba = tex.rgba.data();
   const float ca = std::clamp(colorAlpha, 0.0f, 1.0f);
   const int opaqueAt = ca > 0.0f ? int(std::ceil(127.5f / ca)) : 256;   // a * ca >= 0.5
   const int clearBelow = int(60.0f / std::max(ca, 1e-3f));
   bool anyOpaque = false, anyClear = false, any = false;
   const int x0 = int(std::floor(minx)), x1 = int(std::ceil(maxx)), y0 = int(std::floor(miny)), y1 = int(std::ceil(maxy));
   for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) {
         // a texel within a texel and a half of the face (bilinear reach)
         bool in = true;
         for (int k = 0; k < 3 && in; ++k)
            in = ea[k] * float(x) + eb[k] * float(y) + ec[k] >= -1.5f;
         if (!in)
            continue;
         const int tx = ((x % w) + w) % w, ty = ((y % h) + h) % h;
         const int a = rgba[(size_t(ty) * size_t(w) + size_t(tx)) * 4 + 3];
         any = true;
         if (a >= opaqueAt)
            anyOpaque = true;
         else if (a < clearBelow)
            anyClear = true;
         else
            return 2;
         if (anyOpaque && anyClear)
            return 2;
      }
   if (!any)
      return 2;
   return anyOpaque ? 1 : 0;
}

void thin_see_through(std::vector<CapturedPrim> &cap)
{
   // the twins: faces given for their shadow only that coincide with a face
   // given whole (the same corners and texture coordinates)
   std::unordered_set<uint64_t> whole;
   bool anyShadowOnly = false;
   for (const CapturedPrim &p : cap) {
      if (p.sprite || (p.flags & RG_MESH_PRIMITIVE_TRANSLUCENT))
         continue;
      if (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) {
         anyShadowOnly = true;
         continue;
      }
      const uint64_t th = texture_hash(p.texture);
      for (size_t i = 0; i + 2 < p.verts.size(); i += 3)
         whole.insert(triangle_key(th, &p.verts[i]));
   }
   std::vector<CapturedPrim> out;
   out.reserve(cap.size() + 4);
   for (CapturedPrim &p : cap) {
      const bool shadowOnly = (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) != 0;
      const bool alpha = (p.flags & RG_MESH_PRIMITIVE_ALPHA_TESTED) && !p.sprite && p.tex && !p.tex->rgba.empty();
      if (p.sprite || (p.flags & RG_MESH_PRIMITIVE_TRANSLUCENT) || (!alpha && !(shadowOnly && anyShadowOnly))) {
         out.push_back(std::move(p));
         continue;
      }
      const uint64_t th = texture_hash(p.texture);
      const float colorAlpha = float((p.color >> 24) & 0xffu) / 255.0f;
      std::vector<RgPrimitiveVertex> solid, asked;
      for (size_t i = 0; i + 2 < p.verts.size(); i += 3) {
         const RgPrimitiveVertex *v = &p.verts[i];
         if (shadowOnly && !whole.empty() && whole.count(triangle_key(th, v))) {
            g_thin.twins += 1;
            continue;
         }
         uint8_t cls = 2;
         // (not an animated texture's: which of its faces are opaque or clear
         // changes with its frame, and the model with it -- each frame a new
         // model, sorted and its normals found again: the HD Mod's grass)
         if (alpha && p.family.empty()) {
            uint64_t key = (uint64_t(p.texSerial) * 0x9E3779B97F4A7C15ull) ^ triangle_key(0, v) ^ (uint64_t((p.color >> 24) & 0xffu) << 56);
            auto it = g_alphaClass.find(key);
            if (it == g_alphaClass.end()) {
               if (g_alphaClass.size() > (1u << 20))
                  g_alphaClass.clear();
               it = g_alphaClass.emplace(key, alpha_class(*p.tex, v, colorAlpha)).first;
            }
            cls = it->second;
         }
         if (cls == 0) {
            g_thin.clear += 1;
            continue;
         }
         auto &dst = cls == 1 ? solid : asked;
         (cls == 1 ? g_thin.opaque : g_thin.mixed) += 1;
         dst.insert(dst.end(), v, v + 3);
      }
      if (solid.empty() && asked.empty())
         continue;
      if (!solid.empty()) {
         CapturedPrim q = p;   // (a copy: its look, its texture)
         q.verts = std::move(solid);
         q.flags &= ~RgMeshPrimitiveFlags(RG_MESH_PRIMITIVE_ALPHA_TESTED);
         out.push_back(std::move(q));
      }
      if (!asked.empty()) {
         p.verts = std::move(asked);
         out.push_back(std::move(p));
      }
   }
   // (all of it left out: kept as it was -- an empty capture means something else)
   if (!out.empty())
      cap.swap(out);
}
}   // namespace

// A poster's board (The Black Parade's "repsign": a picture with torn,
// see-through edges on the front of a thin box): the box's faces parallel
// to the picture and just behind it, as the camera sees them -- its back,
// against the wall -- are not seen (the game culls them, facing away), so
// they only cast shadows. Seen, they were a grey frame round the picture
// wherever its edges are clear.
void poster_backs(std::vector<CapturedPrim> &prims)
{
   struct Plane { float n[3], d; };
   std::vector<Plane> planes;
   const RgFloat3D cam = to_rt(g_camera.pos);
   for (const CapturedPrim &p : prims) {
      if (p.sprite || p.verts.size() < 3 || (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY) ||
          !(p.flags & (RG_MESH_PRIMITIVE_ALPHA_TESTED | RG_MESH_PRIMITIVE_TRANSLUCENT)))
         continue;
      const float *a = p.verts[0].position, *b = p.verts[1].position, *c = p.verts[2].position;
      float n[3] = {(b[1] - a[1]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[1] - a[1]),
                    (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2]),
                    (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])};
      const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      if (l < 1e-8f)
         continue;
      for (float &x : n)
         x /= l;
      // facing the camera
      if ((cam.data[0] - a[0]) * n[0] + (cam.data[1] - a[1]) * n[1] + (cam.data[2] - a[2]) * n[2] < 0.0f)
         for (float &x : n)
            x = -x;
      planes.push_back({{n[0], n[1], n[2]}, n[0] * a[0] + n[1] * a[1] + n[2] * a[2]});
   }
   if (planes.empty())
      return;
   std::vector<CapturedPrim> backs;
   for (CapturedPrim &q : prims) {
      if (q.sprite || (q.flags & (RG_MESH_PRIMITIVE_SHADOW_ONLY | RG_MESH_PRIMITIVE_ALPHA_TESTED |
                                  RG_MESH_PRIMITIVE_TRANSLUCENT)))
         continue;
      std::vector<RgPrimitiveVertex> keep;
      CapturedPrim back;
      for (size_t t = 0; t + 2 < q.verts.size(); t += 3) {
         const float *a = q.verts[t].position, *b = q.verts[t + 1].position, *c = q.verts[t + 2].position;
         float n[3] = {(b[1] - a[1]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[1] - a[1]),
                       (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2]),
                       (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])};
         const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
         bool behind = false;
         if (l > 1e-8f)
            for (const Plane &pl : planes) {
               if (std::fabs((n[0] * pl.n[0] + n[1] * pl.n[1] + n[2] * pl.n[2]) / l) < 0.98f)
                  continue;
               bool all = true;
               for (int k = 0; k < 3 && all; ++k) {
                  const float *v = q.verts[t + k].position;
                  const float s = v[0] * pl.n[0] + v[1] * pl.n[1] + v[2] * pl.n[2] - pl.d;
                  all = s < -0.0001f && s > -0.05f;
               }
               if (all) {
                  behind = true;
                  break;
               }
            }
         auto &to = behind ? back.verts : keep;
         to.insert(to.end(), q.verts.begin() + t, q.verts.begin() + t + 3);
      }
      if (back.verts.empty())
         continue;
      CapturedPrim s = q;
      s.verts = std::move(back.verts);
      s.flags = RG_MESH_PRIMITIVE_SHADOW_ONLY;
      backs.push_back(std::move(s));
      q.verts = std::move(keep);
   }
   for (CapturedPrim &s : backs)
      prims.push_back(std::move(s));
   prims.erase(std::remove_if(prims.begin(), prims.end(), [](const CapturedPrim &p) { return p.verts.empty(); }),
               prims.end());
}

}   // extern "C" (for a moment)

namespace {

// The last of a captured model's making ready: its bounds, its faces made
// steady and put in last frame's order, its normals, its place off the wall.
// All of it the model's own, so it is done by any thread (EndPool).
void make_ready(CachedObject &c)
{
   for (int k = 0; k < 3; ++k) {
      c.bmin[k] = 1e30f;
      c.bmax[k] = -1e30f;
   }
   for (const CapturedPrim &p : c.prims) {
      if (p.sprite || (p.flags & RG_MESH_PRIMITIVE_TRANSLUCENT))
         continue;   // particles and glows: not the model's body
      for (const RgPrimitiveVertex &v : p.verts)
         for (int k = 0; k < 3; ++k) {
            c.bmin[k] = std::min(c.bmin[k], v.position[k]);
            c.bmax[k] = std::max(c.bmax[k], v.position[k]);
         }
   }
   // only for a model that holds still: sorting a moving one's faces anew
   // each frame broke the match between its frames (its motion), so the
   // denoiser smeared characters as they walked
   bool hasSprites = false;
   for (const CapturedPrim &p : c.prims)
      hasSprites = hasSprites || p.sprite;
   // (a moving one too, now: match_previous puts its faces back in last
   // frame's order as it is given to the path tracer)
   if (g_cfg.steadyFaces && c.whole && !c.steadied) {
      steady_faces(c);
      c.steadied = true;
      if (c.unchanged >= 1 && !hasSprites)
         c.settled = true;
   }
   const uint64_t shapeHash = hash_prims(c.prims);
   // the normals are recomputed only when the shape changed
   size_t total = 0;
   for (const CapturedPrim &p : c.prims)
      total += p.verts.size();
   if (c.normals.size() == total && c.normalsHash == shapeHash) {
      size_t i = 0;
      for (CapturedPrim &p : c.prims)
         for (RgPrimitiveVertex &v : p.verts)
            v.normalPacked = c.normals[i++];
   } else {
      compute_normals(c.prims.data(), c.prims.size());
      c.normals.clear();
      for (const CapturedPrim &p : c.prims)
         for (const RgPrimitiveVertex &v : p.verts)
            c.normals.push_back(v.normalPacked);
      c.normalsHash = shapeHash;
   }
   if (c.fresh && !c.wallApplied && c.whole && c.posed && g_cfg.wallOffset) {
      wall_offset(c);
      c.wallApplied = true;
   }
   if (c.fresh && c.steadied && g_cfg.steadyFaces) {
      match_previous(c);
      c.matched = true;
   }
}

// Models made ready by other threads while the game draws the next ones, all
// done before the models are given to the path tracer (ends_wait). A thief's
// arms, his body double and a few characters in view -- HD ones of 5 to 17
// thousand vertices, captured anew every frame they move -- were 5 to 8 ms of
// every frame here, the most of what the game's thread did in the Tarnished
// Mirror's first mission.
struct EndJob {
   uint32_t obj = 0;
   CachedObject *c = nullptr;   // (stays put in g_objects)
   double secs = 0;
};
struct EndPool {
   std::mutex m;
   std::condition_variable cv, done;
   std::deque<EndJob *> queue;
   std::vector<std::unique_ptr<EndJob>> jobs;   // this frame's (the game's thread's)
   size_t left = 0;
   bool started = false;

   static void run(EndJob &j)
   {
      const bool was = t_endsAway;
      t_endsAway = true;
      const auto t0 = std::chrono::steady_clock::now();
      make_ready(*j.c);
      j.secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      t_endsAway = was;
   }

   void work()
   {
#if defined(__APPLE__)
      pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);   // (the frame waits for it)
#endif
      std::unique_lock<std::mutex> lock(m);
      for (;;) {
         cv.wait(lock, [this] { return !queue.empty(); });
         EndJob *j = queue.front();
         queue.pop_front();
         lock.unlock();
         run(*j);
         lock.lock();
         if (--left == 0)
            done.notify_all();
      }
   }

   void push(uint32_t obj, CachedObject &c)
   {
      if (!started) {
         started = true;
         // (left running to the end: the pool is never freed)
         const unsigned cores = std::thread::hardware_concurrency();
         const unsigned n = std::clamp(cores / 2, 1u, 4u);
         for (unsigned i = 0; i < n; ++i)
            std::thread([this] { work(); }).detach();
      }
      c.pending = true;
      jobs.push_back(std::make_unique<EndJob>());
      EndJob *j = jobs.back().get();
      j->obj = obj;
      j->c = &c;
      {
         std::lock_guard<std::mutex> lock(m);
         queue.push_back(j);
         ++left;
      }
      cv.notify_one();
   }

   void wait()
   {
      if (jobs.empty())
         return;
      const auto t0 = std::chrono::steady_clock::now();
      {
         std::unique_lock<std::mutex> lock(m);
         while (!queue.empty()) {   // (a hand with what no thread has taken up yet)
            EndJob *j = queue.back();
            queue.pop_back();
            lock.unlock();
            run(*j);
            lock.lock();
            --left;
         }
         done.wait(lock, [this] { return left == 0; });
      }
      for (const auto &j : jobs) {
         j->c->pending = false;
         g_capParts.endsAway += j->secs;
         g_capParts.endsAwayModels += 1;
         g_objCost[j->obj].secs += j->secs;
      }
      jobs.clear();
      g_capParts.endsWait += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
   }
};
EndPool &end_pool()
{
   static EndPool *s_pool = new EndPool;   // (never freed: its threads run on)
   return *s_pool;
}
void ends_away(uint32_t obj, CachedObject &c) { end_pool().push(obj, c); }
void ends_wait() { end_pool().wait(); }

}   // namespace

extern "C" {

void RenderRTObjectEnd(void)
{
   CaptureTimer timer;
   PartTimer partTimer(g_capParts.ends);
   const uint32_t obj = g_currentObject;
   g_currentObject = 0;
   struct CostScope {
      uint32_t obj;
      size_t verts = 0;
      std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
      ~CostScope() {
         if (!obj)
            return;
         ObjCost &k = g_objCost[obj];
         k.secs += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
         ++k.ends;
         k.verts = std::max(k.verts, verts);
      }
   } costScope{obj};
   for (const CapturedPrim &p : g_currentCapture)
      costScope.verts += p.verts.size();
   if (!obj || !g_inScene)
      return;
   if (g_texturePass) {
      g_currentCapture.clear();   // (drawn for its textures alone)
      return;
   }
   if (g_freeze) {
      g_currentCapture.clear();
      return;
   }
   {
      auto was = g_objects.find(obj);
      if (was != g_objects.end() && was->second.pending)
         ends_wait();   // (drawn again this frame: another piece of it)
   }
   poster_backs(g_currentCapture);
   // Nothing of the model reached the capture this time (a piece of a model
   // split across cells that its cell clipped away, a draw that bailed
   // out): that says nothing about the model, so what is known of it stays.
   // Replacing it with nothing made models vanish from the traced scene
   // while the game still drew them.
   // all of it smoke, drawn as the volume's puffs: nothing of it to keep
   // (what was known of it -- its sprites, before -- would stay on screen)
   if (g_currentCapture.empty() && g_currentPuffed) {
      g_objects.erase(obj);   // (not one being made ready: waited for above)
      return;
   }
   if (g_currentCapture.empty()) {
      ++g_emptyCaptures;
      // (not known: not asked for out of view again for a moment)
      if (g_objects.find(obj) == g_objects.end()) {
         if (g_emptyOut.size() > 4096)
            g_emptyOut.clear();
         g_emptyOut[obj] = g_frameNumber;
      }
      // logged once a model: first those never captured at all, then (the
      // interesting ones) models captured before that now come empty
      static std::unordered_set<uint32_t> s_emptyLogged, s_lostLogged;
      auto known = g_objects.find(obj);
      if (known != g_objects.end() && !known->second.prims.empty()) {
         static std::unordered_set<uint32_t> s_lostWithDraws;
         if (s_lostLogged.size() < 100 &&
             (s_lostLogged.insert(obj).second ||
              (g_RenderRTCaptureCalls > 0 && s_lostWithDraws.insert(obj).second)))
            log_model_change(obj, "drawn by the game with nothing captured, though captured before (%s; %d draws, %d triangles without a world position)",
                             g_currentWhole ? "whole" : "in pieces", g_RenderRTCaptureCalls, g_RenderRTCaptureDropped);
      } else if (s_emptyLogged.size() < 40 && s_emptyLogged.insert(obj).second)
         log_model_change(obj, "drawn by the game with nothing captured (%s)",
                          g_currentWhole ? "whole" : "in pieces");
      return;
   }
   // (each animated texture's frames' one name: anim_family)
   bool animated = false;
   for (CapturedPrim &p : g_currentCapture)
      if (p.tex && !p.sprite && anim_family(p.tex->source, &p.family))
         animated = true;
   if (g_cfg.thinSeeThrough)
      thin_see_through(g_currentCapture);
   CachedObject &c = g_objects[obj];
   if (c.frame != g_frameNumber && !g_currentWhole && c.whole && !c.prims.empty() && c.posed) {
      // Only a piece of a model this time (drawn split across cells, each
      // piece clipped to its cell), where the whole model is known and has
      // not moved: the whole one stays, else the rest of it -- and its
      // shadow -- went missing until the game next drew it in one piece.
      float pose[6];
      bool same = RenderRTGameObjectPose(obj, pose) != 0;
      for (int k = 0; k < 3 && same; ++k)
         same = std::fabs(pose[k] - c.pose[k]) < 0.01f;
      same = same && pose[3] == c.pose[3] && pose[4] == c.pose[4] && pose[5] == c.pose[5];
      if (same) {
         ++g_pieceCaptures;
         c.frame = g_frameNumber;
         g_currentCapture.clear();
         return;
      }
   }
   // A model never drawn whole -- in pieces, one in each cell it reaches
   // into: Black Parade's chains strung between the towers, 8000 vertices
   // each -- that has not moved: the pieces seen so far, together. Which
   // pieces were drawn changed with where you looked, each new set taken
   // for a new model and all its faces made steady and matched again (16
   // chains, 9 ms a frame looking up at them). A set of known pieces now
   // changes nothing; a new piece is added to them.
   bool merged = false;
   if (!g_currentWhole && !c.whole && !c.prims.empty() && c.posed && c.pieceMerges <= 8 && g_cfg.steadyFaces) {
      if (c.creature < 0)
         c.creature = RenderRTGameObjectIsCreature(obj);
      float pose[6];
      bool same = c.creature == 0 && RenderRTGameObjectPose(obj, pose) != 0;
      for (int k = 0; k < 3 && same; ++k)
         same = std::fabs(pose[k] - c.pose[k]) < 0.01f;
      same = same && pose[3] == c.pose[3] && pose[4] == c.pose[4] && pose[5] == c.pose[5];
      for (const CapturedPrim &p : g_currentCapture)
         same = same && !p.sprite;
      if (same) {
         if (c.pieceKeys.empty())
            for (const CapturedPrim &p : c.prims) {
               const uint64_t th = texture_hash(p.texture);
               for (size_t t = 0; t + 2 < p.verts.size(); t += 3)
                  c.pieceKeys.insert(triangle_key(th, &p.verts[t]));
            }
         std::vector<CapturedPrim> add;
         for (CapturedPrim &p : g_currentCapture) {
            const uint64_t th = texture_hash(p.texture);
            CapturedPrim q;
            bool any = false;
            for (size_t t = 0; t + 2 < p.verts.size(); t += 3)
               if (c.pieceKeys.insert(triangle_key(th, &p.verts[t])).second) {
                  if (!any) {
                     q = p;
                     q.verts.clear();
                     any = true;
                  }
                  q.verts.insert(q.verts.end(), p.verts.begin() + t, p.verts.begin() + t + 3);
               }
            if (any)
               add.push_back(std::move(q));
         }
         if (add.empty()) {
            ++g_pieceCaptures;
            ++c.unchanged;
            c.frame = g_frameNumber;
            g_currentCapture.clear();
            return;
         }
         ++c.pieceMerges;
         for (CapturedPrim &q : add)
            c.prims.push_back(std::move(q));
         c.hash = hash_prims_unordered(c.prims);
         c.fresh = true;
         c.steadied = c.matched = false;
         c.wallApplied = false;
         c.settled = false;
         c.frame = g_frameNumber;
         g_currentCapture.clear();
         merged = true;
      } else {
         c.pieceKeys.clear();
         c.pieceMerges = 0;
      }
   } else if (g_currentWhole) {
      c.pieceKeys.clear();
      c.pieceMerges = 0;
   }
   if (merged) {
      // (the pieces together, as above)
   } else if (c.frame == g_frameNumber) {
      // drawn twice this frame (split across cells): keep both parts, unless
      // the first one already had all of it
      if (g_currentWhole && !c.whole) {
         c.prims = std::move(g_currentCapture);
         c.whole = true;
         c.hash = hash_prims_unordered(c.prims);
         c.fresh = true;
         c.steadied = c.matched = false;
         c.wallApplied = false;
      } else if (!c.whole) {
         for (CapturedPrim &p : g_currentCapture)
            c.prims.push_back(std::move(p));
         c.hash = hash_prims_unordered(c.prims);
         c.fresh = true;
         c.steadied = c.matched = false;
         c.wallApplied = false;
      }
   } else {
      c.whole = g_currentWhole;
      // (in any order: the game draws a model's faces in an order that
      // changes as they turn toward or away from the camera)
      const auto th = std::chrono::steady_clock::now();
      const uint64_t h = hash_prims_unordered(g_currentCapture);
      g_capParts.hashes += std::chrono::duration<double>(std::chrono::steady_clock::now() - th).count();
      // a model that has not changed since it was last made ready: as it was
      // (sorting its faces and finding its normals again each frame cost
      // milliseconds a frame in a busy street)
      // (not a model with camera-facing sprites -- a water stream, a glow:
      // the hash leaves sprites out, so it would never change, and the
      // sprite's animation froze on its first frame)
      bool sprites = false;
      for (const CapturedPrim &p : g_currentCapture)
         sprites = sprites || p.sprite;
      // (the same to within 2 mm, where it has not moved and is not a
      // creature: the camera's wobble, not a change -- same_within)
      bool same = h == c.hash;
      if (!same && !sprites && c.whole && g_currentWhole && g_cfg.steadyFaces && !c.prims.empty() && c.posed) {
         if (c.creature < 0)
            c.creature = RenderRTGameObjectIsCreature(obj);
         float pose[6];
         bool still = c.creature == 0 && RenderRTGameObjectPose(obj, pose) != 0;
         for (int k = 0; k < 3 && still; ++k)
            still = std::fabs(pose[k] - c.pose[k]) < 0.01f;
         still = still && pose[3] == c.pose[3] && pose[4] == c.pose[4] && pose[5] == c.pose[5];
         if (still && same_within(c, g_currentCapture)) {
            same = true;
            ++g_capParts.nearSame;
         }
      }
      // (why a model holding still is captured anew: logged for the first
      // few -- its triangles and its textures, then and now)
      if (!same && !c.prims.empty() && !g_shipping) {
         static std::unordered_map<uint32_t, int> s_anewLogged;
         float pose[6] = {};
         const bool posedNow = RenderRTGameObjectPose(obj, pose) != 0;
         bool still = posedNow && c.posed;
         for (int k = 0; k < 3 && still; ++k)
            still = std::fabs(pose[k] - c.pose[k]) < 0.01f;
         still = still && pose[3] == c.pose[3] && pose[4] == c.pose[4] && pose[5] == c.pose[5];
         // (once it has been captured anew a while: not the first frames, as
         // its textures get their maps and names)
         static std::unordered_map<uint32_t, int> s_anewRun;
         const int run = ++s_anewRun[obj];
         auto logged = s_anewLogged.find(obj);
         const int times = logged == s_anewLogged.end() ? 0 : logged->second;
         if ((run == 8 || run == 60) && times < 2 && (logged != s_anewLogged.end() || s_anewLogged.size() < 16)) {
            s_anewLogged[obj] = times + 1;
            fprintf(stderr, "RT: model %u: %s, %s, %s%s, %s; pose (%.3f %.3f %.3f %d %d %d) was (%.3f %.3f %.3f %d %d %d)\n", obj,
                    still ? "still" : "moved", c.whole ? "whole" : "in pieces", g_currentWhole ? "drawn whole" : "drawn in pieces",
                    sprites ? ", sprites" : "", c.settled ? "settled" : "not settled", pose[0], pose[1], pose[2], int(pose[3]),
                    int(pose[4]), int(pose[5]), c.pose[0], c.pose[1], c.pose[2], int(c.pose[3]), int(c.pose[4]), int(c.pose[5]));
            auto describe = [](const std::vector<CapturedPrim> &ps) {
               std::map<std::string, size_t> tex;
               size_t tris = 0, shadow = 0, alpha = 0;
               for (const CapturedPrim &p : ps) {
                  tex[(p.family.empty() ? p.texture : p.family)] += p.verts.size() / 3;
                  tris += p.verts.size() / 3;
                  if (p.flags & RG_MESH_PRIMITIVE_SHADOW_ONLY)
                     shadow += p.verts.size() / 3;
                  if (p.flags & RG_MESH_PRIMITIVE_ALPHA_TESTED)
                     alpha += p.verts.size() / 3;
               }
               std::string out = std::to_string(ps.size()) + " primitives, " + std::to_string(tris) + " triangles (" +
                                 std::to_string(shadow) + " shadow-only, " + std::to_string(alpha) + " alpha-tested):";
               for (const auto &e : tex)
                  out += " " + e.first + " " + std::to_string(e.second);
               return out;
            };
            // the shape alone (its textures left out): the same or not
            std::vector<CapturedPrim> a = c.prims, b = g_currentCapture;
            for (CapturedPrim &p : a) { p.texture.clear(); p.family.clear(); }
            for (CapturedPrim &p : b) { p.texture.clear(); p.family.clear(); }
            char nm[128];
            RenderRTGameObjectName(obj, nm, sizeof(nm));
            // its triangles (1 mm, by their corners) not in what was kept, and
            // the other way: how many, and the first
            auto keys = [](const std::vector<CapturedPrim> &ps) {
               std::map<std::array<int64_t, 9>, const RgPrimitiveVertex *> out;
               for (const CapturedPrim &p : ps)
                  for (size_t t = 0; t + 2 < p.verts.size(); t += 3) {
                     std::array<std::array<int64_t, 3>, 3> q;
                     for (int k = 0; k < 3; ++k)
                        for (int j = 0; j < 3; ++j)
                           q[k][j] = int64_t(std::llround(p.verts[t + k].position[j] * 1000.0f));
                     std::sort(q.begin(), q.end());
                     std::array<int64_t, 9> key;
                     for (int k = 0; k < 9; ++k)
                        key[k] = q[k / 3][k % 3];
                     out.emplace(key, &p.verts[t]);
                  }
               return out;
            };
            const auto ka = keys(c.prims), kb = keys(g_currentCapture);
            size_t newOnes = 0, goneOnes = 0;
            const RgPrimitiveVertex *firstNew = nullptr;
            for (const auto &e : kb)
               if (!ka.count(e.first) && newOnes++ == 0)
                  firstNew = e.second;
            for (const auto &e : ka)
               if (!kb.count(e.first))
                  ++goneOnes;
            char first[200] = "";
            if (firstNew)
               snprintf(first, sizeof(first), "; the first new one (%.4f %.4f %.4f) (%.4f %.4f %.4f) (%.4f %.4f %.4f)",
                        firstNew[0].position[0], firstNew[0].position[1], firstNew[0].position[2], firstNew[1].position[0],
                        firstNew[1].position[1], firstNew[1].position[2], firstNew[2].position[0], firstNew[2].position[1],
                        firstNew[2].position[2]);
            fprintf(stderr, "RT: model %u \"%s\" captured anew %d times (frame %u; the shape %s; "
                    "%zu triangles new to 1 mm, %zu gone%s): now %s; before %s\n",
                    obj, nm, run, g_frameNumber, hash_prims_unordered(a) == hash_prims_unordered(b) ? "the same" : "changed",
                    newOnes, goneOnes, first, describe(g_currentCapture).c_str(), describe(c.prims).c_str());
         }
      }
      // (the same shape, but other faces toward the camera than when it was
      // made ready -- seen from the other side now: made ready anew; a
      // transformer first captured from behind kept its front face as a
      // back one, only casting shadows, seen from in front)
      const uint64_t frontNow = front_hash(g_currentCapture);
      static const bool s_noTurn = getenv("DARK_TEST_NO_REFRONT") != nullptr;   // (testing: as before)
      const bool turned = frontNow != c.frontHash && !s_noTurn;
      if (!sprites && same && !turned && c.settled && c.whole && g_cfg.steadyFaces) {
         ++c.unchanged;
         c.frame = g_frameNumber;
         c.posed = RenderRTGameObjectPose(obj, c.pose) != 0;
         // its animated textures on their frames now (the shape as it was)
         if (animated)
            for (const CapturedPrim &q : g_currentCapture)
               if (!q.family.empty())
                  for (CapturedPrim &p : c.prims)
                     if (p.family == q.family && p.texture != q.texture) {
                        p.texture = q.texture;
                        p.tex = q.tex;
                        p.texSerial = q.texSerial;
                     }
         g_currentCapture.clear();
         return;
      }
      c.settled = false;
      c.unchanged = same ? c.unchanged + 1 : 0;
      c.hash = h;
      c.frontHash = frontNow;
      // what was given last time becomes the one this capture is matched
      // to, swapped, not copied (a moving character's every vertex was
      // copied every frame); unless it was never given
      if (!c.fresh && g_cfg.steadyFaces) {
         c.prev.swap(c.prims);
         c.prevTaken = true;
      }
      c.prims = std::move(g_currentCapture);
      c.fresh = true;
      c.steadied = c.matched = false;
      c.wallApplied = false;
      c.frame = g_frameNumber;
      c.posed = RenderRTGameObjectPose(obj, c.pose) != 0;
      size_t n = 0;
      double sum[3] = {0, 0, 0};
      for (const CapturedPrim &p : c.prims)
         for (const RgPrimitiveVertex &v : p.verts) {
            for (int k = 0; k < 3; ++k)
               sum[k] += v.position[k];
            ++n;
         }
      float was[3] = {c.center[0], c.center[1], c.center[2]};
      for (int k = 0; k < 3; ++k)
         c.center[k] = n ? float(sum[k] / double(n)) : 0.0f;
      // a model that has not moved but whose captured shape is somewhere
      // else now (drawn with another transform): log where it went
      const float jx = c.center[0] - was[0], jy = c.center[1] - was[1], jz = c.center[2] - was[2];
      // a door or a hatch that jumps (the doors seen flying off as they opened)
      if ((was[0] != 0 || was[1] != 0 || was[2] != 0) && jx * jx + jy * jy + jz * jz > 0.3f * 0.3f) {
         static int s_doorLines = 0;
         char nm[128];
         RenderRTGameObjectName(obj, nm, sizeof(nm));
         std::string low(nm);
         for (char &ch : low)
            ch = char(tolower((unsigned char)ch));
         if (s_doorLines < 100 && (low.find("door") != std::string::npos || low.find("hatch") != std::string::npos ||
                                   low.find("trap") != std::string::npos || low.find("gate") != std::string::npos)) {
            ++s_doorLines;
            fprintf(stderr, "RT: door %u \"%s\" drawn %.2f m from last frame's place: (%.2f %.2f %.2f) -> (%.2f %.2f %.2f), "
                    "the game puts it at (%.2f %.2f %.2f) ft, facing %.0f %.0f %.0f (frame %u)\n",
                    obj, nm, std::sqrt(jx * jx + jy * jy + jz * jz), was[0], was[1], was[2], c.center[0], c.center[1],
                    c.center[2], c.pose[0], c.pose[1], c.pose[2], c.pose[3], c.pose[4], c.pose[5], g_frameNumber);
         }
      }
      if (c.unchanged == 0 && (was[0] != 0 || was[1] != 0 || was[2] != 0) &&
          jx * jx + jy * jy + jz * jz > 1.0f) {
         const RgFloat3D cam = to_rt(g_camera.pos);
         log_model_change(obj, "captured %.1f m from where it was: (%.1f %.1f %.1f) -> (%.1f %.1f %.1f), "
                          "camera (%.1f %.1f %.1f), %zu primitives, %s",
                          std::sqrt(jx * jx + jy * jy + jz * jz), was[0], was[1], was[2], c.center[0],
                          c.center[1], c.center[2], cam.data[0], cam.data[1], cam.data[2], c.prims.size(),
                          g_currentWhole ? "whole" : "in pieces");
      }
   }
   if (costScope.verts >= 384 && g_cfg.endsAway)
      ends_away(obj, c);
   else
      make_ready(c);
   g_currentCapture.clear();
}

int RenderRTWorldWanted(uint32_t serial)
{
   return g_active && (!g_worldValid || serial != g_worldSerial) ? 1 : 0;
}

void RenderRTWorldBegin(uint32_t serial)
{
   g_world.clear();
   g_worldIndex.clear();
   g_worldTextures.clear();
   g_fixtureLights.clear();   // (marked again as the lamps are drawn)
   g_flameLights.clear();
   g_lightOwnerKind.clear();
   g_lightState.clear();
   g_ownedLights.clear();
   g_snapLights.clear();
   g_arcObjects.clear();
   fx_reset();
   g_lightFlameObj.clear();
   // a new world (a mission or a saved game loaded): the models kept from the
   // last one are not this one's, though some have the same numbers and places
   ends_wait();
   g_objects.clear();
   g_worldSerial = serial;
   g_worldValid = false;
   // the last world's light (its pages are given again under new names)
   for (LmPage &pg : g_lmPages)
      if (pg.provided)
         rt.rgMarkOriginalTextureAsDeleted(pg.name);
   g_lmPages.clear();
   ++g_lmGeneration;
   g_nextLmPage = -1;
}

int RenderRTLightmapWanted(void)
{
   return g_active && game_light_supported() ? 1 : 0;
}

void RenderRTWorldPolygonLight(int page, int count, const float *lmuv)
{
   if (page < 0 || page >= RENDER_RT_LIGHTMAP_PAGES || count < 3 || !lmuv)
      return;
   g_nextLmPage = page;
   g_nextLmUv.resize(size_t(count));
   for (int i = 0; i < count; ++i)
      g_nextLmUv[size_t(i)] = RgFloat2D{{lmuv[i * 2], lmuv[i * 2 + 1]}};
}

void RenderRTLightmapRect(int page, int x, int y, int w, int h, const unsigned char *rgba)
{
   const int P = RENDER_RT_LIGHTMAP_PAGE;
   if (page < 0 || page >= RENDER_RT_LIGHTMAP_PAGES || !rgba || w <= 0 || h <= 0 || x < 0 || y < 0 ||
       x + w > P || y + h > P)
      return;
   if (int(g_lmPages.size()) <= page)
      g_lmPages.resize(size_t(page) + 1);
   LmPage &pg = g_lmPages[size_t(page)];
   if (pg.rgba.empty()) {
      pg.rgba.assign(size_t(P) * P * 4, 0);
      snprintf(pg.name, sizeof(pg.name), "thief.gamelight.%u.%d", g_lmGeneration, page);
   }
   for (int row = 0; row < h; ++row)
      memcpy(&pg.rgba[(size_t(y + row) * P + x) * 4], rgba + size_t(row) * w * 4, size_t(w) * 4);
   pg.dirty = true;
}

void RenderRTWorldCell(int cell) { g_worldCell = cell; }

int g_nextUnderWater = 0;
void RenderRTWorldWaterColor(int r, int g, int b)
{
   if (r + g + b > 0) {
      g_waterRgb[0] = float(r);
      g_waterRgb[1] = float(g);
      g_waterRgb[2] = float(b);
   }
}
void RenderRTWorldPolygonUnderWater(float depth)
{
   g_nextUnderWater = std::clamp(int(depth * kMetersPerUnit / 0.25f) + 1, 1, 15);
}

bool g_nextUnderside = false;
void RenderRTWorldPolygonUnderside(void) { g_nextUnderside = true; }

void RenderRTWorldPolygonFacing(float nx, float ny, float nz)
{
   g_nextFacing[0] = nx;
   g_nextFacing[1] = ny;
   g_nextFacing[2] = nz;
   g_nextFacingSet = true;
}

void RenderRTWorldPolygon(int textureId, int flags, int count, const float *xyz, const float *uv)
{
   const bool facingSet = g_nextFacingSet;
   g_nextFacingSet = false;
   const int lmPage = (g_nextLmPage >= 0 && int(g_nextLmUv.size()) == count) ? g_nextLmPage : -1;
   g_nextLmPage = -1;
   const int underWater = g_nextUnderWater;
   g_nextUnderWater = 0;
   // (a water surface is two faces: the one seen from above, and the one
   // from under it, in the water's cell -- kept apart: lava has no underside)
   const bool underside = (flags & kRenderRTWorldWater) && g_nextUnderside;
   g_nextUnderside = false;
   if (count < 3)
      return;
   // its block of the mission, by its first corner
   const RgFloat3D p0 = to_rt(xyz);
   auto block = [](float v) { return uint64_t(std::clamp(int(std::floor(v / kWorldChunk)) + 4096, 0, 8191)); };
   const uint64_t chunk = block(p0.data[0]) | (block(p0.data[1]) << 13) | (block(p0.data[2]) << 26);
   // (and by the page of the game's light its lightmaps are on)
   const uint64_t key = ((uint64_t(uint32_t(textureId) & 0xffffu) << 48) | (uint64_t(flags & 0x0f) << 44) |
                         (uint64_t(lmPage + 1) << 39) | chunk) ^
                        (uint64_t(underWater) * 0x9e3779b97f4a7c15ull) ^   // (and by its depth under water)
                        (underside ? 0x5bd1e9955bd1e995ull : 0ull);
   auto found = g_worldIndex.find(key);
   if (found == g_worldIndex.end()) {
      found = g_worldIndex.emplace(key, g_world.size()).first;
      g_world.push_back(WorldGroup{textureId, flags, {}, {}});
      g_world.back().lmPage = lmPage;
      g_world.back().underWater = underWater;
      g_world.back().underside = underside;
   }
   WorldGroup &g = g_world[found->second];
   if (lmPage >= 0)
      g.lmuv.insert(g.lmuv.end(), g_nextLmUv.begin(), g_nextLmUv.end());
   if (g_worldCell >= 0 && (g.cells.empty() || g.cells.back() != g_worldCell))
      g.cells.push_back(g_worldCell);
   for (int i = 0; i < count; ++i) {
      const RgFloat3D q = to_rt(xyz + i * 3);
      for (int k = 0; k < 3; ++k) {
         g.bmin[k] = std::min(g.bmin[k], q.data[k]);
         g.bmax[k] = std::max(g.bmax[k], q.data[k]);
      }
   }
   // Newell normal
   float nx = 0, ny = 0, nz = 0;
   for (int i = 0; i < count; ++i) {
      const float *a = xyz + i * 3, *b = xyz + ((i + 1) % count) * 3;
      nx += (a[1] - b[1]) * (a[2] + b[2]);
      ny += (a[2] - b[2]) * (a[0] + b[0]);
      nz += (a[0] - b[0]) * (a[1] + b[1]);
   }
   const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
   if (len > 0) { nx /= len; ny /= len; nz /= len; }
   const RgNormalPacked32 normal = rt.rgUtilPackNormal ? rt.rgUtilPackNormal(nx, ny, nz) : 0;
   if (facingSet && len > 0) {
      WorldGroup::Poly wp{};
      for (int i = 0; i < count; ++i) {
         const RgFloat3D q = to_rt(xyz + i * 3);
         for (int k = 0; k < 3; ++k)
            wp.c[k] += q.data[k] / float(count);
      }
      for (int k = 0; k < 3; ++k)
         wp.n[k] = g_nextFacing[k];
      // (the Newell normal's length is twice the area, in Dark units squared)
      wp.area = 0.5f * len * kMetersPerUnit * kMetersPerUnit;
      g.polys.push_back(wp);
   }
   const uint32_t base = uint32_t(g.verts.size());
   for (int i = 0; i < count; ++i) {
      RgPrimitiveVertex v{};
      RgFloat3D p = to_rt(xyz + i * 3);
      memcpy(v.position, p.data, sizeof(v.position));
      v.normalPacked = normal;
      v.texCoord[0] = uv[i * 2];
      v.texCoord[1] = uv[i * 2 + 1];
      v.color = pack_color(1, 1, 1, 1);
      // where its lightmap lies on the page, in the vertex's spare word too: the
      // shaders in rt/bin are built without texture layers, so they read it
      // there (16 bits of u, 16 of v), and the page from layer 3's texture
      if (lmPage >= 0) {
         auto q16 = [](float t) { return uint32_t(std::lround(std::clamp(t, 0.0f, 1.0f) * 65535.0f)); };
         v._pad0 = q16(g_nextLmUv[size_t(i)].data[0]) | (q16(g_nextLmUv[size_t(i)].data[1]) << 16);
      }
      g.verts.push_back(v);
   }
   // A zig-zag strip across the (convex) polygon rather than a fan from one
   // corner: no long slivers, whose wide bounding boxes slow every ray.
   // Same winding as the fan.
   for (int lo = 0, hi = count - 1, k = 0; hi - lo >= 2; ++k) {
      uint32_t a, b, c;
      if ((k & 1) == 0) { a = lo; b = lo + 1; c = hi; ++lo; }
      else { a = lo; b = hi - 1; c = hi; --hi; }
      g.indices.push_back(base + a);
      g.indices.push_back(base + b);
      g.indices.push_back(base + c);
   }
}

void RenderRTWorldEnd(void)
{
   g_worldValid = true;
   g_worldFresh = true;
   size_t verts = 0;
   for (const WorldGroup &g : g_world)
      verts += g.verts.size();
   g_worldCell = -1;
   fprintf(stderr, "RT: world representation: %zu texture groups (by %.0f m blocks), %zu vertices\n",
           g_world.size(), kWorldChunk, verts);
}

void RenderRTWorldTexture(int textureId, void *texture)
{
   g_worldTextures[textureId] = static_cast<RtTexture *>(texture);
}

void RenderRTSun(int on, const float toSun[3], const float rgb[3], float brightness)
{
   const float l = toSun ? std::sqrt(toSun[0] * toSun[0] + toSun[1] * toSun[1] + toSun[2] * toSun[2]) : 0.0f;
   const bool was = g_sun.on;
   g_sun.on = on && l > 1e-4f && brightness > 0.0f && brightness < 1000.0f;
   if (!g_sun.on) {
      if (was)
         fprintf(stderr, "RT: no sunlight in this mission\n");
      return;
   }
   for (int k = 0; k < 3; ++k) {
      g_sun.to[k] = toSun[k] / l;
      g_sun.rgb[k] = std::max(rgb[k], 0.0f);
   }
   if (!was || std::fabs(g_sun.bright - brightness) > 0.01f)
      fprintf(stderr, "RT: the mission's sun: toward (%.2f %.2f %.2f), colour %.2f %.2f %.2f, brightness %.0f\n",
              g_sun.to[0], g_sun.to[1], g_sun.to[2], g_sun.rgb[0], g_sun.rgb[1], g_sun.rgb[2], brightness);
   g_sun.bright = brightness;
}

void RenderRTAmbient(float r, float g, float b)
{
   // one number: RTGL1's glow takes the surface's own colour
   const float a = std::clamp(0.2126f * r + 0.7152f * g + 0.0722f * b, 0.0f, 1.0f);
   if (std::fabs(a - g_levelAmbient) > 1e-4f)
      fprintf(stderr, "RT: level ambient light %.3f %.3f %.3f\n", r, g, b);
   g_levelAmbient = a;
}

void RenderRTLight(uint32_t id, const float pos[3], const float rgb[3], float radius,
                   const float dir[3], float inner, float outer, int reaches, float walk)
{
   if (!g_inScene)
      return;
   // A lamp's or a torch's light known as one from the start, by the object
   // it belongs to: found only once its lamp or flame was drawn, it came on
   // brighter (and a torch's orange and flickering) the moment you turned
   // the corner and saw it -- the light popping in.
   if (id < 0x10000u && !g_lightOwnerKind.count(id)) {
      int kind = 0;
      if (const int owner = ObjAnimLightOwner(int(id))) {
         g_ownedLights[uint32_t(owner)].push_back(id);
         char name[128];
         RenderRTGameObjectName(uint32_t(owner), name, sizeof(name));
         std::string n(name);
         for (char &ch : n)
            ch = char(tolower((unsigned char)ch));
         auto has = [&n](const char *w) { return n.find(w) != std::string::npos; };
         if (has("candle"))
            kind = 3;   // a flame, but small (no heat haze over it)
         else if (has("torch") || has("brazier") || has("flame") || has("fire"))
            kind = 2;
         else if (has("lamp") || has("lantern") || has("lantrn") || has("light") || has("chandelier") ||
                  has("sconce"))
            kind = 1;
      }
      g_lightOwnerKind[id] = kind;
      if (kind < 2) {
         const int mode = ObjAnimLightMode(int(id));
         if (mode == 0 /* flip */ || mode == 2 /* random */ || mode == 9 /* flicker */)
            g_snapLights.insert(id);
      }
      if (kind >= 1)
         g_fixtureLights.insert(id);
      if (kind >= 2)
         g_flameLights.insert(id);
   }
   float peak = std::max({rgb[0], rgb[1], rgb[2]});
   // its flame put out (doused: the particle group off, or gone), the light
   // with it -- whatever the game left it at
   if (auto fl = g_lightFlameObj.find(id); fl != g_lightFlameObj.end() && peak > 0.5f &&
       g_lightOwnerKind[id] != 1 && RenderRTGameParticleLit(fl->second) != 1) {
      static int s_told = 0;
      if (s_told < 20 && !g_lightState[id].flameOut) {
         ++s_told;
         char name[128];
         RenderRTGameObjectName(fl->second, name, sizeof(name));
         fprintf(stderr, "RT: light %u off with its flame (%s, %u)\n", id, name, fl->second);
      }
      g_lightState[id].flameOut = true;
      peak = 0.0f;
   } else if (auto ls = g_lightState.find(id); ls != g_lightState.end())
      ls->second.flameOut = false;
   {
      LightState &s = g_lightState[id];
      const bool offNow = peak <= 0.5f;
      if (s.frame != 0 && offNow != s.off) {
         s.toggles[s.toggleNext] = now_seconds();
         s.toggleNext = (s.toggleNext + 1) % 6;
      }
      s.off = offNow;
      memcpy(s.pos, pos, sizeof(s.pos));
      s.now = peak;
      s.most = std::max(s.most, peak);
      s.frame = g_frameNumber;
   }
   {
      // a timeline of brightness changes (a doused torch: at once, or a fade?)
      static std::unordered_map<uint32_t, float> s_last;
      static int s_lines = 0;
      static const auto s_start = std::chrono::steady_clock::now();
      auto it = s_last.find(id);
      if (rt_log_detail() && it != s_last.end() && std::fabs(it->second - peak) >= 1.0f && s_lines < 3000) {
         ++s_lines;
         fprintf(stderr, "RT: light %u brightness %.1f -> %.1f at %.2f s\n", id, it->second, peak,
                 std::chrono::duration<float>(std::chrono::steady_clock::now() - s_start).count());
      }
      if (it == s_last.end() || std::fabs(it->second - peak) >= 1.0f)
         s_last[id] = peak;
   }
   // (a flickering one stays, at its brightness now -- naught while off: eased)
   if (peak <= 0.5f && !light_flickers(id)) {
      PendingLight d;
      d.id = id;
      memcpy(d.pos, pos, sizeof(d.pos));
      memcpy(d.rgb, rgb, sizeof(d.rgb));
      d.peak = peak;
      g_dimPending.push_back(d);
      return;
   }
   g_lightPositions.push_back(to_rt(pos));
   g_lightPositionIds.push_back(id);
   PendingLight l;
   l.id = id;
   memcpy(l.pos, pos, sizeof(l.pos));
   memcpy(l.rgb, rgb, sizeof(l.rgb));
   memcpy(l.dir, dir, sizeof(l.dir));
   l.radius = radius;
   l.inner = inner;
   l.outer = outer;
   l.peak = peak;
   l.reaches = reaches != 0;
   l.walk = walk;
   g_pendingLights.push_back(l);
}

} // extern "C"

namespace {

// A light's size. A flame's is a flame's (9 cm): at the 25 cm of the
// rest, bigger than the torch round it, the torch's shadow was washed out to
// nothing.
float lightRadius(const PendingLight &L)
{
   return g_flameLights.count(L.id) ? std::min(g_cfg.lightSize, 0.09f) : g_cfg.lightSize;
}

// smooth noise in -1..1 over time (a flame's flicker): random values a
// unit of time apart, eased between
float flame_noise(double t, uint32_t seed)
{
   const double f = std::floor(t);
   auto at = [seed](int64_t k) {
      uint32_t h = uint32_t(k) * 2654435761u ^ seed * 0x9E3779B9u;
      h ^= h >> 15;
      h *= 0x2c1b3c6du;
      h ^= h >> 12;
      h *= 0x297a2d39u;
      h ^= h >> 15;
      return float(h & 0xffffu) / 32767.5f - 1.0f;
   };
   const float u = float(t - f), w = u * u * (3.0f - 2.0f * u);
   return at(int64_t(f)) * (1.0f - w) + at(int64_t(f) + 1) * w;
}

// A lamp's reach for its boost (upload_light): its radius, a small lamp's
// 25 feet when it has none
static float lamp_reach(const PendingLight &L)
{
   return L.radius > 0.0f ? L.radius : 25.0f;
}

// How much more light the path tracer gives a light than one of the
// level's strength (as upload_light reckons it: the lamps', the flames'),
// for the light gem
float light_gain(const PendingLight &L)
{
   const bool fixture = g_fixtureLights.count(L.id) != 0;
   const bool flame = g_flameLights.count(L.id) != 0;
   float g = g_cfg.light * (fixture ? g_cfg.fixtureLight : 1.0f);
   if (fixture && !flame)
      g *= g_cfg.smallLamps * std::sqrt(std::clamp(lamp_reach(L), 25.0f, 72.0f) / 25.0f);
   if (flame)
      g *= 0.6f;
   // (a hanging lamp's wide spot is no longer made a dimmer sphere: upload_light)
   return g;
}

void upload_light(const PendingLight &L)
{
   const float peak = L.peak;
   // Dark's brightness is a light level (0..255 at the source, falling off
   // with distance); RTGL1's intensity is luminous flux. Calibrated by eye.
   // Dark falls off as 1/distance up to the light's radius, RTGL1 as
   // 1/distance^2; a larger source and a lower flux keep the nearby walls
   // from burning out while the far side of a room still receives light.
   // a lamp's or a torch's light: brighter than the level's fill lights
   // (Dark lit the walls around them with baked lightmaps; traced, at the
   // level's own brightness, they hardly showed against their surroundings)
   const bool fixture = g_fixtureLights.count(L.id) != 0;
   float lumens = peak * 4.0f * g_cfg.light * (fixture ? g_cfg.fixtureLight : 1.0f);
   // A small lamp (a lamp's light reaching 25 feet or less, not a flame's):
   // the game reckons it lights a player standing a few metres off -- its
   // light falls as 1/distance to the edge of its reach, a traced light as
   // 1/distance squared -- and the light gem goes by that; traced at the
   // level's calibration, the floor round it looked dark while the gem lit.
   // A bigger one (a chandelier, a lamp the mapper gave a long reach, 48
   // feet and more) the same and more with its reach: the game lights the
   // far side of a hall with it, falling as 1/distance; the traced one,
   // falling as 1/distance squared and given no more than a wall lamp of
   // its brightness, lit the ceiling round it and not much further. (As the
   // square root of its reach over 25 feet, to 72: 1.4x at 48 feet.)
   // (A lamp the mapper gave no reach -- radius 0, Dark's "as far as it goes"
   // -- as a small one: it had none of this, a third of a wall lamp of its
   // brightness, and Black Parade's street lamps lit hardly a patch under
   // them. Not more: a reach of 0 is also every light left at the default.)
   if (fixture && !g_flameLights.count(L.id))
      lumens *= g_cfg.smallLamps * std::sqrt(std::clamp(lamp_reach(L), 25.0f, 72.0f) / 25.0f);
   uint32_t color = pack_color(L.rgb[0] / peak, L.rgb[1] / peak, L.rgb[2] / peak, 1);
   float flamePos[3] = {L.pos[0], L.pos[1], L.pos[2]};
   if (g_flameLights.count(L.id)) {
      // a flame's light: firelight orange (Thief's torches are a pale 88 73 62,
      // white in the path tracer), and a flicker of its own -- the game's
      // torches burn steadily (their anim lights stay at full)
      float c[3] = {L.rgb[0] / peak, L.rgb[1] / peak, L.rgb[2] / peak};
      // (deep firelight, ~1800 K: Thief's pale torch colour kept only a
      // little -- mixed half and half, torches still lit walls near white)
      static const float kFire[3] = {1.0f, 0.50f, 0.17f};
      for (int k = 0; k < 3; ++k)
         c[k] = c[k] * 0.15f + kFire[k] * 0.85f;
      // and softer than the lamps (Raze RT's rt_torch_light 0.6): a flame
      // sits close to its wall, and at a flame's small size the wall beside
      // it burnt out white
      lumens *= 0.6f;
      color = pack_color(c[0], c[1], c[2], 1);
      if (g_cfg.flicker != 2) {
         // a fire's flicker: slow swells, quicker gusts and now and then a
         // dip as the flame gutters (smooth noise, not a sine: no rhythm),
         // and the flame -- the light -- swaying a few centimetres, so the
         // shadows round a torch move as a real one's do
         const double t = now_seconds() + double(L.id % 97) * 3.17;
         const float slow = flame_noise(t * 1.3, L.id), mid = flame_noise(t * 4.1, L.id + 17u),
                     fast = flame_noise(t * 11.0, L.id + 53u);
         float n = 0.45f * slow + 0.35f * mid + 0.20f * fast;   // -1..1
         const float gutter = std::max(0.0f, flame_noise(t * 0.9, L.id + 101u) - 0.55f) * 1.6f;
         lumens *= std::max(0.35f, 1.0f + 0.30f * n - 0.45f * gutter);
         // (Dark units: feet; ~3 cm sideways, ~4 cm up and down)
         flamePos[0] += 0.10f * flame_noise(t * 3.3, L.id + 7u);
         flamePos[1] += 0.10f * flame_noise(t * 3.1, L.id + 11u);
         flamePos[2] += 0.13f * flame_noise(t * 2.7, L.id + 13u);
      }
   }
   const float *dir = L.dir;
   RgLightSphericalEXT sphere{};
   RgLightSpotEXT spot{};
   void *ext;
   // A lamp the mapper lit with a spotlight (a pool under it, the walls
   // around it lit by separate dim fill lights): its glass glows, so it is
   // one light all round, a little dimmer -- it was a spot and a sphere at
   // the same place, two lights the sampler took turns with, the shimmer in
   // the pool under it.
   // (only a hanging lamp's, pointing down: a floodlight aimed up at a
   // statue stays a spot -- its shadow on the wall behind went)
   // (and only a wide one, a lamp's pool: a narrow beam -- a theatre
   // spotlight aimed at a painting, Black Parade's opera -- stays a beam;
   // made a sphere, it lit the whole room)
   const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
   // (Off again: made one light all round, a sphere 1.7 m across, Black
   // Parade's street lamps -- wide spots, 45 degrees -- lit the walls by
   // their lanterns and hardly the street under them, where the same lamps
   // in The Assassins, narrower spots and so left spots, lit a clear pool
   // on the cobbles. A spot it stays, at its full strength, as there.)
   const bool lampSpot = false && fixture && L.inner >= 0.0f && !g_flameLights.count(L.id) &&
                         dl > 0.0f && dir[2] / dl < -0.7f && L.outer < 0.8f;
   if (lampSpot)
      lumens *= 0.6f;
   // Raze RT's rt_light_soft: a strong light is a bigger source, its size
   // growing with the square root of its strength -- the same light in the
   // room, but no white glare burnt into the wall right next to a bright
   // lamp (a source's radiance is its power over its area). Not a flame's:
   // a softened fire's sphere swallowed its own torch (and the torch's
   // shadow went soft again).
   float radius = lightRadius(L);
   if (L.size > 0.0f)
      radius = L.size;
   else if (!g_flameLights.count(L.id) && g_cfg.lightSoft > 0.0f)
      radius = std::max(radius, std::min(1.2f, 0.012f * g_cfg.lightSoft * std::sqrt(std::max(lumens, 0.0f))));
   if (!lampSpot && L.inner >= 0.0f && (dir[0] != 0 || dir[1] != 0 || dir[2] != 0)) {
      const float l = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
      spot = RgLightSpotEXT{
         .sType = RG_STRUCTURE_TYPE_LIGHT_SPOT_EXT,
         .pNext = nullptr,
         .color = color,
         .intensity = lumens,
         .position = to_rt(flamePos),
         .direction = {{dir[0] / l, dir[1] / l, dir[2] / l}},
         .radius = radius,
         // Dark stores the cone as cosines. (A hard-edged one -- inner and
         // outer the same, a theatre spot -- gets a narrow soft rim, so its
         // edge is not one hard, aliased line)
         .angleOuter = std::acos(std::clamp(L.outer, -1.0f, 1.0f)),
         .angleInner = std::min(std::acos(std::clamp(L.inner, -1.0f, 1.0f)),
                                0.9f * std::acos(std::clamp(L.outer, -1.0f, 1.0f))),
      };
      ext = &spot;
   } else {
      // A lamp hung over the street, its light pointing down: it falls off
      // as the game's lights do -- 1/distance, from a metre out to four --
      // not 1/distance squared (Thief's RTGL1: alpha 0xFE in its colour,
      // patch 0034). Traced as a real light, a lamp 3.7 m up lit the wall
      // beside its lantern and left the street under it dark, however
      // bright it was made: the screen's exposure followed the wall.
      if (lampSpot)
         color = (color & 0x00ffffffu) | (0xfeu << 24);
      sphere = RgLightSphericalEXT{
         .sType = RG_STRUCTURE_TYPE_LIGHT_SPHERICAL_EXT,
         .pNext = nullptr,
         .color = color,
         .intensity = lumens,
         .position = to_rt(flamePos),
         .radius = radius,
      };
      ext = &sphere;
   }
   {
      LightGiven &g = g_lightGiven[L.id];
      g.lumens = lumens;
      g.radius = radius;
      g.sphere = ext == &sphere;
      g.fixture = fixture;
      g.flame = g_flameLights.count(L.id) != 0;
      g.lampSpot = lampSpot;
   }
   auto info = RgLightInfo{
      .sType = RG_STRUCTURE_TYPE_LIGHT_INFO,
      .pNext = ext,
      .uniqueID = 0x400000000ull + L.id,
      .isExportable = false,
   };
   if (rt.rgUploadLight(&info) == RG_RESULT_SUCCESS)
      ++g_frameLights;
}

// A torch's light sits where the torch is fixed to the wall, often a few
// centimetres inside it. Dark's own lighting does not mind; a ray-traced
// light inside a wall is shadowed for everything in front of it -- a lit
// torch and a doused one looked the same. Each light is moved out of the
// walls around it (once; the result is kept) until it has room for its size.

uint64_t light_fix_key(const PendingLight &L)
{
   return (uint64_t(L.id) << 40) ^ (uint64_t(uint32_t(int32_t(L.pos[0] * 8))) << 20) ^
          uint64_t(uint32_t(int32_t(L.pos[1] * 8)) * 2654435761u) ^ uint64_t(int32_t(L.pos[2] * 8));
}

// the nearest world surface along each of 26 directions, up to 1 m
float world_clearance(const float p[3], const std::vector<const float *> &tris, float *openDir)
{
   static float dirs[26][3];
   static bool init = false;
   if (!init) {
      int n = 0;
      for (int x = -1; x <= 1; ++x)
         for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z) {
               if (!x && !y && !z)
                  continue;
               const float l = std::sqrt(float(x * x + y * y + z * z));
               dirs[n][0] = x / l; dirs[n][1] = y / l; dirs[n][2] = z / l;
               ++n;
            }
      init = true;
   }
   float minT = 1.0f;
   float open[3] = {0, 0, 0};
   for (const auto &d : dirs) {
      float best = 1.0f;
      for (size_t i = 0; i + 2 < tris.size(); i += 3) {
         float t;
         if (ray_triangle(p, d, tris[i], tris[i + 1], tris[i + 2], t) && t < best)
            best = t;
      }
      minT = std::min(minT, best);
      for (int k = 0; k < 3; ++k)
         open[k] += d[k] * best;
   }
   if (openDir) {
      const float l = std::sqrt(open[0] * open[0] + open[1] * open[1] + open[2] * open[2]);
      for (int k = 0; k < 3; ++k)
         openDir[k] = l > 1e-6f ? open[k] / l : 0.0f;
   }
   return minT;
}

void fix_light_position(const PendingLight &L, LightFix &fix)
{
   fix = LightFix{{0, 0, 0}, 1.0f, true};
   const RgFloat3D c = to_rt(L.pos);
   // the world's triangles within reach
   std::vector<const float *> tris;
   for (const WorldGroup &g : g_world) {
      if (g.flags & (kRenderRTWorldSky | kRenderRTWorldWater | kRenderRTWorldTransparent))
         continue;
      for (size_t k = 0; k + 2 < g.indices.size(); k += 3) {
         const float *a = g.verts[g.indices[k]].position, *b = g.verts[g.indices[k + 1]].position,
                     *e = g.verts[g.indices[k + 2]].position;
         bool near = true;
         for (int j = 0; j < 3 && near; ++j)
            near = std::min({a[j], b[j], e[j]}) < c.data[j] + 1.2f &&
                   std::max({a[j], b[j], e[j]}) > c.data[j] - 1.2f;
         if (near) {
            tris.push_back(a);
            tris.push_back(b);
            tris.push_back(e);
         }
      }
   }
   if (tris.empty())
      return;
   // (a flame's: room for its own small size, a torch's cup's distance
   // from the wall -- not pushed out in front of the torch)
   const float want = g_flameLights.count(L.id) ? std::min(lightRadius(L) + 0.10f, 0.5f)
                                                : std::min(g_cfg.lightSize + 0.05f, 0.5f);
   float p[3] = {c.data[0], c.data[1], c.data[2]}, open[3];
   float clear = world_clearance(p, tris, open);
   fix.before = clear;
   for (int step = 0; step < 12 && clear < want; ++step) {
      if (open[0] == 0 && open[1] == 0 && open[2] == 0)
         break;
      for (int k = 0; k < 3; ++k)
         p[k] += open[k] * 0.05f;
      clear = world_clearance(p, tris, open);
   }
   if (clear >= want * 0.6f)
      for (int k = 0; k < 3; ++k)
         fix.offset[k] = p[k] - c.data[k];
}

// Thief's torches flicker: their brightness jumps every frame. The denoiser
// takes a jump in the light as a change and throws away what it had gathered
// for every pixel that light reaches -- walls by torchlight never settle, the
// crawling splotches. Blood RT smooths its flickering sectors the same way.
// The brightness is eased toward the game's over a fraction of a second.
void smooth_flicker()
{
   static std::unordered_map<uint32_t, std::array<float, 4>> s_state;   // rgb, last frame seen
   static std::chrono::steady_clock::time_point s_last = std::chrono::steady_clock::now();
   static uint32_t s_frame = 0;
   static double s_logAt = 0;
   static uint32_t s_changing = 0, s_counted = 0;
   const auto now = std::chrono::steady_clock::now();
   const float dt = std::clamp(std::chrono::duration<float>(now - s_last).count(), 0.0f, 0.1f);
   s_last = now;
   ++s_frame;
   const float tau = g_cfg.flicker == 2 ? 1.5f : 0.3f;
   const float a = g_cfg.flicker == 1 ? 1.0f : 1.0f - std::exp(-dt / tau);
   for (PendingLight &L : g_pendingLights) {
      auto it = s_state.find(L.id);
      if (it == s_state.end() || it->second[3] + 30 < float(s_frame)) {
         s_state[L.id] = {L.rgb[0], L.rgb[1], L.rgb[2], float(s_frame)};
         continue;
      }
      std::array<float, 4> &st = it->second;
      const float before = std::max({st[0], st[1], st[2]});
      if (std::fabs(L.peak - before) > 0.05f * std::max(before, 1.0f))
         ++s_changing;
      // put out (a torch doused): no easing, it goes dark at once (not a
      // lantern's flicker going off: light_flickers); a flickering lamp's
      // jumps kept, but for a frame's softening ("Nearly steady": eased)
      const float b = (L.peak < 0.15f * before && !light_flickers(L.id)) ? 1.0f
                      : (g_cfg.flicker != 2 && g_snapLights.count(L.id)) ? 1.0f - std::exp(-dt / 0.02f)
                                                                         : a;
      for (int k = 0; k < 3; ++k) {
         st[k] += (L.rgb[k] - st[k]) * b;
         L.rgb[k] = st[k];
      }
      st[3] = float(s_frame);
      L.peak = std::max({L.rgb[0], L.rgb[1], L.rgb[2], 0.01f});
   }
   s_counted += uint32_t(g_pendingLights.size());
   const double t = std::chrono::duration<double>(now.time_since_epoch()).count();
   if (t > s_logAt) {
      if (s_logAt > 0 && s_counted)
         if (rt_log_detail())
         fprintf(stderr, "RT: lights changing brightness: %.1f%% of light-frames (flicker %d)\n",
                 100.0 * double(s_changing) / double(s_counted), g_cfg.flicker);
      s_logAt = t + 5.0;
      s_changing = s_counted = 0;
   }
}

// RTGL1 picks each pixel's candidate lights uniformly from ALL the lights it
// is given (this build has no light grid). A Thief mission has hundreds, so
// nearly every candidate was a far-away light: the lamp next to you was
// rarely tried -- splotchy, unstable light that changed with where you stood.
// Only the lights that matter near the camera are given to it: ranked by
// brightness over distance squared, a light chosen last frame favoured so the
// set does not flicker between frames.
// Lit windows' light. A lit window (a "window" class texture with a glowing
// pane) glowed, but its light reached the street only through the path
// tracer's bounce rays -- next to nothing. Each one -- its polygons near
// each other, facing alike, one window -- is given a soft spotlight just in
// front of it, out into the room or street it faces, as strong as its lit
// pane is large and in the pane's colour. (Not counted in the light gem: the
// game's own windows never lit the player.)
std::vector<PendingLight> g_windowLights;
size_t g_windowLitTextures = size_t(-1);
uint32_t g_windowWorldSerial = 0;

void pane_stats(RtTexture &t)
{
   t.paneFrac = 0.0f;
   const size_t n = size_t(t.width) * t.height;
   if (n == 0 || t.rgba.size() < n * 4)
      return;
   double sum[3] = {0, 0, 0};
   size_t lit = 0;
   const bool stained = t.cls && t.cls->stained;
   std::vector<uint8_t> pane;
   if (!stained)
      pane = rtmat::lit_pane_mask(t.rgba.data(), t.width, t.height);
   for (size_t i = 0; i < n; ++i) {
      const uint8_t *a = &t.rgba[i * 4];
      if (!(stained ? rtmat::stained_pane(a) : pane[i]))
         continue;
      for (int k = 0; k < 3; ++k)
         sum[k] += a[k];
      ++lit;
   }
   t.paneFrac = float(lit) / float(n);
   if (lit) {
      const float hi = float(std::max({sum[0], sum[1], sum[2]}));
      for (int k = 0; k < 3; ++k)
         t.paneRgb[k] = hi > 0 ? float(sum[k]) / hi : 1.0f;
      if (stained) {
         // a stained window's panes of many colours average out near grey:
         // its light a little richer in the colour it leans to
         const float mean = (t.paneRgb[0] + t.paneRgb[1] + t.paneRgb[2]) / 3.0f;
         float top = 0.0f;
         for (float &c : t.paneRgb) {
            c = std::max(0.05f, mean + (c - mean) * 1.6f);
            top = std::max(top, c);
         }
         for (float &c : t.paneRgb)
            c /= std::max(top, 1e-3f);
      }
   }
}

void build_window_lights()
{
   // again when the world changes or another window texture's maps are done
   // (they are made off the main thread: a window glows once its are in)
   size_t litTextures = 0;
   for (const WorldGroup &g : g_world) {
      auto t = g_worldTextures.find(g.textureId);
      if (t != g_worldTextures.end() && t->second && t->second->glows && t->second->cls &&
          (t->second->cls->window || t->second->cls->stained))
         ++litTextures;
   }
   if (litTextures == g_windowLitTextures && g_windowWorldSerial == g_worldSerial)
      return;
   g_windowLitTextures = litTextures;
   g_windowWorldSerial = g_worldSerial;
   g_windowLights.clear();
   struct Window { float c[3], n[3], area; };
   for (const WorldGroup &g : g_world) {
      if (g.flags & (kRenderRTWorldSky | kRenderRTWorldWater))
         continue;
      auto f = g_worldTextures.find(g.textureId);
      if (f == g_worldTextures.end() || !f->second)
         continue;
      RtTexture &t = *f->second;
      if (!t.glows || !t.cls || !(t.cls->window || t.cls->stained))
         continue;
      if (t.paneFrac < 0.0f)
         pane_stats(t);
      if (t.paneFrac <= 0.0f)
         continue;
      // a window's polygons together (a pane and its arch, its halves)
      std::vector<Window> windows;
      for (const WorldGroup::Poly &p : g.polys) {
         Window *into = nullptr;
         for (Window &w : windows) {
            const float dx = w.c[0] - p.c[0], dy = w.c[1] - p.c[1], dz = w.c[2] - p.c[2];
            if (dx * dx + dy * dy + dz * dz < 1.2f * 1.2f &&
                w.n[0] * p.n[0] + w.n[1] * p.n[1] + w.n[2] * p.n[2] > 0.95f) {
               into = &w;
               break;
            }
         }
         if (!into) {
            windows.push_back(Window{{p.c[0], p.c[1], p.c[2]}, {p.n[0], p.n[1], p.n[2]}, p.area});
            continue;
         }
         const float a = into->area + p.area;
         for (int k = 0; k < 3; ++k)
            into->c[k] = (into->c[k] * into->area + p.c[k] * p.area) / std::max(a, 1e-6f);
         into->area = a;
      }
      for (const Window &w : windows) {
         const float lit = w.area * t.paneFrac;   // square metres of lit pane
         if (lit < 0.04f)
            continue;
         PendingLight L{};
         // (a little in front of the pane, out of the wall's shadow)
         for (int k = 0; k < 3; ++k) {
            L.pos[k] = (w.c[k] + w.n[k] * 0.3f) / kMetersPerUnit;
            L.dir[k] = w.n[k];
         }
         // a fill light's strength (Dark's 20-60) for a pane of a square metre or two
         // (stained glass: less of the light behind it gets through, and
         // what does is coloured -- the light from a church's windows)
         L.peak = t.cls->stained ? std::min(160.0f, 45.0f * lit) : std::min(120.0f, 30.0f * lit);
         for (int k = 0; k < 3; ++k)
            L.rgb[k] = t.paneRgb[k] * L.peak;
         L.inner = 0.6f;    // ~53 degrees: full strength
         L.outer = 0.08f;   // ~85 degrees: out to the wall it is in
         L.radius = 0;
         L.size = std::clamp(0.35f * std::sqrt(w.area), 0.12f, 0.6f);
         uint32_t h = 2166136261u;
         for (int k = 0; k < 3; ++k)
            h = (h ^ uint32_t(int32_t(std::lround(w.c[k] * 20.0f)))) * 16777619u;
         L.id = kWindowLightIds | (h & 0x00ffffffu);
         g_windowLights.push_back(L);
      }
   }
   fprintf(stderr, "RT: lit windows: %zu lights from %zu lit window textures\n", g_windowLights.size(), litTextures);
}

// The moon: one directional light, cool and faint, from where the panel says
// (Thief's missions are nights; it lights what is open to the sky -- a
// courtyard, a floor under a window -- and casts the window's shadow). Its
// light counts only where its ray reaches a face of the sky (upload_world),
// not where it found a way out of the level through a gap. Not in the light
// gem's reckoning (gem_value: the mission's own lights, and its own sun).
// the enhanced sky's faces, as last drawn, to the path tracer's rasterized sky
// (drawn from the origin: RgDrawFrameSkyParams.skyViewerPosition). All
// translucent, so they are laid down in the game's order, each over the last,
// as it drew them with the depth test off; an additive draw (a glow) adds.
// The mission's sky for the path tracer: the enhanced sky, or the old star
// field, drawn into the six faces (each face once since the world came); the
// old textured sky, any face of it given this frame or the last.
bool skybox_given(const SkyBoxFace &f) { return f.frame != ~0u && g_frameNumber - f.frame <= 1u && f.tex && f.tex->serial == f.serial; }
bool sky_drawn_in_faces() { return SkyRendererUseEnhanced() || GetSkyMode() == 1; }
bool sky_ready()
{
   if (sky_drawn_in_faces())
      return g_skyFacesSeen == 0x3fu;
   for (const SkyBoxFace &f : g_skyBox)
      if (skybox_given(f))
         return true;
   return false;
}
void upload_sky()
{
   if (!sky_ready())
      return;
   {
      // the backdrop: a cube round the viewer in the dome's colour, under all
      // the rest, so a gap anywhere shows sky, not the screen's old pixels
      if (g_skyBackSum[3] > 0.0)
         for (int k = 0; k < 3; ++k)
            g_skyBackdrop[k] = float(g_skyBackSum[k] / g_skyBackSum[3]);
      static RgPrimitiveVertex box[36];
      const uint32_t c = pack_color(g_skyBackdrop[0], g_skyBackdrop[1], g_skyBackdrop[2], 1.0f);
      const float R = 150.0f;
      static const int faces[6][4][3] = {
         {{1, -1, -1}, {1, 1, -1}, {1, 1, 1}, {1, -1, 1}},     {{-1, 1, -1}, {-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}},
         {{1, 1, -1}, {-1, 1, -1}, {-1, 1, 1}, {1, 1, 1}},     {{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}},
         {{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},     {{-1, 1, -1}, {1, 1, -1}, {1, -1, -1}, {-1, -1, -1}},
      };
      int n = 0;
      for (const auto &f : faces) {
         const int order[6] = {0, 1, 2, 0, 2, 3};
         for (int o : order) {
            RgPrimitiveVertex &d = box[n++];
            d = {};
            for (int k = 0; k < 3; ++k)
               d.position[k] = float(f[o][k]) * R;
            d.color = c;
         }
      }
      auto prim = RgMeshPrimitiveInfo{
         .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_INFO,
         .pNext = nullptr,
         .flags = RG_MESH_PRIMITIVE_SKY | RG_MESH_PRIMITIVE_TRANSLUCENT,
         .primitiveIndexInMesh = 0,
         .pVertices = box,
         .vertexCount = 36,
         .pIndices = nullptr,
         .indexCount = 0,
         .pTextureName = nullptr,
         .textureFrame = 0,
         .color = pack_color(1, 1, 1, 1),
         .emissive = 0.0f,
         .classicLight = 1.0f,
         .emissiveGi = 0.0f,
      };
      upload(0x37ffff000ull, prim);
   }
   if (!sky_drawn_in_faces()) {
      for (int f = 0; f < 6; ++f) {
         SkyBoxFace &b = g_skyBox[f];
         if (!skybox_given(b))
            continue;
         auto prim = RgMeshPrimitiveInfo{
            .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_INFO,
            .pNext = nullptr,
            .flags = RG_MESH_PRIMITIVE_SKY | RG_MESH_PRIMITIVE_TRANSLUCENT,
            .primitiveIndexInMesh = 0,
            .pVertices = b.verts,
            .vertexCount = 6,
            .pIndices = nullptr,
            .indexCount = 0,
            .pTextureName = texture_name(b.tex),
            .textureFrame = 0,
            .color = pack_color(1, 1, 1, 1),
            .emissive = 0.0f,
            .classicLight = 1.0f,
            .emissiveGi = 0.0f,
         };
         upload(0x37fff0000ull + uint64_t(f), prim);
      }
      return;
   }
   // The sky's parts in their order (the dome, its stars, the moon, the
   // clouds), each face's of each: a polygon taken whole reaches into the
   // faces round it, and a face's dome drawn after its neighbour's clouds
   // covered them there.
   int lastLayer = 0;
   for (int f = 0; f < 6; ++f)
      for (const SkyDraw &d : g_skyFaces[f])
         lastLayer = std::max(lastLayer, d.layer);
   for (int layer = 0; layer <= lastLayer; ++layer)
   for (int f = 0; f < 6; ++f) {
      uint64_t k = 0;
      for (const SkyDraw &d : g_skyFaces[f]) {
         ++k;
         if (d.verts.empty() || d.layer != layer)
            continue;
         // a texture since destroyed (its handle reused): not drawn
         if (d.tex && d.tex->serial != d.serial)
            continue;
         const bool additive = d.blend == kRenderBackendBlendAdd;
         auto prim = RgMeshPrimitiveInfo{
            .sType = RG_STRUCTURE_TYPE_MESH_PRIMITIVE_INFO,
            .pNext = nullptr,
            .flags = RG_MESH_PRIMITIVE_SKY | RG_MESH_PRIMITIVE_TRANSLUCENT,
            .primitiveIndexInMesh = 0,
            .pVertices = d.verts.data(),
            .vertexCount = uint32_t(d.verts.size()),
            .pIndices = nullptr,
            .indexCount = 0,
            .pTextureName = texture_name(d.tex),
            .textureFrame = 0,
            .color = pack_color(1, 1, 1, 1),
            // (translucent and emissive: the rasterizer's additive blend)
            .emissive = additive ? 1.0f : 0.0f,
            .classicLight = 1.0f,
            .emissiveGi = 0.0f,
         };
         upload(0x380000000ull + uint64_t(f) * 0x100000ull + k, prim);
      }
   }
}

constexpr uint64_t kMoonLightId = 0x7f0000000ull;
// where the mission's sky has its moon (its first celestial object), kept
// at least 10 degrees over the horizon (a moon set lights nothing)
bool moon_from_sky(float to[3])
{
   float d[3];
   if (!SkyRendererGetCelestialDir(d))
      return false;
   const float flat = std::sqrt(d[0] * d[0] + d[1] * d[1]);
   const float minUp = 0.1736f;   // sin 10 degrees
   const float l = std::sqrt(flat * flat + d[2] * d[2]);
   if (l < 1e-4f)
      return false;
   float up = d[2] / l;
   if (up < minUp) {
      if (flat < 1e-4f)
         return false;
      const float c = std::sqrt(1.0f - minUp * minUp);
      to[0] = d[0] / flat * c;
      to[1] = d[1] / flat * c;
      to[2] = minUp;
      return true;
   }
   to[0] = d[0] / l;
   to[1] = d[1] / l;
   to[2] = up;
   return true;
}

void upload_moon()
{
   if (!sky_light_on() || !g_worldValid)
      return;
   // (to the moon, in the map's axes, z up; the light travels the other way)
   float to[3];
   // A Thief 2 mission's sun, as its lightmaps have it (its direction, colour
   // and brightness: a dusk's low orange sun, a grey day's): the light that
   // gives its outdoors their shape -- without it, only the level's ambient
   const bool sun = g_sun.on && g_cfg.sun > 0.0f;
   float color[3] = {0.70f, 0.78f, 1.0f};
   float intensity = 4.0f * g_cfg.moon * g_cfg.light;
   if (sun) {
      for (int k = 0; k < 3; ++k)
         to[k] = g_sun.to[k];
      const float m = std::max({g_sun.rgb[0], g_sun.rgb[1], g_sun.rgb[2], 1e-3f});
      for (int k = 0; k < 3; ++k)
         color[k] = g_sun.rgb[k] / m;
      // (the game's brightness: 20-50 in Thief 2's own missions, a few
      // lux, a moonlit night's; 150, a sunset's 30)
      intensity = std::min(0.2f * g_sun.bright, 60.0f) * g_cfg.sun * g_cfg.light;
   } else if (!(g_cfg.moonAzimuth < 0 && moon_from_sky(to))) {
      const int azDeg = g_cfg.moonAzimuth < 0 ? 225 : g_cfg.moonAzimuth;
      const float az = float(azDeg) * 0.0174533f, el = float(g_cfg.moonHeight) * 0.0174533f;
      to[0] = std::cos(el) * std::cos(az);
      to[1] = std::cos(el) * std::sin(az);
      to[2] = std::sin(el);
   }
   {
      const float l = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
      g_skyLightToSet = l > 1e-4f;
      for (int k = 0; k < 3 && g_skyLightToSet; ++k)
         g_skyLightTo[k] = to[k] / l;
   }
   auto moon = RgLightDirectionalEXT{
      .sType = RG_STRUCTURE_TYPE_LIGHT_DIRECTIONAL_EXT,
      .pNext = nullptr,
      .color = pack_color(color[0], color[1], color[2], 1.0f),
      // lux: the moon a quarter of what a fill light of the level's strength
      // (a sphere gives its intensity / distance^2: 400 at 5 m, 16) gives a wall nearby
      .intensity = intensity,
      .direction = {{-to[0], -to[1], -to[2]}},
      .angularDiameterDegrees = 0.5f,   // (the moon's own: its shadows' edges less noisy)
   };
   auto info = RgLightInfo{
      .sType = RG_STRUCTURE_TYPE_LIGHT_INFO,
      .pNext = &moon,
      .uniqueID = kMoonLightId,
      .isExportable = false,
   };
   if (rt.rgUploadLight(&info) == RG_RESULT_SUCCESS)
      ++g_frameLights;
}

// An arc's flashing: jumps 24 times a second, now and then out for a moment,
// and a few times a second a bright flash (0..1.6)
float hash01(uint32_t a, uint32_t b)
{
   uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u;
   h ^= h >> 15;
   h *= 0x2C1B3C6Du;
   h ^= h >> 12;
   h *= 0x297A2D39u;
   h ^= h >> 15;
   return float(h & 0xFFFFFFu) / 16777216.0f;
}
float arc_flash(uint32_t obj)
{
   const double t = now_seconds();
   const uint32_t step = uint32_t(int64_t(t * 24.0));
   float level = 0.35f + 0.65f * std::pow(hash01(step, obj), 0.7f);
   if (hash01(step, obj + 3u) < 0.12f)
      level = 0.08f;
   const double b = t * 3.0;
   if (hash01(uint32_t(int64_t(b)), obj + 7u) > 0.75f && b - std::floor(b) < 0.12)
      level = 1.6f;
   return level;
}

// the arcs' lights (g_arcObjects): blue-white, flashing, strong -- an arc
// lights the rock round it in bursts. The mission's own light at an arc (within
// 75 cm of its middle) made so, and lights of the arc's own along it: a big arc
// (BigZapArc, 3-4 m from pole to pole) at each end too, each flashing on its own.
void arc_lights()
{
   if (g_arcObjects.empty())
      return;
   static const float kArc[3] = {0.55f, 0.75f, 1.0f};
   constexpr float kMiddle = 750.0f, kEnd = 500.0f;   // (the game's units: 4 lumens each)
   ends_wait();
   for (uint32_t obj : g_arcObjects) {
      auto it = g_objects.find(obj);
      if (it == g_objects.end())
         continue;
      const CachedObject &co = it->second;
      const float *c = co.center;
      bool found = false;
      for (PendingLight &L : g_pendingLights) {
         if (L.id >= 0x10000u)
            continue;
         const RgFloat3D p = to_rt(L.pos);
         const float dx = p.data[0] - c[0], dy = p.data[1] - c[1], dz = p.data[2] - c[2];
         if (dx * dx + dy * dy + dz * dz > 0.75f * 0.75f)
            continue;
         const float flash = arc_flash(obj);
         const float peak = std::max({L.rgb[0], L.rgb[1], L.rgb[2], kMiddle});
         for (int k = 0; k < 3; ++k)
            L.rgb[k] = peak * kArc[k] * flash;
         L.peak = peak * flash;
         g_snapLights.insert(L.id);
         found = true;
      }
      // its long way, end to end (its box's longest side)
      float half[3] = {0, 0, 0};
      int axis = 0;
      for (int k = 0; k < 3; ++k) {
         half[k] = 0.5f * (co.bmax[k] - co.bmin[k]);
         if (half[k] > half[axis])
            axis = k;
      }
      auto add = [&](uint32_t n, float along, float strength) {
         PendingLight L{};
         L.id = kArcLightIds + obj * 4u + n;
         const float flash = arc_flash(obj * 4u + n);
         for (int k = 0; k < 3; ++k) {
            float m = c[k];
            if (k == axis)
               m += along * half[k];
            L.pos[k] = m / kMetersPerUnit;
            L.rgb[k] = strength * kArc[k] * flash;
            L.dir[k] = 0.0f;
         }
         L.radius = 0.0f;
         L.inner = -1.0f;
         L.outer = 0.0f;
         L.peak = strength * flash;
         L.size = 0.15f;
         L.reaches = true;
         L.walk = -2.0f;
         g_snapLights.insert(L.id);
         g_pendingLights.push_back(L);
      };
      if (!found)
         add(0, 0.0f, kMiddle);
      if (half[axis] > 0.75f) {
         add(1, -0.75f, kEnd);
         add(2, 0.75f, kEnd);
      }
   }
}

// ---- Effects' lights -------------------------------------------------------
// Things the game shows as glowing or burning but gives no light of their own
// (or only a dim white one): found by their archetype and model names among
// the mission's objects (fx_scan, every few frames, so a fireball thrown is
// found as it flies), each given a light that follows it -- coloured, and
// flickering, pulsing or swirling as it should -- and a glow on its model:
//   fire elementals: orange, flickering as a fire does
//   fireballs (a fire mage's, a priest's, a summoning) and fire arrows in
//     flight: orange, flickering; a burst of light where they end
//   flash bombs and flash mines: a blinding white flash where one goes off
//   explosive mines: an orange-white blast
//   crystals (the elemental arrows' crystals) and talismans: a faint light of
//     their element's colour (fire red-orange, water blue, earth green, air
//     white), slowly pulsing
//   the Trickster's portal (the Maw): violet light, swirling
//   the Eye: blue, pulsing; the Lost City's and the mystic's gems: faint
enum FxKind { kFxElemental = 1, kFxFireBolt, kFxFireArrow, kFxFlash, kFxMine, kFxCrystal, kFxTalisman,
              kFxPortal, kFxEye, kFxGem };
struct FxObj {
   int kind = 0;
   float rgb[3] = {1, 1, 1};
   float strength = 0;    // the light's peak, in the game's units (4 lumens each)
   float size = 0.15f;    // its source's radius, metres
   float glow = 0;        // its model's glow
   float pos[3] = {0, 0, 0};
   bool posKnown = false;
   double lastMoved = -10; // when it last moved fast (thrown, flying)
   bool explosion = false; // a fireball's burst itself: no second burst when it goes
};
struct FxBurst {
   uint32_t id;
   float pos[3], rgb[3];
   float peak, life;
   double start;
};
std::unordered_map<uint32_t, FxObj> g_fx;
std::unordered_map<uint32_t, int> g_fxNot;  // objects looked at, none of these: their archetype then
std::vector<FxBurst> g_fxBursts;
uint32_t g_fxBurstNext = 0;
constexpr uint32_t kFxLightIds = 0x03000000u, kFxBurstIds = 0x04000000u, kLavaLightIds = 0x05000000u;

extern "C" void RenderRTGameObjectKind(uint32_t obj, char *arch, int an, char *model, int mn);
extern "C" int RenderRTGameObjectWhere(uint32_t obj, float pos[3]);
extern "C" int RenderRTGameObjectArchetype(uint32_t obj);
extern "C" void RenderRTGameForEachObject(void (*fn)(uint32_t obj, void *user), void *user);

bool fx_classify(uint32_t obj, FxObj &f)
{
   char arch[128], model[64];
   RenderRTGameObjectKind(obj, arch, sizeof(arch), model, sizeof(model));
   std::string a(arch), m(model);
   for (char &ch : a)
      ch = char(tolower((unsigned char)ch));
   for (char &ch : m)
      ch = char(tolower((unsigned char)ch));
   auto has = [](const std::string &s, const char *w) { return s.find(w) != std::string::npos; };
   static const float kFire[3] = {1.0f, 0.45f, 0.15f}, kWater[3] = {0.30f, 0.55f, 1.0f},
                      kEarth[3] = {0.45f, 1.0f, 0.35f}, kAir[3] = {0.85f, 0.92f, 1.0f};
   auto element = [&](const float *fallback) -> const float * {
      if (has(a, "fire") || has(m, "fire") || has(m, "elfire"))
         return kFire;
      if (has(a, "water") || has(a, "h2o") || has(m, "water") || has(m, "elwater"))
         return kWater;
      if (has(a, "earth") || has(m, "earth") || has(m, "elearth"))
         return kEarth;
      if (has(a, "air") || has(m, "elair"))
         return kAir;
      return fallback;
   };
   auto set = [&](int kind, const float *c, float strength, float size, float glow) {
      f.kind = kind;
      memcpy(f.rgb, c, sizeof(f.rgb));
      f.strength = strength;
      f.size = size;
      f.glow = glow;
   };
   // (a particle group -- an elemental's flames, a crystal's sparkles, a
   // talisman's field -- is none of these: its own glow is a sprite's)
   if (has(m, "particle") || m.empty())
      return false;
   if (has(a, "fireelement") || has(a, "fire elemental"))
      set(kFxElemental, kFire, 900, 0.35f, 1.0f);
   else if (m.rfind("fireb", 0) == 0 || m == "fireball" || m == "hamball" || has(a, "magebolt") ||
            has(a, "firebolt") || has(a, "fireball") || has(a, "elementalsummon"))
   {
      set(kFxFireBolt, kFire, 700, 0.15f, 1.5f);
      // (FireBoltExplosion: the fireball's burst, already lit as it went)
      f.explosion = has(a, "explosion") || m.rfind("expl", 0) == 0;
   }
   else if (m == "arrowfir")
      set(kFxFireArrow, kFire, 30, 0.05f, 0.0f);
   else if (m == "flashbom" || m == "flshmine" || has(a, "flashbomb") || has(a, "flashmine") || has(a, "flash mine")) {
      static const float kWhite[3] = {1, 1, 1};
      set(kFxFlash, kWhite, 0, 0.3f, 0.0f);
   } else if (m == "expmine" || m == "exbmine3") {
      static const float kBlast[3] = {1.0f, 0.70f, 0.40f};
      set(kFxMine, kBlast, 0, 0.3f, 0.0f);
   } else if (has(a, "talisman") && !m.empty())
      set(kFxTalisman, element(kAir), 120, 0.1f, 0.8f);
   else if (has(a, "crystal") && !m.empty() && m != "arrow" && !has(m, "cryemit") && !has(m, "particle"))
      set(kFxCrystal, element(kAir), 45, 0.08f, 0.6f);
   else if (has(a, "mawportal") || m == "porthole") {
      static const float kPortal[3] = {0.70f, 0.40f, 1.0f};
      set(kFxPortal, kPortal, 1200, 1.0f, 1.0f);
   } else if (has(a, "theeye")) {
      static const float kEye[3] = {0.40f, 0.60f, 1.0f};
      set(kFxEye, kEye, 300, 0.2f, 1.0f);
   } else if (has(a, "lc_gem") || m == "lcgem" || m == "mysticsl" || m == "mysticht") {
      static const float kGem[3] = {0.45f, 1.0f, 0.75f};
      set(kFxGem, kGem, 35, 0.06f, 0.5f);
   } else
      return false;
   fprintf(stderr, "RT: effect light: %s (object %u, model %s): %s\n", arch, obj, model,
           f.kind == kFxElemental ? "fire elemental"
           : f.kind == kFxFireBolt ? "fireball"
           : f.kind == kFxFireArrow ? "fire arrow"
           : f.kind == kFxFlash ? "flash bomb"
           : f.kind == kFxMine ? "mine"
           : f.kind == kFxCrystal ? "crystal"
           : f.kind == kFxTalisman ? "talisman"
           : f.kind == kFxPortal ? "portal"
           : f.kind == kFxEye ? "the Eye"
                              : "gem");
   return true;
}

void fx_scan()
{
   // (a fireball lives a second: looked for every few frames; an object looked
   // at and found none of these is not looked at again -- unless its number
   // now belongs to another kind of object, the game reusing it)
   static uint32_t s_frame = 0;
   if ((s_frame++ % 4) != 0)
      return;
   RenderRTGameForEachObject(
      [](uint32_t obj, void *) {
         if (g_fx.count(obj))
            return;
         const int arch = RenderRTGameObjectArchetype(obj);
         auto no = g_fxNot.find(obj);
         if (no != g_fxNot.end() && no->second == arch)
            return;
         FxObj f;
         if (fx_classify(obj, f))
            g_fx[obj] = f;
         else
            g_fxNot[obj] = arch;
      },
      nullptr);
}

void fx_burst(const float pos[3], const float rgb[3], float peak, float life)
{
   FxBurst b;
   b.id = kFxBurstIds + (g_fxBurstNext++ & 0xFFFFu);
   memcpy(b.pos, pos, sizeof(b.pos));
   memcpy(b.rgb, rgb, sizeof(b.rgb));
   b.peak = peak;
   b.life = life;
   b.start = now_seconds();
   g_fxBursts.push_back(b);
   g_lightEventFrames = 10;   // (the denoiser lets go: the flash seen at once, not smeared in)
}

}   // namespace

// An object put with another of its kind in a container (a flash mine the
// player picks up, joining the ones carried: contain.cpp's CombineTry, which
// then destroys it): not gone off -- its going makes no flash or blast
extern "C" void RenderRTGameObjectCombined(uint32_t obj)
{
   g_fx.erase(obj);
}

namespace {

void fx_push(uint32_t id, const float pos[3], const float rgb[3], float level, float size)
{
   if (level <= 0.01f)
      return;
   PendingLight L{};
   L.id = id;
   for (int k = 0; k < 3; ++k) {
      L.pos[k] = pos[k];
      L.rgb[k] = rgb[k] * level;
      L.dir[k] = 0.0f;
   }
   L.radius = 0.0f;
   L.inner = -1.0f;
   L.outer = 0.0f;
   L.peak = std::max({L.rgb[0], L.rgb[1], L.rgb[2]});
   L.size = size;
   L.reaches = true;
   L.walk = -2.0f;
   g_snapLights.insert(id);
   g_pendingLights.push_back(L);
}

// the effects' lights this frame, each given to emit (the path tracer's
// fx_push; the OpenGL renderer's GlEffectLights): its id, its object (0 a
// burst's), where (game units), its colour times its strength, its level now,
// its size and whether it is moving
using FxEmit = void (*)(void *user, uint32_t id, uint32_t obj, const float pos[3], const float rgb[3],
                        float level, float size, bool moving);
void fx_step(const float *cam, FxEmit emit, void *user);

void fx_lights()
{
   g_fxGlow.clear();
   if (!g_cfg.effects || !g_inScene)
      return;
   fx_step(g_camera.pos,
           [](void *, uint32_t id, uint32_t, const float pos[3], const float rgb[3], float level, float size,
              bool) { fx_push(id, pos, rgb, level, size); },
           nullptr);
}

void fx_step(const float *cam, FxEmit emit, void *user)
{
   fx_scan();
   const double t = now_seconds();
   static double s_last = t;
   const float dt = float(std::clamp(t - s_last, 1e-3, 0.2));
   s_last = t;
   for (auto it = g_fx.begin(); it != g_fx.end();) {
      const uint32_t obj = it->first;
      FxObj &f = it->second;
      float p[3];
      const int where = RenderRTGameObjectWhere(obj, p);
      if (where == 0) {
         // gone: a flash bomb or a mine went off, a fireball hit (not one
         // picked up and put with the others in the inventory: one in flight,
         // or one gone off away from the player)
         if (f.posKnown) {
            const float dx = f.pos[0] - cam[0], dy = f.pos[1] - cam[1], dz = f.pos[2] - cam[2];
            const float away = std::sqrt(dx * dx + dy * dy + dz * dz);   // feet
            const bool flying = t - f.lastMoved < 0.6;
            static const float kHit[3] = {1.0f, 0.55f, 0.20f};
            if (f.kind == kFxFlash && (flying || away > 6.0f))
               fx_burst(f.pos, f.rgb, 60000.0f, 0.7f);
            else if (f.kind == kFxMine && (flying || away > 5.0f))
               fx_burst(f.pos, f.rgb, 20000.0f, 0.8f);
            else if ((f.kind == kFxFireBolt && !f.explosion) || (f.kind == kFxFireArrow && flying))
               fx_burst(f.pos, kHit, 5000.0f, 0.5f);
         }
         it = g_fx.erase(it);
         continue;
      }
      ++it;
      if (where != 1) {
         f.posKnown = false;   // (held: no light, no glow)
         continue;
      }
      if (f.posKnown) {
         const float dx = p[0] - f.pos[0], dy = p[1] - f.pos[1], dz = p[2] - f.pos[2];
         if (std::sqrt(dx * dx + dy * dy + dz * dz) / dt > 8.0f)
            f.lastMoved = t;
      }
      memcpy(f.pos, p, sizeof(f.pos));
      f.posKnown = true;
      float level = 1.0f;
      float strength = f.strength;
      switch (f.kind) {
      case kFxElemental:
      case kFxFireBolt: {
         const float n = 0.5f * flame_noise(t * 2.3, obj) + 0.3f * flame_noise(t * 7.0, obj + 9u) +
                         0.2f * flame_noise(t * 15.0, obj + 21u);
         level = std::max(0.4f, 1.0f + 0.35f * n);
         break;
      }
      case kFxFireArrow:
         if (t - f.lastMoved < 0.3)
            strength = 500.0f;   // in flight
         level = 1.0f + 0.25f * flame_noise(t * 9.0, obj);
         break;
      case kFxCrystal:
      case kFxTalisman:
      case kFxEye:
      case kFxGem:
         level = 1.0f + 0.18f * float(std::sin(t * 2.0 * 3.14159 * 0.45 + double(obj % 13)));
         break;
      case kFxPortal:
         level = 1.0f + 0.30f * float(std::sin(t * 2.1)) * float(std::sin(t * 0.7 + 1.0));
         break;
      default:
         level = 0.0f;   // (flash bombs and mines: only when they go off)
      }
      float c[3];
      for (int k = 0; k < 3; ++k)
         c[k] = f.rgb[k] * strength;
      emit(user, kFxLightIds + obj, obj, p, c, level, f.size, t - f.lastMoved < 0.6);
      if (f.glow > 0.0f)
         g_fxGlow[obj] = f.glow * std::clamp(level, 0.3f, 1.5f);
   }
   for (auto it = g_fxBursts.begin(); it != g_fxBursts.end();) {
      const float age = float(t - it->start);
      if (age > it->life) {
         it = g_fxBursts.erase(it);
         continue;
      }
      // at full at once, held a moment (a tenth of its life), then dying away
      const float hold = 0.1f * it->life;
      const float level = age < hold ? 1.0f : std::exp(-4.0f * (age - hold) / (it->life - hold));
      float c[3];
      for (int k = 0; k < 3; ++k)
         c[k] = it->rgb[k] * it->peak;
      emit(user, it->id, 0, it->pos, c, level, 0.3f, false);
      ++it;
   }
}

// Lava's light: its glow lights the room only through the bounce rays (RTGL1's
// lava as an area); lights over it -- one over each 4 m square of it, as
// strong as the lava there is large -- light the walls and ceiling round it,
// orange, slowly swelling
std::vector<PendingLight> g_lavaLights;
uint32_t g_lavaWorldSerial = 0;
void build_lava_lights()
{
   g_lavaLights.clear();
   g_lavaWorldSerial = g_worldSerial;
   struct Cell { double area = 0, x = 0, y = 0, z = 0; };
   std::map<std::pair<int, int>, Cell> cells;
   for (const WorldGroup &g : g_world) {
      if (!(g.flags & kRenderRTWorldWater))
         continue;
      auto found = g_worldTextures.find(g.textureId);
      const int lk = lava_kind(g.textureId);
      if (lk == 2 || g.underside ||
          ((found == g_worldTextures.end() || !is_lava(found->second)) && lk == 0))
         continue;
      for (size_t k = 0; k + 2 < g.indices.size(); k += 3) {
         const float *a = g.verts[g.indices[k]].position, *b = g.verts[g.indices[k + 1]].position,
                     *e = g.verts[g.indices[k + 2]].position;
         const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {e[0] - a[0], e[1] - a[1], e[2] - a[2]};
         const float cx = u[1] * v[2] - u[2] * v[1], cy = u[2] * v[0] - u[0] * v[2], cz = u[0] * v[1] - u[1] * v[0];
         const double area = 0.5 * std::sqrt(double(cx) * cx + double(cy) * cy + double(cz) * cz);
         if (area <= 0)
            continue;
         const float m[3] = {(a[0] + b[0] + e[0]) / 3, (a[1] + b[1] + e[1]) / 3, (a[2] + b[2] + e[2]) / 3};
         Cell &c = cells[{int(std::floor(m[0] / 4.0f)), int(std::floor(m[1] / 4.0f))}];
         c.area += area;
         c.x += m[0] * area;
         c.y += m[1] * area;
         c.z += m[2] * area;
      }
   }
   static const float kLava[3] = {1.0f, 0.42f, 0.10f};
   uint32_t n = 0;
   for (auto &e : cells) {
      const Cell &c = e.second;
      if (c.area < 0.5)
         continue;
      PendingLight L{};
      L.id = kLavaLightIds + n++;
      const float strength = float(std::min(120.0 * c.area, 1600.0));
      L.pos[0] = float(c.x / c.area) / kMetersPerUnit;
      L.pos[1] = float(c.y / c.area) / kMetersPerUnit;
      L.pos[2] = (float(c.z / c.area) + 0.5f) / kMetersPerUnit;   // (half a metre over it)
      for (int k = 0; k < 3; ++k) {
         L.rgb[k] = kLava[k] * strength;
         L.dir[k] = 0.0f;
      }
      L.radius = 0.0f;
      L.inner = -1.0f;
      L.outer = 0.0f;
      L.peak = strength;
      L.size = 0.6f;
      L.reaches = true;
      L.walk = -2.0f;
      g_lavaLights.push_back(L);
   }
   if (!g_lavaLights.empty())
      fprintf(stderr, "RT: lava: %zu lights over it\n", g_lavaLights.size());
}

void fx_reset()
{
   g_lavaById.clear();
   g_fx.clear();
   g_fxNot.clear();
   g_fxBursts.clear();
   g_lavaWorldSerial = 0;
}

void lava_lights()
{
   if (g_cfg.lavaGlow <= 0.0f || !g_worldValid)
      return;
   if (g_lavaWorldSerial != g_worldSerial)
      build_lava_lights();
   const double t = now_seconds();
   for (PendingLight L : g_lavaLights) {
      const float swell = 1.0f + 0.15f * flame_noise(t * 0.35, L.id);
      for (float &c : L.rgb)
         c *= swell * g_cfg.lavaGlow;
      L.peak *= swell * g_cfg.lavaGlow;
      g_snapLights.insert(L.id);
      g_pendingLights.push_back(L);
   }
}

void flush_lights()
{
   upload_moon();
   if (g_freezeLights) {
      for (const PendingLight &L : g_frozenLights)
         upload_light(L);
      g_pendingLights.clear();
      g_dimPending.clear();
      return;
   }
   if (g_cfg.windowLight > 0.0f && g_worldValid) {
      if ((g_frameNumber % 30) == 0 || g_windowWorldSerial != g_worldSerial)
         build_window_lights();
      for (PendingLight L : g_windowLights) {
         L.peak *= g_cfg.windowLight;
         for (float &c : L.rgb)
            c *= g_cfg.windowLight;
         g_pendingLights.push_back(L);
      }
   }
   arc_lights();
   fx_lights();
   lava_lights();
   g_lightsTotal = uint32_t(g_pendingLights.size());
   smooth_flicker();
   g_lastOffered = g_pendingLights;
   g_lastDim.swap(g_dimPending);
   g_dimPending.clear();
   // Raze RT's light reach: each light fades with how far it is to walk to
   // from the camera, through the openings -- smoothly, in place, so a light
   // never pops in or out where you stand, and none behind walls a long way
   // round is traced at all.
   if (g_cfg.reach > 0) {
      const RgFloat3D c = to_rt(g_camera.pos);
      const float reach = float(g_cfg.reach);
      std::vector<PendingLight> kept;
      static std::unordered_map<uint32_t, std::pair<float, uint32_t>> s_reach;   // eased reach, frame
      static uint32_t s_reachFrame = 0;
      static auto s_reachT = std::chrono::steady_clock::now();
      const auto reachNow = std::chrono::steady_clock::now();
      const float dt = std::clamp(std::chrono::duration<float>(reachNow - s_reachT).count(), 0.0f, 0.1f);
      s_reachT = reachNow;
      ++s_reachFrame;
      for (PendingLight L : g_pendingLights) {
         float d = L.walk;
         const RgFloat3D p = to_rt(L.pos);
         const float straight = std::sqrt((p.data[0] - c.data[0]) * (p.data[0] - c.data[0]) +
                                          (p.data[1] - c.data[1]) * (p.data[1] - c.data[1]) +
                                          (p.data[2] - c.data[2]) * (p.data[2] - c.data[2]));
         if (d == -2.0f)
            d = straight;
         // A light that shines on a cell on screen (the level's light lists
         // say so) is in reach as for a light seen: its straight distance
         // over 2.5. Walked to through the openings, the lamps lighting a
         // big square's far side, round a corner, were out of reach and
         // came on one by one as you walked toward them.
         if (L.reaches && L.id < 0x10000u)
            d = d < 0.0f ? straight / 2.5f : std::min(d, straight / 2.5f);
         // and one near in a straight line is as near as that (a little
         // more), however far the way round: the light round a corner was
         // far by the walk, then near the moment its room came into view
         // -- it popped in as you turned
         if (L.id < 0x10000u)
            d = d < 0.0f ? straight * 1.3f : std::min(d, straight * 1.3f);
         if (d < 0.0f)
            continue;
         float t = std::clamp((reach - d) / (reach * 0.33f), 0.0f, 1.0f);
         t = t * t * (3.0f - 2.0f * t);
         // eased over time (up in half a second, down in a little more):
         // what is left of a jump comes on gently
         {
            auto r = s_reach.find(L.id);
            if (r == s_reach.end() || r->second.second + 2 < s_reachFrame)
               s_reach[L.id] = {t, s_reachFrame};
            else {
               float &was = r->second.first;
               const float rate = t > was ? dt / 0.5f : dt / 0.8f;
               was = t > was ? std::min(t, was + rate) : std::max(t, was - rate);
               r->second.second = s_reachFrame;
               t = was;
            }
         }
         if (t <= 0.002f)
            continue;
         for (float &x : L.rgb)
            x *= t;
         L.peak *= t;
         kept.push_back(L);
      }
      g_pendingLights.swap(kept);
   }
   // A light that shines on none of the cells around the camera or in view
   // is behind walls (the level's own lighting says so): every candidate
   // RTGL1 spent on it would be shadowed, the splotches in dark places.
   // Never one within 15 m: those are kept whatever the level's lists say.
   if (g_cfg.lightCull && g_cfg.reach <= 0) {
      const RgFloat3D c = to_rt(g_camera.pos);
      g_pendingLights.erase(
         std::remove_if(g_pendingLights.begin(), g_pendingLights.end(),
                        [&c](const PendingLight &L) {
                           if (L.reaches)
                              return false;
                           const RgFloat3D p = to_rt(L.pos);
                           const float dx = p.data[0] - c.data[0], dy = p.data[1] - c.data[1],
                                       dz = p.data[2] - c.data[2];
                           return dx * dx + dy * dy + dz * dz > 15.0f * 15.0f;
                        }),
         g_pendingLights.end());
   }
   g_lightsReaching = uint32_t(g_pendingLights.size());
   const RgFloat3D cam = to_rt(g_camera.pos);
   // (at most so many, the strongest where the camera is -- with a reach too:
   // a courtyard's 160 lights within 30 m walked cost the graphics card twice
   // the direct light of a room's 15, most of them a faint touch far off)
   size_t keep = g_cfg.maxLights > 0 ? size_t(g_cfg.maxLights)
                 : g_cfg.reach > 0 ? size_t(512) : g_pendingLights.size();
   // The lights lighting what is on screen come first, and the cap gives way
   // for them (up to twice it): with 64 of 155 traced, chosen nearest first,
   // the lamps down Black Parade's streets came and went as you walked --
   // lit walls in view going dark and lighting up again.
   {
      size_t seen = 0;
      for (const PendingLight &L : g_pendingLights)
         seen += L.id < 0x10000u && portal_rt_light_seen(int(L.id));
      if (g_cfg.maxLights > 0)
         keep = std::max(keep, std::min(seen, keep * 2));
   }
   static std::unordered_map<uint32_t, uint32_t> s_chosen;   // id -> frame last chosen
   static uint32_t s_frame = 0;
   ++s_frame;
   if (g_pendingLights.size() > keep) {
      for (PendingLight &L : g_pendingLights) {
         const RgFloat3D p = to_rt(L.pos);
         const float dx = p.data[0] - cam.data[0], dy = p.data[1] - cam.data[1],
                     dz = p.data[2] - cam.data[2];
         const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
         float score = L.peak / std::max(d * d, 9.0f);
         // a light whose reach (Dark's radius) ends well before the camera
         const float reach = L.radius * kMetersPerUnit;
         if (L.radius > 0 && d > reach + 15.0f)
            score *= 0.05f;
         // (lighting something on screen: before any that does not; and
         // among those its distance counts less -- a far wall in view is lit
         // by its own lamp, however far the camera is)
         if (L.id < 0x10000u && portal_rt_light_seen(int(L.id)))
            score = 1e6f + L.peak / std::max(d, 3.0f);
         auto it = s_chosen.find(L.id);
         if (it != s_chosen.end() && it->second + 1 == s_frame)
            score *= 1.5f;
         L.score = score;
      }
      std::nth_element(g_pendingLights.begin(), g_pendingLights.begin() + keep,
                       g_pendingLights.end(),
                       [](const PendingLight &a, const PendingLight &b) { return a.score > b.score; });
      g_pendingLights.resize(keep);
   }
   // the test switch: the light nearest the camera off for 20 frames, on for 20
   if (g_blinkTest && !g_pendingLights.empty()) {
      if (g_blinkId == ~0u) {
         float best = 1e30f;
         for (const PendingLight &L : g_pendingLights) {
            const RgFloat3D p = to_rt(L.pos);
            const float dx = p.data[0] - cam.data[0], dy = p.data[1] - cam.data[1],
                        dz = p.data[2] - cam.data[2];
            if (dx * dx + dy * dy + dz * dz < best) {
               best = dx * dx + dy * dy + dz * dz;
               g_blinkId = L.id;
            }
         }
         fprintf(stderr, "RT: blinking light %u\n", g_blinkId);
      }
      if ((s_frame / 20) % 2 == 1)
         g_pendingLights.erase(std::remove_if(g_pendingLights.begin(), g_pendingLights.end(),
                                              [](const PendingLight &L) { return L.id == g_blinkId; }),
                               g_pendingLights.end());
   }
   int fixesLeft = 6;   // the new ones this frame (a few ms at most)
   for (PendingLight &L : g_pendingLights) {
      if (g_cfg.lightFix && L.id < 0x10000u) {
         LightFix &fix = g_lightFixes[light_fix_key(L)];
         // (again once it is known to be a flame's: found before its flame
         // was seen, a torch's light was pushed out in front of the torch)
         const bool flame = g_flameLights.count(L.id) != 0;
         if (fix.done && fix.asFlame != flame)
            fix = LightFix{};
         if (!fix.done && fixesLeft-- > 0) {
            fix_light_position(L, fix);
            fix.asFlame = flame;
         }
         if (fix.done)
            for (int k = 0; k < 3; ++k)
               L.pos[k] += fix.offset[k] / kMetersPerUnit;
      }
      s_chosen[L.id] = s_frame;
   }
   // A light that comes into the traced set (walking up to it) fades in over
   // a moment, and one that drops out of it fades out, instead of appearing
   // or vanishing at once: the lights "loading in" ahead of you. One switched
   // on or put out in the game changes at once, as there.
   {
      static std::unordered_map<uint32_t, float> s_fade;
      static std::unordered_map<uint32_t, PendingLight> s_seen;
      static std::unordered_map<uint32_t, bool> s_dimBefore;
      static auto s_t = std::chrono::steady_clock::now();
      const auto tn = std::chrono::steady_clock::now();
      const float dt = std::clamp(std::chrono::duration<float>(tn - s_t).count(), 0.0f, 0.1f);
      s_t = tn;
      const float step = g_cfg.lightFade ? dt / 0.6f : 1.0f;
      const bool first = s_seen.empty();
      std::unordered_map<uint32_t, bool> chosen, offered, dim;
      for (const PendingLight &L : g_pendingLights)
         chosen[L.id] = true;
      for (const PendingLight &L : g_lastOffered)
         offered[L.id] = true;
      for (const PendingLight &L : g_lastDim)
         dim[L.id] = true;
      auto upload_scaled = [](PendingLight L, float f) {
         f = std::clamp(f, 0.0f, 1.0f);
         if (f < 1.0f) {
            const float peak = std::max(L.peak * f, 0.01f);
            const float scale = peak / std::max(L.peak, 0.01f);
            for (float &c : L.rgb)
               c *= scale;
            L.peak = peak;
         }
         upload_light(L);
      };
      for (const PendingLight &L : g_pendingLights) {
         auto it = s_fade.find(L.id);
         if (it == s_fade.end()) {
            if (!first && s_dimBefore.count(L.id) && !light_flickers(L.id))
               g_lightEventFrames = 10;   // lit in the game (not a flicker's coming on)
            // (an effect's light -- a flash, a fireball, an arc -- at full at
            // once: faded in over 0.6 s, a flash bomb's third of a second
            // never reached a tenth of its strength)
            const bool effect = L.id >= kArcLightIds && L.id < 0x05000000u;
            it = s_fade.emplace(L.id, (first || effect || s_dimBefore.count(L.id)) ? 1.0f : 0.0f).first;
         }
         it->second = std::min(1.0f, it->second + step);
         upload_scaled(L, it->second);
         s_seen[L.id] = L;
      }
      for (auto it = s_seen.begin(); it != s_seen.end();) {
         const uint32_t id = it->first;
         if (chosen.count(id)) {
            ++it;
            continue;
         }
         float &f = s_fade[id];
         // out in the game (or gone): not faded, the ghost below takes it
         if (dim.count(id) && !light_flickers(id))
            g_lightEventFrames = 10;   // put out in the game
         if (dim.count(id) || !offered.count(id) || g_cfg.reach > 0 || (f -= step) <= 0.0f) {
            s_fade.erase(id);
            it = s_seen.erase(it);
            continue;
         }
         // the light as the game has it now, at its fading strength
         PendingLight L = it->second;
         // (with the reach, it faded out in place: as last given)
         if (g_cfg.reach <= 0)
         for (const PendingLight &O : g_lastOffered)
            if (O.id == id) {
               const float off[3] = {L.pos[0] - O.pos[0], L.pos[1] - O.pos[1], L.pos[2] - O.pos[2]};
               L = O;
               // keep the moved-out-of-the-wall position
               for (int k = 0; k < 3; ++k)
                  L.pos[k] += off[k];
               break;
            }
         upload_scaled(L, f);
         chosen[id] = true;   // still given: not a light gone for the ghost below
         ++it;
      }
      s_dimBefore = dim;
      // the ones still fading count as given
      std::vector<PendingLight> stillFading;
      for (const auto &e : s_seen)
         if (!std::any_of(g_pendingLights.begin(), g_pendingLights.end(),
                          [&e](const PendingLight &L) { return L.id == e.first; }))
            stillFading.push_back(e.second);
      g_fadingOut.swap(stillFading);
   }
   // A light that goes out (a doused torch) or is no longer among those
   // traced is still given, at no brightness, for half a second. Gone from
   // the list at once, the denoiser could not measure the change -- its
   // test re-lights last frame's samples with this frame's lights, and a
   // light that is not there is not a change -- so the torch's glow on the
   // walls stayed for seconds. Seen dark, the change is found at once.
   {
      static std::unordered_map<uint32_t, std::pair<PendingLight, int>> s_fading;
      static std::vector<PendingLight> s_prev;
      std::unordered_map<uint32_t, bool> now;
      for (const PendingLight &L : g_pendingLights)
         now[L.id] = true;
      for (const PendingLight &L : g_fadingOut)
         now[L.id] = true;
      {
         // the traced set's changes, for matching against lighting that pops
         static int s_lines = 0;
         std::unordered_map<uint32_t, bool> before;
         for (const PendingLight &L : s_prev)
            before[L.id] = true;
         auto dist = [&cam](const PendingLight &L) {
            const RgFloat3D p = to_rt(L.pos);
            const float dx = p.data[0] - cam.data[0], dy = p.data[1] - cam.data[1],
                        dz = p.data[2] - cam.data[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
         };
         if (rt_log_detail() && !s_prev.empty() && s_lines < 4000) {
            for (const PendingLight &L : g_pendingLights)
               if (!before.count(L.id) && s_lines++ < 4000)
                  fprintf(stderr, "RT: light %u joins the traced set, %.1f m away (frame %u)\n", L.id,
                          dist(L), g_frameNumber);
            for (const PendingLight &L : s_prev)
               if (!now.count(L.id) && s_lines++ < 4000)
                  fprintf(stderr, "RT: light %u leaves the traced set, %.1f m away (frame %u)\n", L.id,
                          dist(L), g_frameNumber);
         }
      }
      for (const PendingLight &L : s_prev)
         if (!now.count(L.id) && !s_fading.count(L.id) &&
             // (one faded out by its distance is not a change: not given dark)
             (g_cfg.reach <= 0 || std::any_of(g_lastDim.begin(), g_lastDim.end(),
                                              [&L](const PendingLight &D) { return D.id == L.id; })))
            s_fading[L.id] = {L, 30};
      for (auto it = s_fading.begin(); it != s_fading.end();) {
         if (now.count(it->first) || --it->second.second < 0) {
            it = s_fading.erase(it);
            continue;
         }
         PendingLight dark = it->second.first;
         const float scale = 0.01f / std::max(dark.peak, 0.01f);
         for (float &c : dark.rgb)
            c *= scale;
         dark.peak = 0.01f;
         upload_light(dark);
         ++it;
      }
      s_prev = g_pendingLights;
      s_prev.insert(s_prev.end(), g_fadingOut.begin(), g_fadingOut.end());
   }
   g_lastLights = g_pendingLights;
   g_pendingLights.clear();
}

} // namespace

extern "C" {

} // extern "C"
#pragma pack(pop)

namespace darkrt {
void ApplyOutputSize()
{
   if (g_active)
      apply_output_size();
}
} // namespace darkrt

// ---- the OpenGL renderer's bump maps (rt_backend_internal.h) ----------------
namespace darkrt {
struct GlMat {
   std::vector<uint8_t> rgba;
   std::shared_ptr<MatJob> job;
};

std::string GlMaterialSource(float *illum)
{
   std::string out;
   sResImageInfo info;
   if (illum)
      *illum = 0.0f;
   if (g_pendingSource && ResImageInfoFind(g_pendingSource, &info) && info.name[0]) {
      out = info.name;
      if (illum)
         *illum = info.illumStrength > 0 && info.illumMap[0] ? info.illumStrength : 0.0f;
   }
   g_pendingSource = nullptr;
   return out;
}

void *GlMaterialStart(const std::string &source, const void *rgba, int w, int h, int rowBytes)
{
   if (source.empty() || !rgba || w < 4 || h < 4 || rowBytes < w * 4)
      return nullptr;
   static bool s_ready = false;
   if (!s_ready) {
      // (the path tracer not running: its folder and settings, for the maps'
      // names to be those it gave them -- its crevices are in the hash)
      s_ready = true;
      if (g_rtDir.empty()) {
         const char *env = getenv("THIEF_RT_DIR");
         const std::string c = env && *env ? env : "rt";
         char resolved[PATH_MAX];
         g_rtDir = realpath(c.c_str(), resolved) ? resolved : c;
      }
      if (!g_active)
         load_settings();
   }
   if (!g_cfg.materials || g_rtDir.empty())
      return nullptr;
   if (g_matDir.empty()) {
      g_matDir = g_rtDir + "/mat_dev";
      mkdir(g_matDir.c_str(), 0755);
   }
   rtmat::load_table(g_rtDir);
   const rtmat::Class *c = rtmat::class_of(source);
   // (no bumps; a window, its glass mask in its maps' name)
   if (!c || c->none || c->bump <= 0 || c->window)
      return nullptr;
   GlMat *m = new GlMat;
   m->rgba.resize(size_t(w) * h * 4);
   for (int y = 0; y < h; ++y)
      memcpy(m->rgba.data() + size_t(y) * w * 4, static_cast<const uint8_t *>(rgba) + size_t(y) * rowBytes,
             size_t(w) * 4);
   m->job = std::make_shared<MatJob>();
   m->job->rgba = m->rgba.data();
   m->job->w = w;
   m->job->h = h;
   m->job->cls = c;
   m->job->source = source;
   m->job->crevice = g_cfg.crevice;
   m->job->glNormal = true;
   job_name(*m->job);
   mat_pool().push(m->job);
   return m;
}

int GlMaterialPoll(void *handle, std::vector<uint8_t> &normal, int &w, int &h)
{
   GlMat *m = static_cast<GlMat *>(handle);
   if (!m)
      return -1;
   const int s = m->job->state.load();
   if (s == 3)
      return -1;
   if (s != 2)
      return 0;
   if (m->job->normal.empty())
      return -1;
   normal.swap(m->job->normal);
   w = m->job->nw;
   h = m->job->nh;
   return 1;
}

void GlMaterialFree(void *handle)
{
   GlMat *m = static_cast<GlMat *>(handle);
   if (!m)
      return;
   int waiting = 0;
   if (!m->job->state.compare_exchange_strong(waiting, 3))
      while (m->job->state.load() == 1)
         std::this_thread::sleep_for(std::chrono::milliseconds(1));
   delete m;
}

std::unordered_map<uint32_t, float> g_glGlow;   // (GlEffectLights': by object)
float GlObjectGlow(uint32_t obj)
{
   const auto it = g_glGlow.find(obj);
   return it != g_glGlow.end() ? it->second : 0.0f;
}

int GlEffectLights(const float cam[3], GlEffectLight *out, int max)
{
   if (!cam || !out || max <= 0)
      return 0;
   struct Got { std::vector<GlEffectLight> v; const float *cam; } got{{}, cam};
   fx_step(cam,
           [](void *user, uint32_t id, uint32_t obj, const float pos[3], const float rgb[3], float level,
              float size, bool moving) {
              Got &g = *static_cast<Got *>(user);
              if (level <= 0.01f)
                 return;
              GlEffectLight L{};
              L.id = int(id);
              L.obj = obj;
              L.moving = moving;
              L.size = size;
              for (int k = 0; k < 3; ++k) {
                 L.pos[k] = pos[k];
                 L.rgb[k] = rgb[k] * level;
              }
              const float dx = pos[0] - g.cam[0], dy = pos[1] - g.cam[1], dz = pos[2] - g.cam[2];
              L.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
              if (L.distance < 90.0f)
                 g.v.push_back(L);
           },
           &got);
   // (the path tracer's glow of the effects' models: the OpenGL renderer's
   // own copy, their lighting lifted -- a water crystal faint on its shelf)
   g_glGlow.swap(g_fxGlow);
   g_fxGlow.clear();
   std::sort(got.v.begin(), got.v.end(),
             [](const GlEffectLight &a, const GlEffectLight &b) { return a.distance < b.distance; });
   const int n = std::min(max, int(got.v.size()));
   std::copy(got.v.begin(), got.v.begin() + n, out);
   return n;
}

void GlEffectsReset()
{
   fx_reset();
   g_glGlow.clear();
}
}   // namespace darkrt

// The glow of an effect's model (a crystal, an elemental, a fireball) for the
// OpenGL renderer's model lighting (objlight.c); 0 none
extern "C" float RenderGLObjectGlow(uint32_t obj) { return darkrt::GlObjectGlow(obj); }
