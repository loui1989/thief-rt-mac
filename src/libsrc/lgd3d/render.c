// $Header: x:/prj/tech/libsrc/lgd3d/RCS/render.c 1.26 1998/07/06 15:32:20 buzzard Exp $
#include <mprintf.h>
#include <stdio.h>

#include <math.h>

#include <memall.h>
#include <tmpalloc.h>
#include <r3ds.h>
#include <g2.h>
#include <lgassert.h>
#include <lgd3d.h>
#include <tmgr.h>
#include <tdrv.h>
#include <dbg.h>

#include <texture.h>
#include <render_backend.h>
#include <resmatpass.h>
#include <string.h>
#include <time.h>
#ifdef DARK_RT
#include <render_rt.h>
// r3d's camera-to-world transform (libsrc/r3d/block.c)
extern float r3d_rt_c2w[12];
extern int r3d_rt_c2w_valid;
extern int r3d_rt_project_space;
extern int r3d_rt_backface;
// RenderRTDrawWorld: the triangles are shadow-only (see r3d_rt_backface)
extern int g_RenderRTShadowOnly;
// set while lgd3d draws a glowing sprite (lgd3d_hack_light)
extern int g_RenderRTEmissiveSprite;
// for the ray tracer's log: this model's draws, and its triangles dropped
// for want of a world position
extern int g_RenderRTCaptureCalls, g_RenderRTCaptureDropped;
#endif
extern void *g_ModernTextures[LGD3D_MAX_TEXTURES];
extern grs_bitmap *g_ModernBitmaps[LGD3D_MAX_TEXTURES];
extern void *g_ModernWhiteTexture;
extern int g_ModernTextureLevel;
extern uchar *lgd3d_clut;

#ifdef MONO_SPEW
#define put_mono(c) \
do { \
   uchar *p_mono = (uchar *)0xb0080; \
   *p_mono = c;                      \
} while (0)
#else
#define put_mono(c)
#endif

BOOL lgd3d_punt_buffer = FALSE;
static BOOL primitives_pending = FALSE;
static void flush_primitives(void);

#define Flush()               \
do {                          \
   if (primitives_pending)    \
      flush_primitives();     \
} while (0)


typedef struct sLgd3dVertex {
   float sx, sy, sz, rhw;
   uint32 color, specular;
   float tu, tv;
#ifdef DARK_RT
   float wx, wy, wz;   // world position, for the ray tracer
   int wvalid;
   // the material's own colour before lgd3d's lighting, for untextured
   // polygons (0: use color). The path tracer lights them itself.
   uint32 rtcolor;
   int wback;          // a culled (back) face kept for shadows
#endif
} sLgd3dVertex;

#ifdef DARK_RT
#define rt_set_world(_d, _p) \
do { \
   const float *_m = r3d_rt_c2w; \
   float _x = (float)(_p)->x, _y = (float)(_p)->y, _z = (float)(_p)->z; \
   (_d)->wx = _m[0]*_x + _m[1]*_y + _m[2]*_z + _m[3]; \
   (_d)->wy = _m[4]*_x + _m[5]*_y + _m[6]*_z + _m[7]; \
   (_d)->wz = _m[8]*_x + _m[9]*_y + _m[10]*_z + _m[11]; \
   (_d)->wvalid = r3d_rt_c2w_valid && (g_RenderRTCaptureVertices || g_RenderGLWorldPositions); \
   (_d)->wback = r3d_rt_backface; \
} while (0)
#define rt_clear_world(_d) ((_d)->wvalid = 0)
#else
#define rt_set_world(_d, _p) ((void)0)
#define rt_clear_world(_d) ((void)0)
#endif

static uint32 PackColor(int r, int g, int b, int a)
{
   return ((uint32)(a & 0xff) << 24) | ((uint32)(r & 0xff) << 16) |
          ((uint32)(g & 0xff) << 8) | (uint32)(b & 0xff);
}

BOOL lgd3d_save_poly;
BOOL lgd3d_z_normal = TRUE;

static float fog_tabledensity;

typedef struct cliprect {
   float left, right, top, bot;
} cliprect;

cliprect lgd3d_clip;

#ifdef REALLY_EGREGIOUS_SPEW
#include <mprintf.h>
#define start(s) mprintf("tf%s",s)
#define end() mprint(".")
#else
#define start(s)
#define end()
#endif

double z2d = 1.0;
double w2d = 1.0;
static double z_near = 1.0;
static double z_far = 200.0;
static double inv_z_far = 1.0 / 200.0;
static double z1 = 200.0 / 199.0; // z_far / (z_far - z_near)
static double z2 = 200.0 / 199.0; // z_near * z_far / (z_far - z_near)
static double zbias = 0.0;
static BOOL zbuffer;
static BOOL zwrite;
static BOOL zcompare;

void lgd3d_clear_z_rect(int x0, int y0, int x1, int y1)
{
   RenderBackendClearDepth();
}

void lgd3d_set_z(float z)
{
   if (lgd3d_z_normal)
      z2d = z;
   else
      z2d = z1 - (z2 / z);

   w2d = 1.0 / z;
}

int lgd3d_is_zwrite_on(void)
{
    return zwrite;
}

int lgd3d_is_zcompare_on(void)
{
    return zcompare;
}

// An object's own z bias (the Z-Bias property, Renderer > Z-Bias: decals
// kept off the wall they lie on), on top of zbias while it is drawn
static double zbias_pushed = 0.0;

// The depth written, from zbias (and an object's own): a small bias -- the
// objects' few bits of a 16-bit z-buffer, a decal's -- draws the object as
// if a little nearer, by a fraction of its distance, not by a fixed step of
// depth: a step of depth is next to nothing near the camera and tens of feet
// far off (the depth's steps grow as the distance squared), so across a
// courtyard every object drew in front of the walls behind it (Reflections
// in Red: the trees behind the castle, through it). A big one (1.0: drawn in
// front of everything) as before.
static void update_z(void)
{
   const double base = z_far / (z_far - z_near);
   const double b = zbias + zbias_pushed;
   if (b >= 0.01 || b <= -0.01) {
      z1 = base - b;
      z2 = z_near * base;
   } else {
      // the objects' 4/65536 (rendobj.cpp g_obj_zbias): an eighth of a
      // percent nearer -- a hair at arm's length, a foot at 800 feet
      double f = b * 20.0;
      if (f > 0.05) f = 0.05;
      if (f < -0.05) f = -0.05;
      z1 = base;
      z2 = z_near * base / (1.0 - f);
   }
}

double lgd3d_set_zbias(double new_bias)
{
   double old_bias = zbias;
   zbias = new_bias;
   update_z();
   return old_bias;
}

void lgd3d_push_zbias_i(int nZBias)
{
   // (D3D's z bias, 0 to 16: in the objects' units, a 16-bit z-buffer's)
   zbias_pushed = nZBias * (1.0 / 65536.0);
   update_z();
}

void lgd3d_pop_zbias(void)
{
   zbias_pushed = 0.0;
   update_z();
}


void lgd3d_set_znearfar(double znear, double zfar)
{
   z_near = znear;
   z_far = zfar;
   inv_z_far = 1.0 / z_far;
   update_z();
}

static float x_offset = 0.0f;
static float y_offset = 0.0f;

#define setxy(p, __sx, __sy) \
do { \
   fix _sx = __sx + 0x8000;       \
   fix _sy = __sy + 0x8000;       \
   if (_sx > grd_gc.clip.f.right) \
      _sx = grd_gc.clip.f.right;  \
   if (_sx < grd_gc.clip.f.left)  \
      _sx = grd_gc.clip.f.left;   \
   if (_sy > grd_gc.clip.f.bot)   \
      _sy = grd_gc.clip.f.bot;    \
   if (_sy < grd_gc.clip.f.top)   \
      _sy = grd_gc.clip.f.top;    \
   (p)->sx = fix_float(_sx)+x_offset; \
   (p)->sy = fix_float(_sy)+y_offset; \
} while (0)

#define setz(_dest, z, w) \
do { \
   sLgd3dVertex *__dest = _dest; \
   if (zlinear) \
      __dest->sz = (float)z2d; \
   else if (lgd3d_z_normal) \
      __dest->sz = (float)(z * inv_z_far); \
   else { \
      __dest->sz = (float)(z1 - z2 * w); \
      if (__dest->sz > 1.0f) \
         __dest->sz = 1.0f;  \
      else if (__dest->sz < 0.0f) \
         __dest->sz = 0.0f;  }\
   __dest->rhw = (float)(w);  \
   rt_clear_world(__dest); \
} while (0)

#define setxyz(dest, src) \
do { \
   sLgd3dVertex *_dest = dest; \
   r3s_point *_src = src;         \
   fix _sx = _src->grp.sx + 0x8000; \
   fix _sy = _src->grp.sy + 0x8000; \
   if (_sx > grd_gc.clip.f.right) \
      _sx = grd_gc.clip.f.right;  \
   if (_sx < grd_gc.clip.f.left)  \
      _sx = grd_gc.clip.f.left;   \
   if (_sy > grd_gc.clip.f.bot)   \
      _sy = grd_gc.clip.f.bot;    \
   if (_sy < grd_gc.clip.f.top)   \
      _sy = grd_gc.clip.f.top;    \
   _dest->sx = fix_float(_sx)+x_offset; \
   _dest->sy = fix_float(_sy)+y_offset; \
   setz(_dest, _src->p.z, _src->grp.w); \
   rt_set_world(_dest, &_src->p); \
} while (0)

void lgd3d_set_offsets(int x, int y)
{
   x_offset = (float)x;
   y_offset = (float)y;
}

//
// Macros for internal use
//

#define make_scolor(pColor, c0, intensity) \
do { \
   ulong __c0 = (c0);                                          \
   float __i = (intensity);                                    \
   *(pColor) = ((ulong )((__c0 & 0xff) * __i)) +               \
             (((ulong )(((__c0 >> 8) & 0xff) * __i)) << 8) +   \
             (((ulong )(((__c0 >> 16) & 0xff) * __i)) << 16) + \
             (__c0 & 0xff000000);                              \
} while (0)

static BOOL lgd3d_blend = FALSE;
static BOOL lgd3d_trans = BMF_TRANS;
static int lgd3d_alpha = 255;
static BOOL lgd3d_iterated_alpha = FALSE;

void lgd3d_set_alpha(float alpha)
{
   lgd3d_alpha = (int)(alpha * 255.0f);

   if (lgd3d_alpha > 255)
      lgd3d_alpha = 255;
   if (lgd3d_alpha < 0)
      lgd3d_alpha = 0;
}

void lgd3d_set_iterated_alpha(BOOL enabled)
{
   lgd3d_iterated_alpha = enabled;
}

// (the state as it is: kept and put back round a pass of the OpenGL
// renderer's own -- the models drawn for the lights' shadows)
float lgd3d_get_alpha(void) { return lgd3d_alpha / 255.0f; }
BOOL lgd3d_is_iterated_alpha_on(void) { return lgd3d_iterated_alpha; }

static int get_vertex_alpha(const g2s_point *point)
{
   float alpha = (float)lgd3d_alpha;

   if (lgd3d_iterated_alpha)
      alpha *= point->a;
   if (alpha > 255.0)
      return 255;
   if (alpha < 0.0)
      return 0;
   return (int)alpha;
}

static BOOL use_palette = TRUE;

void lgd3d_disable_palette(void)
{
   use_palette = FALSE;
}

void lgd3d_enable_palette(void)
{
   use_palette = TRUE;
}

static uint32 get_color(void)
{
   uint32 color;
   if (use_palette) {
      int index = grd_gc.fcolor&0xff;

      switch (grd_gc.fill_type) {
      default:
         Warning(("lgd3d: unsupported fill type: %i\n", grd_gc.fill_type));
      case FILL_NORM:
         break;
      case FILL_CLUT:
         index = ((uchar *)grd_gc.fill_parm)[index];
         break;
      case FILL_SOLID:
         index = (int)grd_gc.fill_parm;
      }

      // This hack effectively simulates the lighting table 
      // hacks done in flight2
      if (lgd3d_clut != NULL)
         index = lgd3d_clut[index];

      index *= 3;
      color = PackColor(grd_pal[index], grd_pal[index+1],
                        grd_pal[index+2], lgd3d_alpha);
   } else {
      switch (grd_gc.fill_type) {
      default:
         Warning(("lgd3d: unsupported fill type: %i\n", grd_gc.fill_type));
      case FILL_NORM:
         color = grd_gc.fcolor;
         break;
      case FILL_SOLID:
         color = (uint32)grd_gc.fill_parm;
      }
      color = (color&0xffffff) + (lgd3d_alpha<<24);
   }
   return color;
}

static uint32 fog_specular = 0xff000000;

void lgd3d_set_fog_level(float fl)
{
   fog_specular = PackColor(0, 0, 0, (int)((1.0f - fl) * 255.0f));
}

static uint32 fog_color = 0x00cc0000;
static BOOL fog_enabled = FALSE;

void lgd3d_set_fog_color(int r, int g, int b)
{
   if (r > 255)
      r = 255;
   else if (r <0)
      r = 0;
   if (g > 255)
      g = 255;
   else if (g <0)
      g = 0;
   if (b > 255)
      b = 255;
   else if (b <0)
      b = 0;

   // Fog color is part of queued draw state in the active rendering backend.  Submit
   // primitives using the old color before changing it.
   Flush();
   fog_color = PackColor(r, g, b, 0);
   put_mono('a');
   RenderBackendSetFog(fog_enabled, fog_color);
   put_mono('.');
}

static void SetTransparent(int flags);

void lgd3d_set_zcompare(BOOL val)
{
   if (zcompare == val)
      return;

   put_mono('b');
   Flush();
   put_mono('.');
   zcompare = val;
   RenderBackendSetDepth(zcompare, zwrite);
}

void lgd3d_set_zwrite(BOOL val)
{
   if (zwrite == val)
      return;

   put_mono('c');
   Flush();
   zwrite=val;
   RenderBackendSetDepth(zcompare, zwrite);
   put_mono('.');
}

void lgd3d_zclear(void)
{
   RenderBackendClearDepth();
}

void lgd3d_blend_normal(void)
{
   Flush();
   RenderBackendSetBlend(lgd3d_blend || lgd3d_trans ? kRenderBackendBlendAlpha : kRenderBackendBlendOpaque);
}

void lgd3d_blend_multiply(int blend_mode)
{
   Flush();
   RenderBackendSetBlend(blend_mode == BLEND_SRC_DEST ? kRenderBackendBlendMultiply : kRenderBackendBlendAdd);
}

//
//
// Library internal functions
//
//

void lgd3d_render_init(lgd3ds_device_info *info)
{
   zbuffer = info->flags&LGD3DF_ZBUFFER;
   fog_tabledensity = 0.025f;
   zwrite = FALSE;
   zcompare = FALSE;
   RenderBackendSetDepth(zcompare, zwrite);

   // force init
   lgd3d_trans = BMF_TRANS;
   SetTransparent(0);
}

void lgd3d_set_fog_enable(BOOL enable)
{
   put_mono('e');
   Flush();
   fog_enabled = enable;
   RenderBackendSetFog(enable, fog_color);
   put_mono('.');
}


//
// Called once per frame from lgd3d_start_frame() to initialize render state.
//

int num_polys, tri_index, num_poly_verts, num_points;

void lgd3d_render_start_frame(void)
{
   num_points = num_polys = tri_index = num_poly_verts = 0;
   lgd3d_clip.left = fix_float(grd_gc.clip.f.left)+x_offset;
   lgd3d_clip.right = fix_float(grd_gc.clip.f.right)+x_offset;
   lgd3d_clip.top = fix_float(grd_gc.clip.f.top)+y_offset;
   lgd3d_clip.bot = fix_float(grd_gc.clip.f.bot)+y_offset;

   lgd3d_set_fog_enable(FALSE);
   lgd3d_set_fog_level(0.0);
}

void lgd3d_render_end_frame(void)
{
   Flush();
}

void lgd3d_set_fog_density(float density)
{
   fog_tabledensity = (float)(density * z_far);

   put_mono('f');
   Flush();
   put_mono('.');
}

int lgd3d_is_fog_on(void)
{
    return fog_enabled;
}

int lgd3d_use_linear_table_fog(int bUseIt)
{
    // TODO
    return 0;
}

void lgd3d_set_linear_fog_distance(float fDistance)
{
    // TODO
}

void lgd3d_set_texture_level(int n)
{
   g_ModernTextureLevel = (n != 0);
}

//
// Interface to texture manager
//


static void SetTransparent(int trans)
{
   // BMF_TRANS is a binary color key. FILL_BLEND textures instead carry
   // continuous alpha (cloud masks, water, overlays), so applying the
   // color-key alpha test to them discards valid values below 0.5. Do this
   // before the legacy state-cache early-out because fill type can change
   // while the bitmap flags remain identical.
   RenderBackendSetAlphaTest((trans & BMF_TRANS) != 0 &&
                           gr_get_fill_type() != FILL_BLEND);

   if (lgd3d_trans == (int )trans)
      return;

   lgd3d_trans = trans;
   // The fixed-function renderers could not combine color-keying with useful
   // bilinear filtering.  The modern backend converts the key to alpha and
   // performs the alpha test in its shader, so point-sampling cutout foliage
   // only creates severe crawling and hard silhouettes as the camera moves.
   RenderBackendSetSampler(0,
                         lgd3d_get_texture_wrapping(0),
                         TRUE);
   RenderBackendSetBlend((trans || lgd3d_blend) ? kRenderBackendBlendAlpha : kRenderBackendBlendOpaque);
}


static int next_id=TDRV_ID_INVALID;
static int modern_next_id1=TDRV_ID_INVALID;
static int modern_tex_id1=TDRV_ID_INVALID;

#define SetPoly() next_id = TDRV_ID_SOLID

void SetTextureId(int n)
{
   // The legacy manager exposes one callback bitmap globally.  Deferring a
   // callback until draw time loses the first bitmap when both multitexture
   // levels request a new upload before the draw.  Resolve it while the
   // manager's callback bitmap still identifies this texture and retain the
   // resulting concrete ID in the appropriate texture level.
   if (n == TDRV_ID_CALLBACK) {
      g_tmgr->set_texture_callback();
      return;
   }
   if (g_ModernTextureLevel != 0) {
      modern_next_id1 = n;
      return;
   }
   next_id = n;
}

// used when a texture is released to make sure state is reset

static int tex_id=TDRV_ID_INVALID;

void lgd3d_modern_reset_texture_state(void)
{
   next_id=tex_id=TDRV_ID_INVALID;
   modern_next_id1=modern_tex_id1=TDRV_ID_INVALID;
}

// the bound texture's tile_factor (its .mtl): its UVs scaled
extern float g_ModernUvScale[][2];
static float modern_uv_scale[2] = { 1.0f, 1.0f };

// A texture id drawn with no texture behind it (OpenGL samples nothing:
// black). Said once for each id in logs/thief.log; drawn white instead -- a
// lit surface without its picture, not a black hole.
static unsigned char modern_missing_said[LGD3D_MAX_TEXTURES];
static void *modern_texture_or_white(int n, int stage)
{
   if (g_ModernTextures[n])
      return g_ModernTextures[n];
   if (!modern_missing_said[n]) {
      modern_missing_said[n] = 1;
      fprintf(stderr, "GL: %s %d drawn with no texture (bitmap %s): drawn white\n",
              stage ? "lightmap" : "texture", n, g_ModernBitmaps[n] ? "still known" : "gone");
   }
   return g_ModernWhiteTexture;
}

// ---- NewDark material passes (resmatpass.h) --------------------------------
//
// A texture's .mtl may draw it as layers ("render_pass" blocks): The
// Tarnished Mirror's flowing water is its picture three times over, added on,
// each layer scrolling its own way, with a noise picture's glimmer over them.
// Drawn here after (or, render_material_only, instead of) the game's own draw
// of it, for the OpenGL renderer; the path tracer draws such water as water
// (g_RenderRTMaterialFlow).

typedef struct sModernPasses
{
   int count, only;
   sResMatPass p[RES_MAT_MAX_PASSES];
} sModernPasses;

static sModernPasses *modern_pass_of[LGD3D_MAX_TEXTURES];
static const void *modern_pass_checked[LGD3D_MAX_TEXTURES];
static const sModernPasses *modern_passes;   // the bound texture's, or NULL
// the texture being drawn has moving layers (flowing water): for the path tracer
int g_RenderRTMaterialFlow = 0;

static const sModernPasses *modern_passes_for(int n)
{
   const void *bm;
   sResMatPass tmp[RES_MAT_MAX_PASSES];
   int count, only = 0;
   if (n < 0 || n >= LGD3D_MAX_TEXTURES)
      return NULL;
   static int s_off = -1;
   if (s_off < 0)
      s_off = getenv("DARK_NO_MATERIAL_PASSES") != NULL;
   bm = g_ModernBitmaps[n];
   if (!bm || s_off)
      return NULL;
   if (modern_pass_checked[n] == bm)
      return modern_pass_of[n];
   modern_pass_checked[n] = bm;
   if (modern_pass_of[n]) {
      free(modern_pass_of[n]);
      modern_pass_of[n] = NULL;
   }
   count = ResImageMaterialPasses(bm, tmp, RES_MAT_MAX_PASSES, &only);
   // Only a moving material's passes are drawn (flowing water, a scrolling
   // glow): the rest are NewDark's specular templates for Nightdive's HD
   // models -- a reflection by the view's angle, a rim light -- not to be had
   // this way, and drawn as layers they washed the models out and broke the
   // draws apart (a street's 180 draws were 2,200).
   {
      int k, moving = 0;
      for (k = 0; k < count; ++k)
         moving |= tmp[k].scrollU != 0.0f || tmp[k].scrollV != 0.0f || tmp[k].spin != 0.0f;
      if (!moving)
         count = 0;
   }
   if (count > 0) {
      sModernPasses *m = (sModernPasses *)malloc(sizeof(sModernPasses));
      if (m) {
         m->count = count;
         m->only = only;
         memcpy(m->p, tmp, sizeof(sResMatPass) * count);
         modern_pass_of[n] = m;
         if (getenv("DARK_MATERIAL_PASS_LOG"))
            fprintf(stderr, "Material passes: texture %d: %d pass(es)%s, the first %s blend %d alpha %.2f\n", n, count,
                    only ? " alone" : "", tmp[0].texture[0] ? tmp[0].texture : "(itself)", tmp[0].blend, tmp[0].alpha);
      }
   }
   return modern_pass_of[n];
}

// a pass's own picture (materials/noise), loaded once
extern int DarkImageResourceRGBA(const char *path, unsigned char **rgba, int *w, int *h);
static void *modern_pass_texture(const char *path)
{
   static struct { char path[96]; void *tex; int tried; } s_cache[32];
   static int s_count = 0;
   int i;
   unsigned char *rgba = NULL;
   int w = 0, h = 0;
   for (i = 0; i < s_count; ++i)
      if (!strcmp(s_cache[i].path, path))
         return s_cache[i].tex;
   if (s_count >= 32)
      return NULL;
   i = s_count++;
   strncpy(s_cache[i].path, path, sizeof(s_cache[i].path) - 1);
   s_cache[i].tex = NULL;
   if (DarkImageResourceRGBA(path, &rgba, &w, &h) && rgba) {
#ifdef DARK_RT
      RenderRTTextureSource(NULL);
#endif
      s_cache[i].tex = RenderBackendCreateTexture(w, h, rgba, w * 4);
      free(rgba);
   } else
      fprintf(stderr, "GL: material pass picture %s not found\n", path);
   return s_cache[i].tex;
}

static double modern_seconds(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

// the bound texture is drawn by its passes alone
static int modern_passes_only(void)
{
#ifdef DARK_RT
   if (RenderRTActive())
      return 0;
#endif
   return modern_passes && modern_passes->only;
}

static void *modern_texture_or_white(int n, int stage);

static void modern_draw_passes(const sRenderBackendVertex *base, int count)
{
   const sModernPasses *m = modern_passes;
   sRenderBackendVertex *v;
   int k, i, blend0, alpha0;
   double t;
#ifdef DARK_RT
   if (RenderRTActive())
      return;
#endif
   if (!m || count < 3)
      return;
   v = (sRenderBackendVertex *)temp_malloc(count * sizeof(*v));
   if (!v)
      return;
   blend0 = RenderBackendGetBlend();
   alpha0 = RenderBackendGetAlphaTest();
   t = fmod(modern_seconds(), 3600.0);
   RenderBackendSetAlphaTest(0);
   RenderBackendSetSampler(0, TRUE, TRUE);
   for (k = 0; k < m->count; ++k) {
      const sResMatPass *p = &m->p[k];
      void *tex = NULL;
      float ou, ov, ang, cs, sn, alpha = p->alpha;
      int opaque;
      if (p->environment || p->incidence)
         continue;   // (a reflection's, a rim light's: not drawn)
      if (p->texture[0]) {
         tex = modern_pass_texture(p->texture);
         if (!tex)
            continue;
         RenderBackendBindTexture(0, tex);
      }
      opaque = p->blend == kResMatOpaque;
      if (opaque && !m->only)
         opaque = 0;   // (over the game's own draw: as a layer)
      RenderBackendSetBlend(opaque ? kRenderBackendBlendOpaque :
                            p->blend == kResMatMultiply ? kRenderBackendBlendMultiply :
                            p->blend == kResMatAlpha || p->blend == kResMatOpaque ? kRenderBackendBlendAlpha :
                            kRenderBackendBlendAdd);
      RenderBackendSetDepth(zcompare, opaque ? zwrite : FALSE);
      if (p->blend == kResMatBrighten)
         alpha *= 0.5f;   // (the picture under it made brighter: as a gentler glow added on)
      ou = (float)fmod(p->scrollU * t, 1.0);
      ov = (float)fmod(p->scrollV * t, 1.0);
      ang = (float)fmod(p->spin * t, 1.0) * 6.2831853f;
      cs = cosf(ang);
      sn = sinf(ang);
      for (i = 0; i < count; ++i) {
         float u = base[i].u0 * p->scaleU, w = base[i].v0 * p->scaleV;
         v[i] = base[i];
         if (p->spin != 0.0f) {
            const float du = u - 0.5f, dv = w - 0.5f;
            u = 0.5f + du * cs - dv * sn;
            w = 0.5f + du * sn + dv * cs;
         }
         v[i].u0 = u + ou;
         v[i].v0 = w + ov;
         if (p->unlit)
            v[i].r = v[i].g = v[i].b = 1.0f;
         v[i].r *= p->rgb[0];
         v[i].g *= p->rgb[1];
         v[i].b *= p->rgb[2];
         v[i].a = opaque ? 1.0f : v[i].a * alpha;
      }
      RenderBackendDraw(kRenderBackendTriangles, v, count, FALSE);
      if (tex)
         RenderBackendBindTexture(0, modern_texture_or_white(tex_id, 0));
   }
   RenderBackendSetDepth(zcompare, zwrite);
   RenderBackendSetBlend(blend0);
   RenderBackendSetAlphaTest(alpha0);
   RenderBackendSetSampler(0, lgd3d_get_texture_wrapping(0), TRUE);
   temp_free(v);
}

static void doPolySetup(int n)
{
   int trans = 0;
   Flush();
   modern_uv_scale[0] = modern_uv_scale[1] = 1.0f;
   modern_passes = n == TDRV_ID_SOLID ? NULL : modern_passes_for(n);
   if (n == TDRV_ID_SOLID) {
      RenderBackendBindTexture(0, g_ModernWhiteTexture);
   } else {
      AssertMsg1((n>=0)&&(n<LGD3D_MAX_TEXTURES), "Invalid texture id: %i", n);
      RenderBackendBindTexture(0, modern_texture_or_white(n, 0));
      if (g_ModernUvScale[n][0] > 0.0f && g_ModernUvScale[n][1] > 0.0f) {
         modern_uv_scale[0] = g_ModernUvScale[n][0];
         modern_uv_scale[1] = g_ModernUvScale[n][1];
      }
      if (g_ModernBitmaps[n] != NULL)
         trans = g_ModernBitmaps[n]->flags & (BMF_TRANS|BMF_TLUC);
   }
   SetTransparent(trans);
}

void UnsetTextureId(int n)
{
   extern void SynchD3D(void);

   if (n==tex_id) {
      doPolySetup(tex_id=TDRV_ID_SOLID);
      SynchD3D(); // flush it, cause the old handle's about to be released!
   }
   if (n==modern_tex_id1) {
      Flush();
      modern_tex_id1=TDRV_ID_SOLID;
      modern_next_id1=TDRV_ID_SOLID;
      RenderBackendBindTexture(1,g_ModernWhiteTexture);
   }
}

BOOL lgd3d_punt_d3d = FALSE;

static void prim_setup(void)
{
   if (lgd3d_punt_d3d)
      return;

   if (next_id == TDRV_ID_CALLBACK) {
      Flush();
      g_tmgr->set_texture_callback();
   }

   if (tex_id != next_id)
      doPolySetup(tex_id = next_id);
}

static void modern_setup_second_texture(void)
{
   int n;
   if (modern_tex_id1 == modern_next_id1)
      return;
   Flush();
   n = modern_tex_id1 = modern_next_id1;
   if (n == TDRV_ID_SOLID)
      RenderBackendBindTexture(1, g_ModernWhiteTexture);
   else {
      AssertMsg1((n>=0)&&(n<LGD3D_MAX_TEXTURES), "Invalid lightmap id: %i", n);
      RenderBackendBindTexture(1, modern_texture_or_white(n, 1));
   }
   RenderBackendSetSampler(1, lgd3d_get_texture_wrapping(1), TRUE);
}

static void ModernConvertVertex(sRenderBackendVertex *d, const sLgd3dVertex *s)
{
   d->x=s->sx; d->y=s->sy; d->z=s->sz; d->rhw=s->rhw;
   d->r=((s->color>>16)&255)/255.0f;
   d->g=((s->color>>8)&255)/255.0f;
   d->b=(s->color&255)/255.0f;
   d->a=((s->color>>24)&255)/255.0f;
   d->fog=((s->specular>>24)&255)/255.0f;
   d->u0=s->tu*modern_uv_scale[0]; d->v0=s->tv*modern_uv_scale[1]; d->u1=d->v1=0.0f;
#ifdef DARK_RT
   // (the OpenGL renderer's real-time lights: where the point is)
   if (s->wvalid && g_RenderGLWorldPositions) {
      d->wx=s->wx; d->wy=s->wy; d->wz=s->wz; d->wvalid=1.0f;
   } else
#endif
   d->wx=d->wy=d->wz=d->wvalid=0.0f;
}

#ifdef DARK_RT
// While the main view is drawn the ray tracer takes its triangles with world
// positions. Triangles built while capture was suppressed (world surfaces,
// which come from the world representation), lines, points and 2D effects
// have no place in it and are dropped. Returns TRUE if the draw was consumed.
static BOOL ModernCapture(int primitive, int count, const sRenderBackendVertex *dst,
                          const sLgd3dVertex *src, const ushort *indices, BOOL fan)
{
   int i, t, kept = 0, pass;
   float *xyz;
   sRenderBackendVertex *out;
   if (!RenderRTCaptureDraws())
      return FALSE;
   ++g_RenderRTCaptureCalls;
   if (primitive != kRenderBackendTriangles || count < 3)
      return TRUE;
   xyz = (float *)temp_malloc(count * 3 * sizeof(float));
   out = (sRenderBackendVertex *)temp_malloc(count * sizeof(*out));
   // pass 0: faces as the game draws them; pass 1: back faces, shadow-only
   for (pass = 0; pass < 2; ++pass) {
   kept = 0;
   for (t = 0; t + 2 < count; t += 3) {
      const sLgd3dVertex *v[3];
      for (i = 0; i < 3; ++i) {
         int n = t + i, k;
         if (indices)
            k = indices[n];
         else if (fan)
            k = (n % 3 == 0) ? 0 : (n / 3) + (n % 3);
         else
            k = n;
         v[i] = &src[k];
      }
      if (!v[0]->wvalid || !v[1]->wvalid || !v[2]->wvalid) {
         if (pass == 0)
            ++g_RenderRTCaptureDropped;
         continue;
      }
      if ((v[0]->wback != 0) != (pass == 1))
         continue;
      for (i = 0; i < 3; ++i) {
         xyz[kept*3] = v[i]->wx; xyz[kept*3+1] = v[i]->wy; xyz[kept*3+2] = v[i]->wz;
         out[kept] = dst[t + i];
         if (v[i]->rtcolor) {
            out[kept].r = ((v[i]->rtcolor >> 16) & 255) / 255.0f;
            out[kept].g = ((v[i]->rtcolor >> 8) & 255) / 255.0f;
            out[kept].b = (v[i]->rtcolor & 255) / 255.0f;
         }
         ++kept;
      }
   }
   if (kept) {
      int p;
      g_RenderRTShadowOnly = pass;
      // (moving layers of the picture itself: flowing water, as water)
      g_RenderRTMaterialFlow = 0;
      if (modern_passes)
         for (p = 0; p < modern_passes->count; ++p)
            if (!modern_passes->p[p].texture[0] && !modern_passes->p[p].environment &&
                (modern_passes->p[p].scrollU != 0.0f || modern_passes->p[p].scrollV != 0.0f ||
                 modern_passes->p[p].spin != 0.0f))
               g_RenderRTMaterialFlow = 1;
      RenderRTDrawWorld(primitive, out, xyz, kept);
      g_RenderRTMaterialFlow = 0;
      g_RenderRTShadowOnly = 0;
   }
   }
   temp_free(out);
   temp_free(xyz);
   return TRUE;
}
#else
#define ModernCapture(p, c, d, s, i, f) FALSE
#endif

static void ModernSubmitList(int primitive, int n, const sLgd3dVertex *src)
{
   int i;
   sRenderBackendVertex *dst=(sRenderBackendVertex *)temp_malloc(n*sizeof(*dst));
   for(i=0;i<n;++i) ModernConvertVertex(&dst[i],&src[i]);
   if (!ModernCapture(primitive,n,dst,src,NULL,FALSE)) {
      if (!(primitive == kRenderBackendTriangles && modern_passes_only()))
         RenderBackendDraw(primitive,dst,n,FALSE);
      if (primitive == kRenderBackendTriangles)
         modern_draw_passes(dst,n);
   }
   temp_free(dst);
}

static void ModernSubmitFan(int n, const sLgd3dVertex *src)
{
   int i,j=0,count=(n-2)*3;
   sRenderBackendVertex *dst;
   if(n<3)return;
   dst=(sRenderBackendVertex *)temp_malloc(count*sizeof(*dst));
   for(i=2;i<n;++i) {
      ModernConvertVertex(&dst[j++],&src[0]);
      ModernConvertVertex(&dst[j++],&src[i-1]);
      ModernConvertVertex(&dst[j++],&src[i]);
   }
   if (!ModernCapture(kRenderBackendTriangles,count,dst,src,NULL,TRUE)) {
      if (!modern_passes_only())
         RenderBackendDraw(kRenderBackendTriangles,dst,count,FALSE);
      modern_draw_passes(dst,count);
   }
   temp_free(dst);
}

static void ModernSubmitIndexed(int count,const ushort *indices,const sLgd3dVertex *src)
{
   int i;
   // (a big batch -- OpenGL's, poly_batch_cap -- is more than the scratch
   // allocator holds: from the heap)
   static sRenderBackendVertex *s_big = NULL;
   static int s_bigCount = 0;
   sRenderBackendVertex *dst;
   if (count > 150) {
      if (count > s_bigCount) {
         free(s_big);
         s_big = (sRenderBackendVertex *)malloc(count * sizeof(*s_big));
         s_bigCount = s_big ? count : 0;
      }
      dst = s_big;
   } else
      dst = (sRenderBackendVertex *)temp_malloc(count*sizeof(*dst));
   if (!dst)
      return;
   for(i=0;i<count;++i)ModernConvertVertex(&dst[i],&src[indices[i]]);
   if (!ModernCapture(kRenderBackendTriangles,count,dst,src,indices,FALSE)) {
      if (!modern_passes_only())
         RenderBackendDraw(kRenderBackendTriangles,dst,count,FALSE);
      modern_draw_passes(dst,count);
   }
   if (dst != s_big)
      temp_free(dst);
}

static void do_points(int n, sLgd3dVertex *vlist)
{
   if (lgd3d_punt_d3d) return;
   prim_setup(); ModernSubmitList(kRenderBackendPoints,n,vlist);
}

//
// guts of all polygon drawing routines
//

static void do_trifan(int n, sLgd3dVertex *vlist)
{
   AssertMsg(next_id>TDRV_ID_INVALID, "Current Texture is invalid!");
   if (lgd3d_punt_d3d) return;
   prim_setup(); ModernSubmitFan(n,vlist);
}

// Polygons gathered into one draw until 50 vertices (the path tracer's
// capture: its batches as they were), or 600 (OpenGL: a starry sky's 1500
// stars, each its own little polygon, went in draws of a dozen)
#define MAX_POLY_VERTS 600
static int poly_batch_cap(void)
{
#ifdef DARK_RT
   if (RenderRTActive())
      return 50;
#endif
   return MAX_POLY_VERTS;
}
sLgd3dVertex poly_vertex_buffer[MAX_POLY_VERTS];
ushort tri_index_buffer[3*MAX_POLY_VERTS];

static void flush_polys(void)
{
   if (!num_polys)
      return;

   if (!lgd3d_punt_d3d) {
      if(num_polys==1)ModernSubmitFan(num_poly_verts,poly_vertex_buffer);
      else ModernSubmitIndexed(tri_index,tri_index_buffer,poly_vertex_buffer);
   }

   num_polys = tri_index = num_poly_verts = 0;
}

#define MAX_POINTS 50
sLgd3dVertex point_buffer[MAX_POINTS];

static void flush_points(void)
{
   if (!num_points)
      return;

   if (!lgd3d_punt_d3d) {
      ModernSubmitList(kRenderBackendPoints,num_points,point_buffer);
   }
   num_points = 0;
}

static void flush_primitives(void)
{
   flush_points();
   flush_polys();
   primitives_pending = FALSE;
}

void lgd3d_render_flush(void)
{
   Flush();
}


static sLgd3dVertex *PolyMalloc(int n)
{
   sLgd3dVertex *retval;
   int i;

   if (lgd3d_punt_buffer) {
      retval = (sLgd3dVertex *)temp_malloc(n*sizeof(sLgd3dVertex));
#ifdef DARK_RT
      for (i = 0; i < n; ++i) retval[i].wvalid = 0, retval[i].rtcolor = 0, retval[i].wback = 0;
#endif
      return retval;
   }

   prim_setup();

   if (num_poly_verts + n > poly_batch_cap())
      flush_polys();

   AssertMsg(num_poly_verts + n <= MAX_POLY_VERTS, "PolyMalloc(): poly too large!");

   retval = &poly_vertex_buffer[num_poly_verts];

   // Do the fan index thing...
   tri_index_buffer[tri_index] = num_poly_verts;
   tri_index_buffer[tri_index+1] = num_poly_verts+1;
   tri_index_buffer[tri_index+2] = num_poly_verts+2;
   tri_index+=3;
   for (i=3; i<n; i++)
   {
      tri_index_buffer[tri_index] = num_poly_verts;
      tri_index_buffer[tri_index+1] = num_poly_verts+i-1;
      tri_index_buffer[tri_index+2] = num_poly_verts+i;
      tri_index+=3;
   }

   num_polys++;
   num_poly_verts += n;
   primitives_pending = TRUE;
#ifdef DARK_RT
   for (i = 0; i < n; ++i) retval[i].wvalid = 0, retval[i].rtcolor = 0, retval[i].wback = 0;
#endif

   return retval;
}

static void PolyFree(int n, sLgd3dVertex *vlist)
{
   if (!lgd3d_punt_buffer)
      return;

   do_trifan(n, vlist);
   temp_free(vlist);
}

static sLgd3dVertex *PointMalloc(int n)
{
   sLgd3dVertex *retval;

   if (lgd3d_punt_buffer)
      return (sLgd3dVertex *)temp_malloc(n*sizeof(sLgd3dVertex));   // points are never captured

   prim_setup();
   if (num_points + n > MAX_POINTS)
      flush_points();

   AssertMsg(num_points + n <= MAX_POINTS, "PointMalloc(): too many points!");

   retval = &point_buffer[num_points];

   num_points += n;
   primitives_pending = TRUE;

   return retval;
}

static void PointFree(int n, sLgd3dVertex *vlist)
{
   if (!lgd3d_punt_buffer)
      return;

   do_points(n, vlist);
   temp_free(vlist);
}

static BOOL linear = FALSE;
void lgd3d_set_linear(BOOL lin)
{
   linear = lin;
}

static BOOL zlinear = FALSE;   // (declared before, lgd3d_world_depth)
void lgd3d_set_zlinear(BOOL lin)
{
   zlinear = lin;
}

int lgd3d_is_alpha_blending_on(void) { return lgd3d_blend; }

void lgd3d_set_blend(BOOL blend_enable)
{
   put_mono('k');
   if (lgd3d_blend != blend_enable) {
      lgd3d_blend = blend_enable;
      Flush();
      RenderBackendSetBlend((blend_enable||lgd3d_trans) ? kRenderBackendBlendAlpha : kRenderBackendBlendOpaque);
   }
   put_mono('.');
}

void lgd3d_draw_line(r3s_point *p0, r3s_point *p1)
{
   fix x10, y10;
   sLgd3dVertex *vlist;
   int i, save_id;
   uint32 c=get_color();
   fix temp, left, right, top, bot;
   float x0, x1, y0, y1;

   left = grd_gc.clip.f.left;
   right = grd_gc.clip.f.right;
   top = grd_gc.clip.f.top;
   bot = grd_gc.clip.f.bot;

   if (bot - top < FIX_UNIT)
      return;

   if (right - left < FIX_UNIT)
      return;

   save_id = next_id;

   SetPoly();

   vlist = PolyMalloc(4);

   for (i=0; i<4; i++) {
      vlist[i].color = c;
      vlist[i].specular = fog_specular;
      setz(&vlist[i], p0->p.z, p0->grp.w);
      vlist[i].tu = vlist[i].tv = 0.0;
   }

   x10 = p1->grp.sx - p0->grp.sx;
   y10 = p1->grp.sy - p0->grp.sy;
   if (x10 < 0) x10 = -x10;
   if (y10 < 0) y10 = -y10;

   if (y10 > x10) {
      left += 0x8000;
      right -= 0x8000;

      if (p0->grp.sy > p1->grp.sy) {
         r3s_point *tmp = p0;
         p0 = p1;
         p1 = tmp;
      }
   } else {
      top += 0x8000;
      bot -= 0x8000;
      if (p0->grp.sx > p1->grp.sx) {
         r3s_point *tmp = p0;
         p0 = p1;
         p1 = tmp;
      }
   }

   temp = p0->grp.sx + 0x8000;
   if (temp < left)
      temp = left;
   if (temp > right)
      temp = right;
   x0 = fix_float(temp)+x_offset;

   temp = p1->grp.sx + 0x8000;
   if (temp < left)
      temp = left;
   if (temp > right)
      temp = right;
   x1 = fix_float(temp)+x_offset;

   temp = p0->grp.sy + 0x8000;
   if (temp < top)
      temp = top;
   if (temp > bot)
      temp = bot;
   y0 = fix_float(temp)+y_offset;

   temp = p1->grp.sy + 0x8000;
   if (temp < top)
      temp = top;
   if (temp > bot)
      temp = bot;
   y1 = fix_float(temp)+y_offset;

   if (y10 > x10) {
      vlist[0].sx = x0 - 0.5f;
      vlist[1].sx = x0 + 0.5f;
      vlist[2].sx = x1 + 0.5f;
      vlist[3].sx = x1 - 0.5f;
      vlist[0].sy = y0;
      vlist[1].sy = y0;
      vlist[2].sy = y1;
      vlist[3].sy = y1;
   } else {
      vlist[0].sy = y0 + 0.5f;
      vlist[1].sy = y0 - 0.5f;
      vlist[2].sy = y1 - 0.5f;
      vlist[3].sy = y1 + 0.5f;
      vlist[0].sx = x0;
      vlist[1].sx = x0;
      vlist[2].sx = x1;
      vlist[3].sx = x1;
   }

   PolyFree(4, vlist);
   next_id = save_id;
}

static grs_bitmap *hack_light_bm = NULL;
static ushort hack_light_alpha_pal[16] =
{
   0x0fff, 0x1fff, 0x2fff, 0x3fff, 0x4fff, 0x5fff, 0x6fff, 0x7fff,
   0x8fff, 0x9fff, 0xafff, 0xbfff, 0xcfff, 0xdfff, 0xefff, 0xffff,
};

void lgd3d_render_shutdown(void)
{
   if (hack_light_bm != NULL) {
      lgd3d_unload_texture(hack_light_bm);
      gr_free(hack_light_bm);
      hack_light_bm = NULL;
   }
}


static void init_hack_light_bm(void)
{
   uchar *bits;
   int i,j;

   hack_light_bm = gr_alloc_bitmap(BMT_FLAT8, BMF_TLUC, 32, 32);
   bits = hack_light_bm->bits;
   for (i=0; i<32; i++) {
      for (j=0; j<32; j++) {
         float alpha = 8.0f * 16.0f / ((i-15.5f)*(i-15.5f) + (j-15.5f)*(j-15.5f));
         uchar val;
         if (alpha > 15.0f)
            val = 15;
         else {
            val = (uchar)alpha;
         }
         bits[j] = val;
      }
      bits += 32;
   }
}


static void do_quad_light(r3s_point *p, float r, grs_bitmap *bm)
{
   float x = fix_float(p->grp.sx)+x_offset;
   float y = fix_float(p->grp.sy)+y_offset;
   float x_right, x_left, y_top, y_bot;
   float u_right, u_left, v_top, v_bot;
   sLgd3dVertex *vl;
   uint32 c;

#ifdef DARK_RT
   // A camera-facing sprite (a light's glow, a particle) for the ray tracer:
   // the whole quad, uncropped by the screen, placed in the world from the
   // centre point and the sprite's size on screen.
   if (g_RenderRTCaptureVertices && r3d_rt_project_space) {
      static const float qx[4] = {-1, 1, 1, -1}, qy[4] = {-1, -1, 1, 1};
      int i;
      const float k = 65536.0f * (float)p->p.z;
      if (p->p.z <= 0.0f)
         return;
      c = get_color()|0xff000000;
      gr_set_fill_type(FILL_BLEND);
      lgd3d_set_alpha_pal(hack_light_alpha_pal);
      lgd3d_set_texture(bm);
      vl = PolyMalloc(4);
      for (i = 0; i < 4; ++i) {
         mxs_vector c3;
         vl[i].tu = qx[i] < 0 ? 0.0f : 1.0f;
         vl[i].tv = qy[i] < 0 ? 0.0f : 1.0f;
         vl[i].sx = x + qx[i] * r;
         vl[i].sy = y + qy[i] * r;
         vl[i].color = c;
         vl[i].specular = fog_specular;
         setz(&vl[i], p->p.z, p->grp.w);
         c3.x = p->p.x + qx[i] * r * k;
         c3.y = p->p.y + qy[i] * r * k;
         c3.z = p->p.z;
         rt_set_world(&vl[i], &c3);
      }
      g_RenderRTEmissiveSprite = 1;
      PolyFree(4, vl);
      flush_polys();
      g_RenderRTEmissiveSprite = 0;
      gr_set_fill_type(FILL_NORM);
      return;
   }
#endif

   if ((x+r < lgd3d_clip.left) || (x-r > lgd3d_clip.right) ||
       (y+r < lgd3d_clip.top) || (y-r > lgd3d_clip.bot))
      return;

   c = get_color()|0xff000000;

   gr_set_fill_type(FILL_BLEND);
   lgd3d_set_alpha_pal(hack_light_alpha_pal);
   lgd3d_set_texture(bm);

   vl = PolyMalloc(4);
   x_right = x+r; x_left = x-r;
   u_left = 0; u_right = 1.0f;
   if (x_left < lgd3d_clip.left) {
      u_left = (lgd3d_clip.left - x_left) / (2*r);
      x_left = lgd3d_clip.left;
   }
   if (x_right > lgd3d_clip.right) {
      u_right = u_left + (u_right - u_left)*(lgd3d_clip.right - x_left) / (x_right - x_left);
      x_right = lgd3d_clip.right;
   }
   y_bot = y+r; y_top = y-r;
   v_top = 0; v_bot = 1.0f;
   if (y_top < lgd3d_clip.top) {
      v_top = (lgd3d_clip.top - y_top) / (2*r);
      y_top = lgd3d_clip.top;
   }
   if (y_bot > lgd3d_clip.bot) {
      v_bot = v_top + (1.0f - v_top)*(lgd3d_clip.bot - y_top) / (y_bot - y_top);
      y_bot = lgd3d_clip.bot;
   }

   vl[0].tu = u_left;
   vl[0].tv = v_top;
   vl[0].sx = x_left;
   vl[0].sy = y_top;
   vl[0].color = c;
   vl[0].specular = fog_specular;
   setz(&vl[0], p->p.z, p->grp.w);
   vl[1].tu = u_right;
   vl[1].tv = v_top;
   vl[1].sx = x_right;
   vl[1].sy = y_top;
   vl[1].color = c;
   vl[1].specular = fog_specular;
   setz(&vl[1], p->p.z, p->grp.w);
   vl[2].tu = u_right;
   vl[2].tv = v_bot;
   vl[2].sx = x_right;
   vl[2].sy = y_bot;
   vl[2].color = c;
   vl[2].specular = fog_specular;
   setz(&vl[2], p->p.z, p->grp.w);
   vl[3].tu = u_left;
   vl[3].tv = v_bot;
   vl[3].sx = x_left;
   vl[3].sy = y_bot;
   vl[3].color = c;
   vl[3].specular = fog_specular;
   setz(&vl[3], p->p.z, p->grp.w);

   PolyFree(4, vl);

   gr_set_fill_type(FILL_NORM);
}

int lgd3d_draw_point(r3s_point *p)
{
   fix sx = p->grp.sx + 0x8000;
   fix sy = p->grp.sy + 0x8000;
   sLgd3dVertex *vp;
   uint32 c=get_color()|0xff000000;
   int save_id;

   if ((sx > grd_gc.clip.f.right) || (sx < grd_gc.clip.f.left) ||
       (sy > grd_gc.clip.f.bot) || (sy < grd_gc.clip.f.top))
      return CLIP_ALL;

   save_id = next_id;
   SetPoly();

   vp = PointMalloc(1);
   vp->sx = fix_float(sx) + x_offset;
   vp->sy = fix_float(sy) + y_offset;
   vp->color = c;
   vp->specular = fog_specular;
   setz(vp, p->p.z, p->grp.w);

   PointFree(1, vp);

   next_id = save_id;
   return CLIP_NONE;
}

int lgd3d_draw_point_alpha(r3s_point *p, float alpha)
{
   fix sx = p->grp.sx + 0x8000;
   fix sy = p->grp.sy + 0x8000;
   sLgd3dVertex *vp;
   uint32 c=get_color()&0xffffff;
   int save_id;

   if ((sx > grd_gc.clip.f.right) || (sx < grd_gc.clip.f.left) ||
       (sy > grd_gc.clip.f.bot) || (sy < grd_gc.clip.f.top))
      return CLIP_ALL;

   c += ((int) (255 * alpha)) << 24;

   save_id = next_id;
   SetPoly();

   vp = PointMalloc(1);
   vp->sx = fix_float(sx) + x_offset;
   vp->sy = fix_float(sy) + y_offset;
   vp->color = c;
   vp->specular = fog_specular;
   setz(vp, p->p.z, p->grp.w);

   PointFree(1, vp);

   next_id = save_id;
   return CLIP_NONE;
}


void lgd3d_hack_light(r3s_point *p, float r)
{
   if (r <= 1.0) {
      lgd3d_draw_point(p);
   } else {
      if (hack_light_bm == NULL)
         init_hack_light_bm();

      do_quad_light(p,r, hack_light_bm);
   }
}

#ifdef DARK_RT
// A particle with a picture (an animated torch flame in the HD mod, a
// spark): the game draws it as a 2D square on the screen, which has no place
// in the world, so the ray tracer never had it -- the torches burnt without
// a flame. Placed as do_quad_light places a light's glow.
int lgd3d_rt_billboard(r3s_point *p, float h, float v)
{
   static const float qx[4] = {-1, 1, 1, -1}, qy[4] = {-1, -1, 1, 1};
   sLgd3dVertex *vl;
   float x, y, k;
   uint32 c;
   int i;
   if (!(g_RenderRTCaptureVertices && r3d_rt_project_space))
      return 0;
   if (p->p.z <= 0.0f)
      return 1;
   k = 65536.0f * (float)p->p.z;
   x = fix_float(p->grp.sx) + x_offset;
   y = fix_float(p->grp.sy) + y_offset;
   c = ((uint32)lgd3d_alpha << 24) + 0xffffff;
   vl = PolyMalloc(4);
   for (i = 0; i < 4; ++i) {
      mxs_vector c3;
      vl[i].tu = qx[i] < 0 ? 0.0f : 1.0f;
      vl[i].tv = qy[i] < 0 ? 0.0f : 1.0f;
      vl[i].sx = x + qx[i] * h;
      vl[i].sy = y + qy[i] * v;
      vl[i].color = c;
      vl[i].specular = fog_specular;
      setz(&vl[i], p->p.z, p->grp.w);
      c3.x = p->p.x + qx[i] * h * k;
      c3.y = p->p.y + qy[i] * v * k;
      c3.z = p->p.z;
      rt_set_world(&vl[i], &c3);
   }
   g_RenderRTEmissiveSprite = 1;
   PolyFree(4, vl);
   flush_polys();
   g_RenderRTEmissiveSprite = 0;
   return 1;
}
#endif

void lgd3d_hack_light_extra(r3s_point *p, float r, grs_bitmap *bm)
{
   if (r <= 1.0) {
      float alpha = r*r;
      // scale by the overall alpha for this guy: what a hack:
   alpha *= bm->bits[bm->row*(bm->h>>1) + (bm->w>>1)] / 15.0f;
      lgd3d_draw_point(p);
   } else
      do_quad_light(p,r,bm);
}

//
// r3d-like api
//

static int lgd3d_poly(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c = get_color();

   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      vlist[j].color = c;
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   return CLIP_NONE;
}

static int lgd3d_spoly(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c0 = get_color();

//   if (grd_gc.fill_type == FILL_CLUT)
//      Warning(("lgd3d_spoly in FILL_CLUT mode!\n"));

   vlist = PolyMalloc(n );
   for (j=0; j<n; j++) {
      float i;

      i = ppl[j]->grp.i;
      if (i>1.0) i = 1.0;
      make_scolor(&vlist[j].color, c0, i);
#ifdef DARK_RT
      vlist[j].rtcolor = c0 | 0xff000000;
#endif
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   return CLIP_NONE;
}

static int lgd3d_rgb_poly(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c0 = get_color();
   int rc,gc,bc;
   rc = (c0 >> 16) & 255;
   gc = (c0 >>  8) & 255;
   bc = (c0 >>  0) & 255;

   start("l");
   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      int r,g,b;
      g2s_point *g2p = (g2s_point *) &ppl[j]->grp;
      r = (int)(rc*g2p->i); if (r>255) r = 255;
      g = (int)(gc*g2p->h); if (g>255) g = 255;
      b = (int)(bc*g2p->d); if (b>255) b = 255;
      vlist[j].color = PackColor(r, g, b, get_vertex_alpha(g2p));
#ifdef DARK_RT
      vlist[j].rtcolor = c0 | 0xff000000;
#endif
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   end();
   return CLIP_NONE;
}

int lgd3d_lit_trifan(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;

   start("l");
   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      float u,v,i;
      u = ppl[j]->grp.u;
      v = ppl[j]->grp.v;
      i = ppl[j]->grp.i;
      if (i>1.0) i = 1.0;
      vlist[j].tu = u; 
      vlist[j].tv = v;
      make_scolor(&vlist[j].color, c0, i);
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   end();
   return CLIP_NONE;
}

static int lgd3d_rgblit_trifan(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;

   start("l");
   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      float u,v;
      int r,g,b;
      g2s_point *g2p = (g2s_point *) &ppl[j]->grp;
      u = ppl[j]->grp.u;
      v = ppl[j]->grp.v;
      vlist[j].tu = u; 
      vlist[j].tv = v;
      r = (int)(255*g2p->i); if (r>255) r = 255; else if (r<0) r = 0;
      g = (int)(255*g2p->h); if (g>255) g = 255; else if (g<0) g = 0;
      b = (int)(255*g2p->d); if (b>255) b = 255; else if (b<0) b = 0;
      vlist[j].color = PackColor(r, g, b, get_vertex_alpha(g2p));
      vlist[j].specular = fog_specular;
      setxyz(&vlist[j], ppl[j]);
   }

   PolyFree(n, vlist);

   end();
   return CLIP_NONE;
}

int lgd3d_trifan(int n, r3s_point **ppl)
{
   sLgd3dVertex *vlist;
   uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;
   int i;

   start("f");
   vlist = PolyMalloc(n);

   for (i=0; i<n; i++) {
      float u,v;
      u = ppl[i]->grp.u;
      v = ppl[i]->grp.v;

      vlist[i].tu = u; 
      vlist[i].tv = v;
      setxyz(&vlist[i], ppl[i]);
      vlist[i].color = c0;
      vlist[i].specular = fog_specular;
   }

   PolyFree(n, vlist);

   end();
   return CLIP_NONE;
}

//
// actual r3d interface: setup functions + global function ptr
//

int (*lgd3d_draw_poly_func)(int n, r3s_phandle *pl);

#ifdef DARK_RT
// The path tracer's sky (rtgl1.cpp sky_capture): a point of the polygon being
// drawn, unclipped, made into the backend's vertex as the current draw
// function makes its points (colour, alpha, texture scale). FALSE: a draw
// function it does not know (the polygon is then taken as clipped).
int lgd3d_rt_sky_vertex(void *point, sRenderBackendVertex *out)
{
   r3s_point *p = (r3s_point *)point;
   g2s_point *g2p = (g2s_point *)&p->grp;
   sLgd3dVertex v;
   memset(&v, 0, sizeof(v));
   v.tu = p->grp.u;
   v.tv = p->grp.v;
   v.specular = fog_specular;
   if (lgd3d_draw_poly_func == lgd3d_rgblit_trifan) {
      int r, g, b;
      r = (int)(255*g2p->i); if (r>255) r = 255; else if (r<0) r = 0;
      g = (int)(255*g2p->h); if (g>255) g = 255; else if (g<0) g = 0;
      b = (int)(255*g2p->d); if (b>255) b = 255; else if (b<0) b = 0;
      v.color = PackColor(r, g, b, get_vertex_alpha(g2p));
   } else if (lgd3d_draw_poly_func == lgd3d_rgb_poly) {
      uint32 c0 = get_color();
      int r, g, b;
      r = (int)(((c0 >> 16) & 255)*g2p->i); if (r>255) r = 255; else if (r<0) r = 0;
      g = (int)(((c0 >>  8) & 255)*g2p->h); if (g>255) g = 255; else if (g<0) g = 0;
      b = (int)(((c0 >>  0) & 255)*g2p->d); if (b>255) b = 255; else if (b<0) b = 0;
      v.color = PackColor(r, g, b, get_vertex_alpha(g2p));
   } else if (lgd3d_draw_poly_func == lgd3d_lit_trifan) {
      float i = p->grp.i;
      if (i > 1.0) i = 1.0;
      make_scolor(&v.color, (lgd3d_alpha << 24) + 0xffffff, i);
   } else if (lgd3d_draw_poly_func == lgd3d_trifan) {
      v.color = (lgd3d_alpha << 24) + 0xffffff;
   } else
      return FALSE;
   ModernConvertVertex(out, &v);
   return TRUE;
}
#endif

void lgd3d_lit_tmap_setup(grs_bitmap *bm)
{
   g_tmgr->set_texture(bm);
   lgd3d_draw_poly_func = lgd3d_lit_trifan;
}

void lgd3d_tmap_setup(grs_bitmap *bm)
{
   g_tmgr->set_texture(bm);
   lgd3d_draw_poly_func = lgd3d_trifan;
}

void lgd3d_rgblit_tmap_setup(grs_bitmap *bm)
{
   g_tmgr->set_texture(bm);
   lgd3d_draw_poly_func = lgd3d_rgblit_trifan;
}

void lgd3d_poly_setup(grs_bitmap *bm)
{
   SetPoly();
   lgd3d_draw_poly_func = lgd3d_poly;
}

void lgd3d_spoly_setup(grs_bitmap *bm)
{
   SetPoly();
   lgd3d_draw_poly_func = lgd3d_spoly;
}

void lgd3d_rgb_poly_setup(grs_bitmap *bm)
{
   SetPoly();
   lgd3d_draw_poly_func = lgd3d_rgb_poly;
}


//
// g2 - like interface: take g2s_point handle lists
//

int lgd3d_g2utrifan(int n, g2s_point **ppl)
{
   sLgd3dVertex *vlist;
   uint32 c0 = (lgd3d_alpha << 24) + 0xffffff;
   int i;

   vlist = PolyMalloc(n);
   for (i=0; i<n; i++) {
      float j = ppl[i]->i;
      setxy(&vlist[i], ppl[i]->sx, ppl[i]->sy);
      vlist[i].sz = (float)z2d;
      vlist[i].rhw = (float)w2d;
      make_scolor(&vlist[i].color, c0, j);
      vlist[i].specular = fog_specular;
      vlist[i].tu = ppl[i]->u;
      vlist[i].tv = ppl[i]->v;
   }

   PolyFree(n, vlist);

   return CLIP_NONE;
}


int lgd3d_g2upoly(int n, g2s_point **ppl)
{
   sLgd3dVertex *vlist;
   int j;
   uint32 c=get_color();

   vlist = PolyMalloc(n);
   for (j=0; j<n; j++) {
      vlist[j].color = c;
      vlist[j].specular = fog_specular;
      setxy(&vlist[j], ppl[j]->sx, ppl[j]->sy);
      vlist[j].sz = (float)z2d;
      vlist[j].rhw = (float)w2d;
//      vlist[j].tu = vlist[j].tv = 0.0;
   }

   PolyFree(n, vlist);

   return CLIP_NONE;
}


int lgd3d_g2poly(int n, g2s_point **ppl)
{
   int m, code;
   g2s_point **cpl=NULL;

   m = g2_clip_poly(n, G2C_CLIP_NONE, ppl, &cpl);

   if (m<3) {
      code = CLIP_ALL;
   } else {
      lgd3d_g2upoly(m, cpl);
      code = CLIP_NONE;
   }
   if ((cpl!=NULL)&&(cpl!=ppl))
      temp_free(cpl);

   return code;
}

int lgd3d_g2trifan(int n, g2s_point **ppl)
{
   int m, code;
   g2s_point **cpl=NULL;

   m = g2_clip_poly(n, G2C_CLIP_UVI, ppl, &cpl);

   if (m<3) {
      code = CLIP_ALL;
   } else {
      lgd3d_g2utrifan(m, cpl);
      code = CLIP_NONE;
   }
   if ((cpl!=NULL)&&(cpl!=ppl))
      temp_free(cpl);

   return code;
}

void lgd3d_clear(int c)
{
   sLgd3dVertex *vlist;
   float x0, y0, x1, y1;
   int i, save_id;
   int fc_save = gr_get_fcolor();

   save_id = next_id;
   SetPoly();

   vlist = PolyMalloc(4);

   gr_set_fcolor(c);

   c = get_color();

   gr_set_fcolor(fc_save);

   x0 = fix_float(grd_gc.clip.f.left) + x_offset;
   x1 = fix_float(grd_gc.clip.f.right) + x_offset;
   y0 = fix_float(grd_gc.clip.f.top) + y_offset;
   y1 = fix_float(grd_gc.clip.f.bot) + y_offset;

   for (i=0; i<4; i++)
      {
      vlist[i].sz = (float)z2d;
      vlist[i].rhw = (float)w2d;
      vlist[i].color = c;
      vlist[i].specular = fog_specular;
      }

   vlist[0].sx = x0;
   vlist[0].sy = y0;
   vlist[1].sx = x1;
   vlist[1].sy = y0;
   vlist[2].sx = x1;
   vlist[2].sy = y1;
   vlist[3].sx = x0;
   vlist[3].sy = y1;

   PolyFree(4, vlist);

   next_id = save_id;
}

// ---- the OpenGL renderer's world from buffers (portglw.c) -------------------
// A world texture bound as a draw of it would bind it -- its picture, its
// sampler, its see-through state (color key: alpha test) -- for the world's
// polygons drawn from buffers. Its .mtl's tile factor in uvScale, and
// whether it has moving layers (drawn the old way: passes). The backend's
// texture, or NULL.
void *lgd3d_world_texture(grs_bitmap *bm, float *uvScale, int *passes)
{
   uvScale[0] = uvScale[1] = 1.0f;
   *passes = 0;
   if (!bm)
      return NULL;
   lgd3d_set_texture_level(0);
   lgd3d_set_texture(bm);
   prim_setup();
   uvScale[0] = modern_uv_scale[0];
   uvScale[1] = modern_uv_scale[1];
   *passes = modern_passes != NULL;
   if (tex_id < 0 || tex_id >= LGD3D_MAX_TEXTURES)
      return NULL;
   return modern_texture_or_white(tex_id, 0);
}

// The same as now set (the objects': their bias in it), and the alpha and
// blending a polygon would be drawn with (mdgl.cpp)
int lgd3d_current_depth(float *z1o, float *z2o, float *xoff, float *yoff)
{
   *z1o = (float)z1;
   *z2o = (float)z2;
   *xoff = x_offset;
   *yoff = y_offset;
   return !lgd3d_z_normal && !zlinear;
}
int lgd3d_current_alpha(int *blending)
{
   *blending = lgd3d_blend;
   return lgd3d_iterated_alpha ? -1 : lgd3d_alpha;
}

// The colour a solid polygon would be drawn now (r3_set_color: the palette's,
// through the clut), 0xRRGGBB; and the untextured state bound, as a solid
// polygon's draw binds it (mdgl.cpp)
unsigned lgd3d_current_color(void)
{
   return get_color() & 0xffffff;
}
void *lgd3d_world_solid(void)
{
   lgd3d_set_texture_level(0);
   next_id = TDRV_ID_SOLID;
   prim_setup();
   return g_ModernWhiteTexture;
}

// The depth the game's polygons are drawn at (setz, with no bias): z1 - z2 / z
// (z: the distance along the view), and the screen offset added to their x, y.
// 0: the depth is not that (no z-buffer: linear, or set by hand)
static BOOL zlinear;
int lgd3d_world_depth(float *z1o, float *z2o, float *xoff, float *yoff)
{
   const double base = z_far / (z_far - z_near);
   *z1o = (float)base;
   *z2o = (float)(z_near * base);
   *xoff = x_offset;
   *yoff = y_offset;
   return !lgd3d_z_normal && !zlinear;
}

int lgd3d_TrifanMTD(int n, r3s_point **ppl, LGD3D_tex_coord **uv2)
{
   int i,j=0,count;
   sRenderBackendVertex *v;
   if(n<3)return CLIP_ALL;
   prim_setup();
   modern_setup_second_texture();
   count=(n-2)*3;
   v=(sRenderBackendVertex *)temp_malloc(count*sizeof(*v));
   for(i=2;i<n;++i) {
      int k,indices[3]={0,i-1,i};
      for(k=0;k<3;++k) {
         r3s_point *p=ppl[indices[k]];
         sLgd3dVertex old;
         old.color=(lgd3d_alpha<<24)|0xffffff;
         old.specular=fog_specular;
         old.tu=p->grp.u;old.tv=p->grp.v;
         setxyz(&old,p);
         ModernConvertVertex(&v[j],&old);
         v[j].u1=uv2[indices[k]]->u;
         v[j].v1=uv2[indices[k]]->v;
         ++j;
      }
   }
   RenderBackendDraw(kRenderBackendTriangles,v,count,TRUE);
   temp_free(v);
   return CLIP_NONE;
}

int lgd3d_LitTrifanMTD(int n,r3s_point **p,LGD3D_tex_coord **u){return lgd3d_TrifanMTD(n,p,u);}
int lgd3d_RGBlitTrifanMTD(int n,r3s_point **p,LGD3D_tex_coord **u){return lgd3d_TrifanMTD(n,p,u);}
int lgd3d_RGBAlitTrifanMTD(int n,r3s_point **p,LGD3D_tex_coord **u){return lgd3d_TrifanMTD(n,p,u);}
int lgd3d_RGBAFoglitTrifanMTD(int n,r3s_point **p,LGD3D_tex_coord **u){return lgd3d_TrifanMTD(n,p,u);}
int lgd3d_DiffuseSpecularMTD(int n,r3s_point **p,LGD3D_tex_coord **u){return lgd3d_TrifanMTD(n,p,u);}

