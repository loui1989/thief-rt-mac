// The OpenGL renderer's models from buffers.
//
// The game draws a model (an md model: furniture, lamps, crates, Nightdive's
// HD ones) a polygon at a time: each clipped, projected and handed to lgd3d
// on the CPU -- 2.3 ms of a frame for The Tarnished Mirror's harbour's forty
// models, some of them thousands of polygons. Here a model's triangles are
// in a vertex buffer once (by texture); a draw still transforms and lights
// its points on the CPU, as the game does (its moving parts, its lights,
// self-illumination, the frob highlight), but sends only those -- its
// points, its lights' values, its faces' tests -- and the GPU projects and
// colours the triangles as lgd3d did.
//
// Drawn the old way still: a translucent model or object, a scaled one, one
// with calls into other models, one with polygons not texture mapped, the
// path tracer's, and the objects drawn for the real-time lights' shadows.
// DARK_GL_MODEL_BUFFERS=0: all of them the old way.

#include <vector>   // (first: the headers below declare C linkage)
#include <unordered_map>
#include <algorithm>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <r3d.h>
#include <lgd3d.h>
#include <md.h>
#include <mds.h>
#include <render_backend.h>
#ifdef DARK_RT
#include <render_rt.h>
#endif

extern "C" {
extern int (*md_gl_draw_hook)(mds_model *m, mds_parm parms[]);
void md_gl_frame(const void **points, int *stride, const float **lights, int *rgb, const float **norms,
                 const mds_uv **uvs, int *type_and, int *type_or, int *use_alpha);
void md_render_only(mds_model *m, mds_parm pm[]);
mdf_pgon_cback md_set_pgon_callback(mdf_pgon_cback func);
void *lgd3d_world_texture(grs_bitmap *bm, float *uvScale, int *passes);
int lgd3d_current_depth(float *z1o, float *z2o, float *xoff, float *yoff);
int lgd3d_current_alpha(int *blending);
unsigned lgd3d_current_color(void);
void *lgd3d_world_solid(void);
extern uchar *lgd3d_clut;
extern BOOL g_lgd3d;
extern int r3d_rt_noclip;
}

// (rendobj.cpp's render_md: a model of an object, drawn as itself -- or its
// scaled copy, made again each draw: then the original and the scale)
extern "C" int g_MdGlAllowed = 0;
extern "C" const void *g_MdGlOriginal = nullptr;
extern "C" float g_MdGlScale[3] = {1.0f, 1.0f, 1.0f};
// (a test script's, testdriver.cpp: "models:0")
extern "C" int g_MdGlOff = 0;

namespace
{
struct sMdGlRun
{
   int first, count, slot;
   bool blend;   // (its material's "translucency" 1: opaque, drawn blended -- its texture's alpha)
};

struct sMdGlModel
{
   const mds_model *model = nullptr;
   ulong size = 0;
   float scale[3] = {1.0f, 1.0f, 1.0f};
   ushort pgons = 0, verts = 0;
   bool ok = false;
   int why = 0;
   void *gpu = nullptr;
   std::vector<sMdGlRun> runs;
   int nlights = 0, nnorms = 0;
};

struct sMdGlList
{
   std::vector<sMdGlModel *> v;   // (one a scale)
};
std::unordered_map<const void *, sMdGlList *> g_models;
std::unordered_map<const void *, char> g_texPasses;   // bitmap: 1 none, 2 moving layers

// building: the model's polygons, as its render visits them
std::vector<mds_pgon *> g_recorded;
void record_pgon(mds_pgon *p)
{
   g_recorded.push_back(p);
}

struct sCorner
{
   float v[7];
   int slot;   // (-1: solid)
   bool blend;
};

int wanted()
{
   static int s_env = -1;
   if (s_env < 0) {
      const char *e = getenv("DARK_GL_MODEL_BUFFERS");
      s_env = !(e && e[0] == '0');
   }
   return s_env;
}

void build(sMdGlModel *g, mds_model *m, mds_parm parms[])
{
   const void *points;
   int stride, rgb, type_and, type_or, use_alpha;
   const float *lights, *norms;
   const mds_uv *uvs;
   md_gl_frame(&points, &stride, &lights, &rgb, &norms, &uvs, &type_and, &type_or, &use_alpha);
   g->model = m;
   g->size = m->mod_size;
   g->pgons = m->pgons;
   g->verts = m->verts;
   g->ok = false;
   g->nlights = int((m->norm_off - m->light_off) / sizeof(mds_light));
   g->nnorms = int((m->pgon_off - m->norm_off) / sizeof(mxs_vector));
   if (m->vcalls > 0 || g->nlights < 0 || g->nnorms <= 0) {
      g->why = 1;
      return;
   }
   // every polygon, as the render visits them (the tree, the parts)
   g_recorded.clear();
   mdf_pgon_cback old = md_set_pgon_callback(record_pgon);
   md_render_only(m, parms);
   md_set_pgon_callback(old);
   std::vector<sCorner> corners;
   std::vector<char> seen(m->pgons + 1, 0);
   for (mds_pgon *p : g_recorded) {
      if (p->index < m->pgons) {
         if (seen[p->index])
            continue;
         seen[p->index] = 1;
      }
      const int type = p->type;
      const int prim = type & MD_PGON_PRIM_MASK;
      if (prim == MD_PGON_PRIM_NONE)
         continue;
      if ((prim != MD_PGON_PRIM_TMAP && prim != MD_PGON_PRIM_SOLID) || p->num < 3) {
         g->why = 2;
         return;   // (wire: the whole model the old way)
      }
      const bool tmap = prim == MD_PGON_PRIM_TMAP;
      const int n = p->num;
      for (int i = 0; i < n; ++i)
         if (p->verts[i] >= m->verts) {
            g->why = 3;
            return;
         }
      // (a material's "trans" is the alpha it is drawn with, blended: 1,
      // its texture's own alpha only -- as Nightdive's models have most)
      bool blend = false;
      if (use_alpha) {
         mds_pgon_aux *a = (mds_pgon_aux *)(&p->verts[n * (tmap ? 3 : 2)]);
         const float t = a->mat < m->mats ? md_amat(m, a->mat)->trans : 0.0f;
         if (t > 0.0f && t < 0.999f) {
            g->why = 4;
            return;   // (see-through: sorted, the old way)
         }
         blend = t > 0.0f;
      }
      // a solid polygon's colour, as its draw would have it
      float color = -1.0f;
      if (!tmap) {
         if ((type & MD_PGON_COLOR_MASK) == MD_PGON_COLOR_PAL)
            r3_set_color(p->data);
         else if ((type & MD_PGON_COLOR_MASK) == MD_PGON_COLOR_VCOL && p->data < MD_TAB_SIZE)
            r3_set_color(mdd_vcolor_tab[p->data]);
         color = float(lgd3d_current_color());
      }
      const bool lit = (type & MD_PGON_LIGHT_ON) != 0;
      for (int k = 1; k + 1 < n; ++k) {
         const int idx[3] = {0, k, k + 1};
         for (int j = 0; j < 3; ++j) {
            const int i = idx[j];
            sCorner c;
            c.slot = tmap ? p->data : -1;
            c.blend = blend;
            c.v[6] = color;
            c.v[0] = float(p->verts[i]);
            c.v[1] = lit ? float(p->verts[n + i] + 1) : 0.0f;
            c.v[2] = float(p->norm);
            c.v[3] = p->d;
            if (tmap) {
               const mds_uv &uv = uvs[p->verts[2 * n + i]];
               c.v[4] = uv.u;
               c.v[5] = uv.v;
            } else
               c.v[4] = c.v[5] = 0.0f;
            corners.push_back(c);
         }
      }
   }
   if (corners.empty()) {
      g->why = 5;
      return;
   }
   // (by texture, the opaque first: the blended over them)
   std::stable_sort(corners.begin(), corners.end(), [](const sCorner &a, const sCorner &b) {
      return a.blend != b.blend ? !a.blend : a.slot < b.slot;
   });
   std::vector<float> flat;
   flat.reserve(corners.size() * 7);
   for (size_t i = 0; i < corners.size(); ++i) {
      flat.insert(flat.end(), corners[i].v, corners[i].v + 7);
      if (g->runs.empty() || g->runs.back().slot != corners[i].slot || g->runs.back().blend != corners[i].blend)
         g->runs.push_back({int(i), 0, corners[i].slot, corners[i].blend});
      ++g->runs.back().count;
   }
   g->gpu = RenderBackendModelCreate(flat.data(), int(corners.size()));
   g->ok = g->gpu != nullptr;
}

std::vector<float> g_points, g_lights;

// (DARK_GL_MODEL_LOG: what was drawn which way)
int g_why[8], g_calls;
const char *const kWhy[8] = {"from buffers", "not allowed", "path tracer / capture", "depth", "see-through",
                             "drawn solid", "not buffered", "moving layers"};
int draw_inner(mds_model *m, mds_parm parms[]);
int draw(mds_model *m, mds_parm parms[])
{
   static int s_log = -1;
   if (s_log < 0)
      s_log = getenv("DARK_GL_MODEL_LOG") != nullptr;
   const int r = draw_inner(m, parms);
   if (s_log && ++g_calls >= 3000) {
      fprintf(stderr, "GLM:");
      for (int i = 0; i < 8; ++i)
         if (g_why[i])
            fprintf(stderr, " %s %d", kWhy[i], g_why[i]);
      fprintf(stderr, " (of %d)\n", g_calls);
      memset(g_why, 0, sizeof(g_why));
      g_calls = 0;
   }
   return r;
}
#define WHY(n) do { ++g_why[n]; return 0; } while (0)
int draw_inner(mds_model *m, mds_parm parms[])
{
   if (!g_MdGlAllowed || g_MdGlOff || !wanted() || !g_lgd3d) {
      static int s_told = 0;
      if (g_MdGlAllowed == 0 && s_told < 12 && getenv("DARK_GL_MODEL_LOG")) {
         ++s_told;
         fprintf(stderr, "GLM: model %.8s drawn from elsewhere (not render_md)\n", m->name);
      }
      WHY(1);
   }
   if (r3d_rt_noclip)
      WHY(2);
#ifdef DARK_RT
   if (RenderRTActive())
      WHY(2);
#endif
   if (RenderBackendCapturingObjects() || r3d_glob.cur_space == R3_LINEAR_SPACE)
      WHY(2);
   float prj[6], xo, yo;
   if (!lgd3d_current_depth(&prj[4], &prj[5], &xo, &yo))
      WHY(3);
   int blending = 0;
   const int alpha = lgd3d_current_alpha(&blending);
   if (alpha < 0 || blending)
      WHY(4);   // (see-through: sorted, the old way)
   const void *points;
   int stride, rgb, type_and, type_or, use_alpha;
   const float *lights, *norms;
   const mds_uv *uvs;
   md_gl_frame(&points, &stride, &lights, &rgb, &norms, &uvs, &type_and, &type_or, &use_alpha);
   if (type_or != 0 || (type_and & (MD_PGON_PRIM_MASK | MD_PGON_COLOR_MASK)) != (MD_PGON_PRIM_MASK | MD_PGON_COLOR_MASK))
      WHY(5);   // (drawn solid or as wire: the editor's)

   if (lgd3d_clut)
      WHY(5);   // (a clut on its colours)
   // its buffers: the model's own, or (scaled: a copy made each draw) the
   // original's at this scale
   const void *key = g_MdGlOriginal ? g_MdGlOriginal : (const void *)m;
   const float sc0 = g_MdGlOriginal ? g_MdGlScale[0] : 1.0f, sc1 = g_MdGlOriginal ? g_MdGlScale[1] : 1.0f,
               sc2 = g_MdGlOriginal ? g_MdGlScale[2] : 1.0f;
   sMdGlList *&list = g_models[key];
   if (!list)
      list = new sMdGlList;
   sMdGlModel *g = nullptr;
   for (size_t i = 0; i < list->v.size(); ++i) {
      sMdGlModel *e = list->v[i];
      if (e->scale[0] == sc0 && e->scale[1] == sc1 && e->scale[2] == sc2) {
         if ((!g_MdGlOriginal && (e->model != m || e->size != m->mod_size)) || e->pgons != m->pgons ||
             e->verts != m->verts) {
            RenderBackendModelDestroy(e->gpu);
            delete e;
            list->v.erase(list->v.begin() + i);
         } else
            g = e;
         break;
      }
   }
   if (!g) {
      if (list->v.size() >= 16)
         WHY(6);   // (scaled every which way: the old way)
      g = new sMdGlModel;
      g->scale[0] = sc0;
      g->scale[1] = sc1;
      g->scale[2] = sc2;
      build(g, m, parms);
      list->v.push_back(g);
      static int s_log = -1;
      if (s_log < 0)
         s_log = getenv("DARK_GL_MODEL_LOG") != nullptr;
      if (s_log && !g->ok) {
         static const char *const kBuild[6] = {"", "calls other models", "wire polygons", "bad vertices",
                                               "see-through materials", "no polygons"};
         fprintf(stderr, "GLM: model %.8s not from buffers: %s\n", m->name, kBuild[g->why % 6]);
      }
   }
   if (!g->ok)
      WHY(6);
   // the textures: none with moving layers (those drawn the old way)
   for (const sMdGlRun &r : g->runs) {
      grs_bitmap *tex = r.slot >= 0 && r.slot < MD_TAB_SIZE ? mdd_vtext_tab[r.slot] : nullptr;
      if (!tex)
         continue;
      char &k = g_texPasses[tex];
      if (!k) {
         float sc[2];
         int passes = 0;
         lgd3d_world_texture(tex, sc, &passes);
         k = passes ? 2 : 1;
      }
      if (k == 2)
         WHY(7);
   }

   // this frame's: the points as the view has them, the lights, the faces
   g_points.resize(size_t(m->verts) * 4);
   for (int i = 0; i < m->verts; ++i) {
      const r3s_point *p = (const r3s_point *)((const uchar *)points + size_t(i) * stride);
      g_points[i * 4] = p->p.x;
      g_points[i * 4 + 1] = p->p.y;
      g_points[i * 4 + 2] = p->p.z;
      g_points[i * 4 + 3] = 0.0f;
   }
   g_lights.resize(size_t(std::max(g->nlights, 1)) * 4);
   for (int i = 0; i < g->nlights; ++i) {
      if (rgb) {
         g_lights[i * 4] = lights[i * 3];
         g_lights[i * 4 + 1] = lights[i * 3 + 1];
         g_lights[i * 4 + 2] = lights[i * 3 + 2];
      } else
         g_lights[i * 4] = g_lights[i * 4 + 1] = g_lights[i * 4 + 2] = lights[i];
      g_lights[i * 4 + 3] = 0.0f;
   }
   const bool proj = r3d_glob.cur_space == R3_PROJECT_SPACE;
   prj[0] = (proj ? 1.0f : r3d_glob.x_prj) / 65536.0f;
   prj[1] = (r3d_glob.x_off + 0x8000) / 65536.0f + xo;
   prj[2] = (proj ? 1.0f : r3d_glob.y_prj) / 65536.0f;
   prj[3] = (r3d_glob.y_off + 0x8000) / 65536.0f + yo;
   if (!RenderBackendModelBegin(g->gpu, g_points.data(), m->verts, g_lights.data(), g->nlights, norms, g->nnorms, prj,
                                (type_and & MD_PGON_LIGHT_ON) ? (rgb ? 2 : 1) : 0, alpha / 255.0f))
      WHY(3);
   for (const sMdGlRun &r : g->runs) {
      if (r.blend)
         lgd3d_set_blend(TRUE);
      if (r.slot < 0) {
         lgd3d_world_solid();
         RenderBackendModelDraw(r.first, r.count, 1.0f, 1.0f);
      } else {
         grs_bitmap *tex = r.slot < MD_TAB_SIZE ? mdd_vtext_tab[r.slot] : nullptr;
         float sc[2];
         int passes = 0;
         if (tex && lgd3d_world_texture(tex, sc, &passes))
            RenderBackendModelDraw(r.first, r.count, sc[0], sc[1]);
      }
      if (r.blend)
         lgd3d_set_blend(FALSE);
   }
   RenderBackendModelEnd();
   ++g_why[0];
   return 1;
}

struct sInstall
{
   sInstall() { md_gl_draw_hook = draw; }
} g_install;
} // namespace

// a model let go (objmodel.c FreeModel): its buffers too
extern "C" void mdgl_forget(const void *model)
{
   auto it = g_models.find(model);
   if (it == g_models.end())
      return;
   if (it->second) {
      for (sMdGlModel *e : it->second->v) {
         RenderBackendModelDestroy(e->gpu);
         delete e;
      }
      delete it->second;
   }
   g_models.erase(it);
}
